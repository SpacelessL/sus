#include <print>
#include <iostream>
#include <fstream>
#include <filesystem>
#include <condition_variable>
#include <mutex>
#include <ranges>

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
}

static const char* to_string(std::ios_base::iostate state) {
	switch (state) {
	case std::ios_base::goodbit: return "goodbit";
	case std::ios_base::badbit: return "badbit";
	case std::ios_base::failbit: return "failbit";
	case std::ios_base::eofbit: return "eofbit";
	default: return "unknown";
	}
}

#define SUS_LOGGER_CATCH_EXCEPTIONS(source) \
	catch (const std::bad_alloc& e) { exception_fallback(source, "bad_alloc", e.what(), record); } \
	catch (const std::format_error& e) { exception_fallback(source, "format_error", e.what(), record); } \
	catch (const std::exception& e) { exception_fallback(source, "exception", e.what(), record); } \
	catch (...) { exception_fallback(source, "unknown_exception", "none", record); }

namespace {
static thread_local bool t_is_logger_thread = false;
}

class logger_manager {
public:
	logger_manager() : mpsc_queue_(128) {
		to_be_logged_.reserve(128);
		thread_ = std::jthread([&](std::stop_token stop) {
			t_is_logger_thread = true;

			stop_watch<> timer;
			auto sleep = [&] {
				using namespace std::chrono_literals;
				if (timer.elapsed() < 50ms)
					std::this_thread::yield();
				else {
					std::unique_lock lock(flush_cv_mutex_);
					flush_cv_.wait_for(lock, 1ms, [&] {
						return flush_requested() || stop.stop_requested();
					});
				}
			};
			while (!stop.stop_requested()) {
				if (send_all())
					timer.reset();
				if (flush_requested() || flush_counter_.update(5)) {
					flush();
					flush_counter_.force_update();
				}

				sleep();
			}
			flush();
		});
	}

	void await_flush() {
		// the logger thread can't wait for itself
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
				lg->log(record);
		}
		mpsc_queue_.enqueue(std::move(record));
	}

	~logger_manager() {
		thread_.request_stop();
		flush_cv_.notify_all();
		if (thread_.joinable())
			thread_.join();
		flush();
	}

private:
	bool send_all() noexcept {
		while (true) {
			auto record = mpsc_queue_.try_dequeue();
			if (!record) break;
			to_be_logged_.emplace_back(std::move(*record));
		}
		if (!to_be_logged_.empty()) {
			std::lock_guard log_guard(log_mutex_);
			for (auto&& record : to_be_logged_)
				for (auto&& logger : loggers_)
					logger->log(record);
			to_be_logged_.clear();
			return true;
		}
		return false;
	}

	[[nodiscard]] bool flush_requested() const noexcept {
		return flush_requested_.load(std::memory_order_acquire) != flush_done_.load(std::memory_order_acquire);
	}

	void flush() noexcept {
		// every record queued before this request is sent by the send_all() below
		uint64_t requested = flush_requested_.load(std::memory_order_acquire);
		send_all();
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
	// flush_requested_ is only modified under flush_cv_mutex_, flush_done_ only by the logger thread under flush_cv_mutex_
	std::atomic_uint64_t flush_requested_ = 0, flush_done_ = 0;
	std::jthread thread_;

	std::vector<log_record> to_be_logged_;
	time_rate_limited_counter<> flush_counter_;
	mpsc_queue<log_record> mpsc_queue_;
};

namespace {
static logger_manager& get_logger_manager() {
	static logger_manager g_manager;
	return g_manager;
}
static std::atomic<log_level> g_level = log_level::info;
}

class terminal_logger : public logger {
public:
	void log(const log_record& record) noexcept override {
		try {
			auto x = std::format("{:c}", record);
			std::printf("%s\n", x.c_str());
		}
		SUS_LOGGER_CATCH_EXCEPTIONS("terminal_logger")
	}
	void flush() noexcept override {
		(void)std::fflush(stdout);
	}
};

class file_logger : public logger {
public:
	static constexpr size_t kMaxFileSize = 100'000'000;
	file_logger(std::filesystem::path filename) : filename_(std::move(filename)) { advance(); }
	bool valid() const noexcept { return file_.is_open(); }

	void log(const log_record& record) noexcept override {
		try {
			if (!file_) {
				exception_fallback("file_logger", "io_error before output", to_string(file_.rdstate()), record);
				return;
			}
			auto s = std::format("{:f}\n", record);
			file_ << s;
			if (!file_)
				exception_fallback("file_logger", "io_error after output", to_string(file_.rdstate()), record);
			if ((p_ += s.length()) >= kMaxFileSize) advance();
		}
		SUS_LOGGER_CATCH_EXCEPTIONS("file_logger")
	}
	void flush() noexcept override { file_.flush(); }
private:
	void advance() {
		auto f = filename_;
		f += std::format(".{}.log", index_++);
		if (file_.is_open()) file_.close();
		file_.open(f);
		p_ = 0;
	}

	int index_ = 0;
	size_t p_ = 0;
	std::filesystem::path filename_;
	std::ofstream file_;
};

void logging::init(std::string_view program, init_option option) {
	if (contains_all(option.flags, init_option::flag::use_default_console_logger))
		register_logger(std::make_unique<terminal_logger>());
	if (contains_all(option.flags, init_option::flag::use_default_file_logger)) {
		using namespace std::chrono;
		auto now = system_clock::now();
		auto now_sec = floor<seconds>(now);
		auto in_time_t = system_clock::to_time_t(now_sec);
		char buffer[32] = "";
		if (auto local = localtime_safe(&in_time_t))
			(void)std::strftime(buffer, sizeof(buffer), "%Y%m%d-%H%M%S", local);
		auto filename = std::format("{}_{}.{:03}", program, buffer, duration_cast<milliseconds>(now - now_sec).count());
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
	get_logger_manager().register_logger(std::move(lg));
}

void logging::register_sync_logger(std::unique_ptr<logger> lg) {
	get_logger_manager().register_sync_logger(std::move(lg));
}

void logging::log(log_record record) noexcept {
	get_logger_manager().append(std::move(record));
}

void logging::flush() noexcept {
	get_logger_manager().await_flush();
}

}
