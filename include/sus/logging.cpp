#include <filesystem>
#include <condition_variable>
#include <mutex>
#include <cstdio>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#endif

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
static std::atomic<logger_manager*> g_manager_ptr = nullptr;
#if defined(_WIN32)
static std::atomic<void*> g_emergency_file = nullptr;
#else
static std::atomic<int> g_emergency_file = -1;
#endif

static bool raw_write_all(
#if defined(_WIN32)
	void* handle,
#else
	int fd,
#endif
	const char* data, size_t size) noexcept {
#if defined(_WIN32)
	if (!handle || handle == INVALID_HANDLE_VALUE) return false;
	while (size > 0) {
		DWORD chunk = size > 0x7FFFFFFF ? 0x7FFFFFFF : static_cast<DWORD>(size);
		DWORD written = 0;
		if (!::WriteFile(handle, data, chunk, &written, nullptr) || written == 0)
			return false;
		data += written;
		size -= written;
	}
	return true;
#else
	if (fd < 0) return false;
	while (size > 0) {
		ssize_t written = ::write(fd, data, size);
		if (written < 0) {
			if (errno == EINTR) continue;
			return false;
		}
		if (written == 0) return false;
		data += written;
		size -= static_cast<size_t>(written);
	}
	return true;
#endif
}

static void raw_write_stderr(const char* data, size_t size) noexcept {
#if defined(_WIN32)
	(void)raw_write_all(::GetStdHandle(STD_ERROR_HANDLE), data, size);
#else
	(void)raw_write_all(STDERR_FILENO, data, size);
#endif
}

static void raw_sync_emergency_file() noexcept {
#if defined(_WIN32)
	if (void* h = g_emergency_file.load(std::memory_order_acquire); h && h != INVALID_HANDLE_VALUE)
		(void)::FlushFileBuffers(h);
#else
	if (int fd = g_emergency_file.load(std::memory_order_acquire); fd >= 0)
		(void)::fsync(fd);
#endif
}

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
			mpsc_queue_.for_each_pending([](const log_record& record) noexcept {
				const char* tag = level_tag(record.level);
				logging::emergency_write(tag);
				logging::emergency_write(record.message);
				logging::emergency_write("\n");
			});
		}
		raw_sync_emergency_file();
	}

	~logger_manager() {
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

	file_logger(std::filesystem::path filename) : filename_(std::move(filename)), retry_limiter_(1.0, 2.0, 60.0) {
		advance();
	}
	~file_logger() override {
		close_file();
	}

	bool valid() const noexcept {
#if defined(_WIN32)
		return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE;
#else
		return fd_ >= 0;
#endif
	}

	void log(const log_record& record) noexcept override {
		try {
			if (!valid()) {
				if (retry_limiter_.update())
					advance();
				if (!valid()) {
					exception_fallback("file_logger", "io_error", "file not open", record);
					return;
				}
			}
			auto s = std::format("{:f}\n", record);
#if defined(_WIN32)
			bool ok = raw_write_all(handle_, s.data(), s.size());
#else
			bool ok = raw_write_all(fd_, s.data(), s.size());
#endif
			if (!ok) {
				close_file();
				exception_fallback("file_logger", "io_error", "write failed", record);
				return;
			}
			retry_limiter_.reset();
			if ((p_ += s.length()) >= kMaxFileSize)
				advance();
		}
		SUS_LOGGER_CATCH_EXCEPTIONS("file_logger")
	}

private:
	void close_file() noexcept {
#if defined(_WIN32)
		if (valid()) {
			void* cur = handle_;
			g_emergency_file.compare_exchange_strong(cur, nullptr, std::memory_order_acq_rel);
			::CloseHandle(handle_);
			handle_ = nullptr;
		}
#else
		if (valid()) {
			int cur = fd_;
			g_emergency_file.compare_exchange_strong(cur, -1, std::memory_order_acq_rel);
			::close(fd_);
			fd_ = -1;
		}
#endif
	}

	void advance() {
		auto f = filename_;
		f += std::format(".{}.log", index_);
		close_file();
#if defined(_WIN32)
		handle_ = ::CreateFileW(f.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (handle_ == INVALID_HANDLE_VALUE)
			handle_ = nullptr;
		if (valid()) {
			++index_;
			g_emergency_file.store(handle_, std::memory_order_release);
		}
#else
		fd_ = ::open(f.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (valid()) {
			++index_;
			g_emergency_file.store(fd_, std::memory_order_release);
		}
#endif
		p_ = 0;
	}

	int index_ = 0;
	size_t p_ = 0;
	std::filesystem::path filename_;
	exponential_rate_limiter<> retry_limiter_;
#if defined(_WIN32)
	void* handle_ = nullptr;
#else
	int fd_ = -1;
#endif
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
	if (auto* mgr = g_manager_ptr.load(std::memory_order_acquire))
		mgr->await_flush();
}

#if !defined(_WIN32)
namespace detail {
int emergency_file_fd() noexcept {
	return g_emergency_file.load(std::memory_order_acquire);
}
}
#endif

void logging::emergency_write(std::string_view message) noexcept {
	if (message.empty()) return;
	raw_write_stderr(message.data(), message.size());
#if defined(_WIN32)
	if (void* h = g_emergency_file.load(std::memory_order_acquire); h && h != INVALID_HANDLE_VALUE)
		(void)raw_write_all(h, message.data(), message.size());
#else
	if (int fd = g_emergency_file.load(std::memory_order_acquire); fd >= 0)
		(void)raw_write_all(fd, message.data(), message.size());
#endif
}

void logging::emergency_flush() noexcept {
	if (auto* mgr = g_manager_ptr.load(std::memory_order_acquire))
		mgr->emergency_drain();
	else
		raw_sync_emergency_file();
}

}
