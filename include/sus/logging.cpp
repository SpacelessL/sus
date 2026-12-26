#include <filesystem>
#include <condition_variable>
#include <mutex>
#include <cstdio>

#include "logging.hpp"

#include "stop_watch.hpp"
#include "internal/mpsc_queue.hpp"

namespace spaceless {

static void exception_fallback(const char* source, const char* exception, const char* reason, const log_record& record) {
	(void)std::fputs(source, stderr);
	(void)std::fputs(" has exception because of ", stderr);
	(void)std::fputs(exception, stderr);
	(void)std::fputs("(", stderr);
	(void)std::fputs(reason, stderr);
	(void)std::fputs("), original message: ", stderr);
	(void)std::fputs(record.message.c_str(), stderr);
	(void)std::fputs("\n", stderr);
}

#define SUS_LOGGER_CATCH_EXCEPTIONS(source) \
	catch (const std::bad_alloc& e) { exception_fallback(source, "bad_alloc", e.what(), record); } \
	catch (const std::format_error& e) { exception_fallback(source, "format_error", e.what(), record); } \
	catch (const std::exception& e) { exception_fallback(source, "exception", e.what(), record); } \
	catch (...) { exception_fallback(source, "unknown_exception", "none", record); }

class logger_manager;

namespace {
static thread_local bool t_is_logger_thread = false;
static std::atomic_bool g_crashing = false;
static std::atomic_bool g_shutdown = false;
static std::atomic<logger_manager*> g_manager_ptr = nullptr;
static std::atomic<io::native_handle_t> g_emergency_file = io::invalid_handle;

static const char* level_tag(log_level level) noexcept {
	switch (level) {
	case log_level::debug: return "[D] ";
	case log_level::info: return "[I] ";
	case log_level::warning: return "[W] ";
	case log_level::error: return "[E] ";
	case log_level::critical: return "[C] ";
	default: return "[U] ";
	}
}
}

class logger_manager {
public:
	logger_manager() : mpsc_queue_(128) {
		to_be_logged_.reserve(128);
		thread_ = std::jthread([&](std::stop_token stop) {
			t_is_logger_thread = true;

			stop_watch<> timer;
			bool dirty = false;
			auto sleep = [&] {
				using namespace std::chrono_literals;
				if (timer.elapsed() < 50ms)
					std::this_thread::yield();
				else {
					if (dirty) {
						flush();
						flush_counter_.force_update();
						dirty = false;
					}
					std::unique_lock lock(flush_cv_mutex_);
					flush_cv_.wait_for(lock, 1ms, [&] {
						return flush_requested() || stop.stop_requested();
					});
				}
			};
			while (!stop.stop_requested()) {
				if (g_crashing.load(std::memory_order_acquire)) {
					std::this_thread::yield();
					continue;
				}
				auto [sent, has_error] = send_all();
				if (sent) {
					timer.reset();
					dirty = true;
				}
				if (has_error || flush_requested() || (dirty && flush_counter_.update(5))) {
					flush();
					flush_counter_.force_update();
					dirty = false;
				}

				sleep();
			}
			flush();
		});
	}

	void await_flush() {
		if (t_is_logger_thread) return;

		std::unique_lock lock(flush_cv_mutex_);
		uint64_t target = flush_requested_.fetch_add(1, std::memory_order_release) + 1;
		flush_cv_.notify_all();
		flush_cv_.wait(lock, [&] {
			return flush_done_.load(std::memory_order_acquire) >= target;
		});
	}

	void register_logger(std::unique_ptr<logger> lg) {
		std::lock_guard guard(log_mutex_);
		loggers_.emplace_back(std::move(lg));
	}

	void register_sync_logger(std::unique_ptr<logger> lg) {
		std::lock_guard guard(sync_log_mutex_);
		sync_loggers_.emplace_back(std::move(lg));
		has_sync_loggers_.store(true, std::memory_order_release);
	}

	void append(log_record record) noexcept {
		if (has_sync_loggers_.load(std::memory_order_acquire)) {
			std::lock_guard guard(sync_log_mutex_);
			for (auto&& lg : sync_loggers_)
				if (lg->should_log(record.level))
					lg->log(record);
		}
		mpsc_queue_.enqueue(std::move(record));
	}

