#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>

#include "logging.hpp"

#include "../time/stop_watch.hpp"
#include "../internal/mpsc_queue.hpp"

namespace spaceless {

class logger_manager;

namespace {
static thread_local bool t_is_logger_thread = false;
static thread_local bool t_in_sync_log = false;
static std::atomic_bool g_crashing = false;
static std::atomic_bool g_stopped = false;
static std::atomic<logger_manager*> g_manager_ptr = nullptr;
static std::atomic<io::native_handle_t> g_emergency_file = io::invalid_handle;
static constexpr size_t kMaxEmergencyLoggers = 32;
static std::array<std::atomic<logger*>, kMaxEmergencyLoggers> g_emergency_loggers{};

static void publish_emergency_logger(logger* lg) noexcept {
	for (auto& slot : g_emergency_loggers) {
		logger* expected = nullptr;
		if (slot.compare_exchange_strong(expected, lg, std::memory_order_release, std::memory_order_relaxed))
			return;
	}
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

static void emergency_write_record(const log_record& record) noexcept {
	logging::emergency_write(level_tag(record.level));
	logging::emergency_write(record.message);
	logging::emergency_write("\n");
}
}

class logger_manager {
public:
	static constexpr size_t kQueueCapacity = 128;

	logger_manager() : mpsc_queue_(kQueueCapacity) {
		to_be_logged_.reserve(kQueueCapacity);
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
				if (g_crashing.load(std::memory_order_seq_cst)) {
					std::this_thread::yield();
					continue;
				}
				auto [sent, has_error] = send_all();
				if (sent) {
					timer.reset();
					dirty = true;
				}
				if (has_error || flush_requested() || (dirty && flush_counter_.update(std::chrono::seconds(5)))) {
					flush();
					flush_counter_.force_update();
					dirty = false;
				}
				if (console::has_live_slots() && live_counter_.update(std::chrono::milliseconds(65)))
					console::refresh_live();

				sleep();
			}
			flush();
		});
	}

	void await_flush() {
		if (t_is_logger_thread || g_crashing.load(std::memory_order_acquire) || g_stopped.load(std::memory_order_acquire))
			return;

		if (has_sync_loggers_.load(std::memory_order_acquire) && !t_in_sync_log) {
			std::lock_guard guard(sync_log_mutex_);
			for (auto&& lg : sync_loggers_)
				lg->flush();
		}

		size_t target_pos = mpsc_queue_.tail_position();
		std::unique_lock lock(flush_cv_mutex_);
		uint64_t target_gen = flush_requested_.fetch_add(1, std::memory_order_release) + 1;
		if (target_pos > flush_target_pos_.load(std::memory_order_acquire))
			flush_target_pos_.store(target_pos, std::memory_order_release);
		flush_cv_.notify_all();
		flush_cv_.wait(lock, [&] {
			return g_crashing.load(std::memory_order_acquire)
				|| g_stopped.load(std::memory_order_acquire)
				|| (flush_done_.load(std::memory_order_acquire) >= target_gen
					&& flushed_pos_.load(std::memory_order_acquire) >= target_pos);
		});
	}

	void register_logger(std::unique_ptr<logger> lg) {
		logger* raw = lg.get();
		{
			std::lock_guard guard(log_mutex_);
			loggers_.emplace_back(std::move(lg));
		}
		publish_emergency_logger(raw);
	}

	void register_sync_logger(std::unique_ptr<logger> lg) {
		std::lock_guard guard(sync_log_mutex_);
		sync_loggers_.emplace_back(std::move(lg));
		has_sync_loggers_.store(true, std::memory_order_release);
	}

	void append(log_record record) noexcept {
		if (g_crashing.load(std::memory_order_acquire) || g_stopped.load(std::memory_order_acquire)) {
			emergency_write_record(record);
			return;
		}
		if (has_sync_loggers_.load(std::memory_order_acquire) && !t_in_sync_log) {
			t_in_sync_log = true;
			SCOPE_EXIT([] { t_in_sync_log = false; });
			std::lock_guard guard(sync_log_mutex_);
			for (auto&& lg : sync_loggers_)
				if (lg->should_log(record.level))
					lg->log(record);
		}
		if (t_is_logger_thread) {
			if (!mpsc_queue_.try_enqueue(std::move(record)))
				emergency_write_record(record);
			return;
		}
		mpsc_queue_.enqueue(std::move(record));
	}

	void emergency_drain() noexcept {
		g_crashing.store(true, std::memory_order_seq_cst);
		console::emergency_suspend_live();

		if (!t_is_logger_thread) {
			for (int i = 0; i < 10000 && in_worker_io_.load(std::memory_order_seq_cst); ++i)
				std::this_thread::yield();
		}
		if (!in_worker_io_.load(std::memory_order_seq_cst)) {
			for (auto& slot : g_emergency_loggers) {
				if (auto* lg = slot.load(std::memory_order_acquire))
					lg->emergency_flush();
			}
			mpsc_queue_.for_each_pending([](const log_record& record) noexcept {
				emergency_write_record(record);
			});
		}
		io::raw_sync(g_emergency_file.load(std::memory_order_acquire));
	}

	void shutdown() noexcept {
		if (g_stopped.exchange(true, std::memory_order_acq_rel))
			return;
		thread_.request_stop();
		flush_cv_.notify_all();
		if (thread_.joinable() && !t_is_logger_thread)
			thread_.join();
		if (!g_crashing.load(std::memory_order_acquire)) {
			flush();
			if (has_sync_loggers_.load(std::memory_order_acquire)) {
				std::lock_guard guard(sync_log_mutex_);
				for (auto&& lg : sync_loggers_)
					lg->flush();
			}
		}
		flush_cv_.notify_all();
	}

private:
	struct send_result {
		bool sent = false;
		bool has_error = false;
	};

	send_result send_all() noexcept {
		in_worker_io_.store(true, std::memory_order_seq_cst);
		SCOPE_EXIT([&] { in_worker_io_.store(false, std::memory_order_seq_cst); });
		if (g_crashing.load(std::memory_order_seq_cst))
			return {};

		send_result res;
		while (to_be_logged_.size() < kQueueCapacity) {
			auto record = mpsc_queue_.try_dequeue();
			if (!record) break;
			if (record->level >= log_level::error)
				res.has_error = true;
			to_be_logged_.emplace_back(std::move(*record));
		}
		if (!to_be_logged_.empty()) {
			std::lock_guard log_guard(log_mutex_);
			for (auto&& record : to_be_logged_)
				for (auto&& lg : loggers_)
					if (lg->should_log(record.level))
						lg->log(record);
			to_be_logged_.clear();
			res.sent = true;
		}
		return res;
	}

	[[nodiscard]] bool flush_requested() const noexcept {
		return flush_requested_.load(std::memory_order_acquire) != flush_done_.load(std::memory_order_acquire)
			|| flushed_pos_.load(std::memory_order_acquire) < flush_target_pos_.load(std::memory_order_acquire);
	}

	void flush() noexcept {
		uint64_t requested = flush_requested_.load(std::memory_order_acquire);
		size_t target_pos = flush_target_pos_.load(std::memory_order_acquire);
		while (send_all().sent) {
			if (g_crashing.load(std::memory_order_seq_cst)) return;
		}
		while (!g_crashing.load(std::memory_order_seq_cst) && mpsc_queue_.head_position() < target_pos) {
			if (!send_all().sent)
				std::this_thread::yield();
		}
		size_t drained_pos = mpsc_queue_.head_position();
		{
			in_worker_io_.store(true, std::memory_order_seq_cst);
			SCOPE_EXIT([&] { in_worker_io_.store(false, std::memory_order_seq_cst); });
			if (g_crashing.load(std::memory_order_seq_cst)) return;
			std::lock_guard guard(log_mutex_);
			for (auto&& lg : loggers_)
				lg->flush();
		}
		{
			std::lock_guard guard(flush_cv_mutex_);
			flushed_pos_.store(drained_pos, std::memory_order_release);
			flush_done_.store(requested, std::memory_order_release);
		}
		flush_cv_.notify_all();
	}

	std::vector<std::unique_ptr<logger>> loggers_, sync_loggers_;
	std::mutex log_mutex_, sync_log_mutex_, flush_cv_mutex_;
	std::condition_variable flush_cv_;
	std::atomic_bool has_sync_loggers_ = false;
	std::atomic_bool in_worker_io_ = false;
	std::atomic_uint64_t flush_requested_ = 0, flush_done_ = 0;
	std::atomic_size_t flush_target_pos_ = 0, flushed_pos_ = 0;
	std::jthread thread_;

	std::vector<log_record> to_be_logged_;
	time_rate_limited_counter<> flush_counter_;
	time_rate_limited_counter<> live_counter_;
	mpsc_queue<log_record> mpsc_queue_;
};