	void emergency_drain() noexcept {
		g_crashing.store(true, std::memory_order_release);
		if (!t_is_logger_thread) {
			for (int i = 0; i < 10000 && in_send_all_.load(std::memory_order_acquire); ++i)
				std::this_thread::yield();
		}
		if (!in_send_all_.load(std::memory_order_acquire)) {
			for (auto&& lg : loggers_)
				lg->emergency_flush();
			mpsc_queue_.for_each_pending([](const log_record& record) noexcept {
				const char* tag = level_tag(record.level);
				logging::emergency_write(tag);
				logging::emergency_write(record.message);
				logging::emergency_write("\n");
			});
		}
		io::raw_sync(g_emergency_file.load(std::memory_order_acquire));
	}

	~logger_manager() {
		g_shutdown.store(true, std::memory_order_release);
		g_manager_ptr.store(nullptr, std::memory_order_release);
		thread_.request_stop();
		flush_cv_.notify_all();
		if (thread_.joinable())
			thread_.join();
		flush();
	}

private:
	struct send_result {
		bool sent = false;
		bool has_error = false;
	};

	send_result send_all() noexcept {
		in_send_all_.store(true, std::memory_order_release);
		SCOPE_EXIT([&] { in_send_all_.store(false, std::memory_order_release); });
		send_result res;
		while (true) {
			auto record = mpsc_queue_.try_dequeue();
			if (!record) break;
			if (record->level >= log_level::error)
				res.has_error = true;
			to_be_logged_.emplace_back(std::move(*record));
		}
		if (!to_be_logged_.empty()) {
			std::lock_guard log_guard(log_mutex_);
			for (auto&& record : to_be_logged_)
				for (auto&& logger : loggers_)
					if (logger->should_log(record.level))
						logger->log(record);
			to_be_logged_.clear();
			res.sent = true;
		}
		return res;
	}

	[[nodiscard]] bool flush_requested() const noexcept {
		return flush_requested_.load(std::memory_order_acquire) != flush_done_.load(std::memory_order_acquire);
	}

	void flush() noexcept {
		uint64_t requested = flush_requested_.load(std::memory_order_acquire);
		(void)send_all();
		{
			std::lock_guard guard(log_mutex_);
			for (auto&& logger : loggers_)
				logger->flush();
		}
		{
			std::lock_guard guard(flush_cv_mutex_);
			flush_done_.store(requested, std::memory_order_release);
		}
		flush_cv_.notify_all();
	}

	std::vector<std::unique_ptr<logger>> loggers_, sync_loggers_;
	std::mutex log_mutex_, sync_log_mutex_, flush_cv_mutex_;
	std::condition_variable flush_cv_;
	std::atomic_bool has_sync_loggers_ = false;
	std::atomic_bool in_send_all_ = false;
	std::atomic_uint64_t flush_requested_ = 0, flush_done_ = 0;
	std::jthread thread_;

	std::vector<log_record> to_be_logged_;
	time_rate_limited_counter<> flush_counter_;
	mpsc_queue<log_record> mpsc_queue_;
};

namespace {
static logger_manager& get_logger_manager() {
	static logger_manager g_manager;
	g_manager_ptr.store(&g_manager, std::memory_order_release);
	return g_manager;
}
static std::atomic<log_level> g_level = log_level::info;
}

class terminal_logger : public logger {
public:
	terminal_logger() : use_color_(io::is_stdout_tty()) {
		buf_.reserve(4096);
	}

	void log(const log_record& record) noexcept override {
		try {
			buf_.clear();
			if (use_color_)
				std::format_to(std::back_inserter(buf_), "{:c}\n", record);
			else
				std::format_to(std::back_inserter(buf_), "{}\n", record);
			(void)std::fwrite(buf_.data(), 1, buf_.size(), stdout);
		}
		SUS_LOGGER_CATCH_EXCEPTIONS("terminal_logger")
	}
	void flush() noexcept override {
		(void)std::fflush(stdout);
	}

private:
	bool use_color_ = false;
	std::string buf_;
};

class file_logger : public logger {
public:
	static constexpr size_t kBatchBytes = 64ull << 10;