namespace {
static logger_manager& get_logger_manager() {
	static logger_manager* g_manager = [] {
		auto* mgr = new logger_manager();
		g_manager_ptr.store(mgr, std::memory_order_release);
		(void)std::atexit([] {
			if (auto* m = g_manager_ptr.load(std::memory_order_acquire))
				m->shutdown();
		});
		return mgr;
	}();
	return *g_manager;
}
static std::atomic<log_level> g_level = log_level::info;
}

void logging::init(std::string_view program, init_option option) {
	if (contains_all(option.flags, init_option::flag::use_default_console_logger)) {
		auto fmt = log_format([](const log_record& r, std::string& out) {
			if (console::color_enabled())
				std::format_to(std::back_inserter(out), "{:c}\n", r);
			else
				std::format_to(std::back_inserter(out), "{}\n", r);
		});
		register_logger(log_sink() | std::move(fmt) | console::stdout_writer());
	}
	if (contains_all(option.flags, init_option::flag::use_default_file_logger)) {
		using namespace std::chrono;
		auto now = system_clock::now();
		auto ms = duration_cast<milliseconds>(now - floor<seconds>(now)).count();
		auto base = std::filesystem::path(program).filename().string();
		if (base.empty()) base = "sus";
		auto filename = std::format("{}_{}.{:03}", base, format_local_time(now), ms);
		auto w = io::rotating_file_writer(filename);
		if (!w.valid())
			LOG(error)("Create file logger {} failed.", filename);
		else
			register_logger(log_sink() | log_format_single_line() | std::move(w));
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
	if (g_stopped.load(std::memory_order_acquire)) return;
	get_logger_manager().register_logger(std::move(lg));
}

void logging::register_sync_logger(std::unique_ptr<logger> lg) {
	if (g_stopped.load(std::memory_order_acquire)) return;
	get_logger_manager().register_sync_logger(std::move(lg));
}

void logging::log(log_record record) noexcept {
	if (g_crashing.load(std::memory_order_acquire) || g_stopped.load(std::memory_order_acquire)) {
		emergency_write_record(record);
		return;
	}
	get_logger_manager().append(std::move(record));
}

void logging::flush() noexcept {
	if (auto* mgr = g_manager_ptr.load(std::memory_order_acquire))
		mgr->await_flush();
}

void logging::ensure_worker_started() {
	if (g_stopped.load(std::memory_order_acquire) || g_crashing.load(std::memory_order_acquire))
		return;
	(void)get_logger_manager();
}

namespace detail {
void publish_emergency_handle(io::native_handle_t& tracked, io::native_handle_t current) noexcept {
	if (tracked == current) return;
	if (!platform::handle_valid(tracked)) {
		if (platform::handle_valid(current)) {
			auto expected = io::invalid_handle;
			(void)g_emergency_file.compare_exchange_strong(expected, current, std::memory_order_acq_rel);
			tracked = current;
		}
	}
	else {
		auto expected = tracked;
		(void)g_emergency_file.compare_exchange_strong(expected, current, std::memory_order_acq_rel);
		tracked = current;
	}
}

void unpublish_emergency_handle(io::native_handle_t& tracked) noexcept {
	if (platform::handle_valid(tracked)) {
		auto expected = tracked;
		(void)g_emergency_file.compare_exchange_strong(expected, io::invalid_handle, std::memory_order_acq_rel);
		tracked = io::invalid_handle;
	}
}

platform::native_handle_t emergency_file_handle() noexcept {
	return g_emergency_file.load(std::memory_order_acquire);
}
}

void logging::emergency_write(std::string_view message) noexcept {
	if (message.empty()) return;
	io::raw_write_stderr(message.data(), message.size());
	if (auto h = g_emergency_file.load(std::memory_order_acquire); platform::handle_valid(h))
		(void)io::raw_write_all(h, message.data(), message.size());
}

void logging::emergency_flush() noexcept {
	console::emergency_suspend_live();
	if (auto* mgr = g_manager_ptr.load(std::memory_order_acquire))
		mgr->emergency_drain();
	else
		io::raw_sync(g_emergency_file.load(std::memory_order_acquire));
}

}