	explicit file_logger(std::filesystem::path filename) : writer_(std::move(filename)) {
		buf_.reserve(kBatchBytes + 4096);
		publish_handle();
	}

	~file_logger() override {
		flush_buffer();
		auto cur = writer_.native_handle();
		if (cur != io::invalid_handle)
			g_emergency_file.compare_exchange_strong(cur, io::invalid_handle, std::memory_order_acq_rel);
	}

	bool valid() const noexcept { return writer_.valid(); }

	void log(const log_record& record) noexcept override {
		try {
			std::format_to(std::back_inserter(buf_), "{:f}\n", record);
			if (buf_.size() >= kBatchBytes) {
				if (!flush_buffer())
					exception_fallback("file_logger", "io_error", "write failed", record);
			}
		}
		SUS_LOGGER_CATCH_EXCEPTIONS("file_logger")
	}

	void flush() noexcept override {
		(void)flush_buffer();
		(void)writer_.flush();
	}

	void emergency_flush() noexcept override {
		if (!buf_.empty()) {
			auto h = writer_.native_handle();
			if (platform::handle_valid(h))
				(void)platform::write_all(h, buf_.data(), buf_.size());
			buf_.clear();
		}
	}

private:
	bool flush_buffer() noexcept {
		if (buf_.empty()) return true;
		auto r = writer_.write(io::as_bytes(buf_));
		buf_.clear();
		publish_handle();
		return r.has_value();
	}

	void publish_handle() noexcept {
		g_emergency_file.store(writer_.native_handle(), std::memory_order_release);
	}

	io::rotating_file_writer writer_;
	std::string buf_;
};

void logging::init(std::string_view program, init_option option) {
	if (contains_all(option.flags, init_option::flag::use_default_console_logger))
		register_logger(std::make_unique<terminal_logger>());
	if (contains_all(option.flags, init_option::flag::use_default_file_logger)) {
		using namespace std::chrono;
		auto now = system_clock::now();
		auto ms = duration_cast<milliseconds>(now - floor<seconds>(now)).count();
		auto filename = std::format("{}_{}.{:03}", program, format_local_time(now), ms);
		auto fl = std::make_unique<file_logger>(filename);
		if (!fl->valid())
			LOG(error)("Create file logger {} failed.", filename);
		else
			register_logger(std::move(fl));
	}
	set_level(option.level);
}

void logging::set_level(log_level l) noexcept {
	g_level.store(l, std::memory_order_relaxed);
}

log_level logging::level() noexcept {
	return g_level.load(std::memory_order_relaxed);
}

void logging::register_logger(std::unique_ptr<logger> lg) {
	if (g_shutdown.load(std::memory_order_acquire)) return;
	get_logger_manager().register_logger(std::move(lg));
}

void logging::register_sync_logger(std::unique_ptr<logger> lg) {
	if (g_shutdown.load(std::memory_order_acquire)) return;
	get_logger_manager().register_sync_logger(std::move(lg));
}

void logging::log(log_record record) noexcept {
	if (g_shutdown.load(std::memory_order_acquire)) return;
	get_logger_manager().append(std::move(record));
}

void logging::flush() noexcept {
	if (auto* mgr = g_manager_ptr.load(std::memory_order_acquire))
		mgr->await_flush();
}

namespace detail {
platform::native_handle_t emergency_file_handle() noexcept {
	return g_emergency_file.load(std::memory_order_acquire);
}
}

void logging::emergency_write(std::string_view message) noexcept {
	if (message.empty()) return;
	io::raw_write_stderr(message.data(), message.size());
	if (auto h = g_emergency_file.load(std::memory_order_acquire); h != io::invalid_handle)
		(void)io::raw_write_all(h, message.data(), message.size());
}

void logging::emergency_flush() noexcept {
	if (auto* mgr = g_manager_ptr.load(std::memory_order_acquire))
		mgr->emergency_drain();
	else
		io::raw_sync(g_emergency_file.load(std::memory_order_acquire));
}

}
