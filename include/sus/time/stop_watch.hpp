#pragma once

#include <utility>
#include <optional>
#include <chrono>

#include "../diag/logging.hpp"
#include "time.hpp"

namespace spaceless {

template<typename StopWatch>
class pause_guard {
public:
	explicit pause_guard(StopWatch* p, std::source_location source_location = std::source_location::current()) noexcept(StopWatch::is_nothrow_policy)
		: p_(p), was_running_(p->running()), source_location_(std::move(source_location)) { p_->pause(source_location_); }
	~pause_guard() {
		try { if (was_running_) p_->resume(source_location_); }
		catch (...) {}
	}

	pause_guard(const pause_guard&) = delete;
	pause_guard(pause_guard&&) = delete;
	pause_guard& operator = (const pause_guard&) = delete;
	pause_guard& operator = (pause_guard&&) = delete;
private:
	StopWatch* p_;
	bool was_running_;
	std::source_location source_location_;
};

template<typename StopWatch>
class run_guard {
public:
	explicit run_guard(StopWatch* p, std::source_location source_location = std::source_location::current()) noexcept(StopWatch::is_nothrow_policy)
		: p_(p), was_paused_(p->paused()), source_location_(std::move(source_location)) { p_->resume(source_location_); }
	~run_guard() {
		try { if (was_paused_) p_->pause(source_location_); }
		catch (...) {}
	}

	run_guard(const run_guard&) = delete;
	run_guard(run_guard&&) = delete;
	run_guard& operator = (const run_guard&) = delete;
	run_guard& operator = (run_guard&&) = delete;
private:
	StopWatch* p_;
	bool was_paused_;
	std::source_location source_location_;
};

struct stop_watch_no_logging {
	template<typename ...Args>
	void on_action(Args&&...) const noexcept {}
};

struct stop_watch_logging {
	std::string name;
	log_level level;
	std::source_location source_location;

	stop_watch_logging(std::string name, log_level level, std::source_location source_location)
		: name(std::move(name)), level(level), source_location(std::move(source_location)) {}

	template<typename StopWatch>
	void on_action(std::string_view action, StopWatch* stop_watch) const {
		on_action(action, stop_watch, source_location);
	}

	template<typename StopWatch>
	void on_action(std::string_view action, StopWatch* stop_watch, std::source_location source_location) const {
		log_dispatcher(std::move(source_location)).get_proxy(level)("[{}] {}, total : {}, lap : {}", name, action, stop_watch->elapsed(), stop_watch->lap_elapsed());
	}

	void on_action(std::string_view action, std::source_location source_location) const {
		log_dispatcher(std::move(source_location)).get_proxy(level)("[{}] {}", name, action);
	}
};

template<typename LoggingPolicy = stop_watch_no_logging, typename Clock = std::chrono::steady_clock>
class stop_watch {
public:
	using duration = spaceless::duration;
	using clock = Clock;
	static constexpr bool is_nothrow_policy = std::is_same_v<LoggingPolicy, stop_watch_no_logging>;

	stop_watch(bool pause_on_start = false) noexcept requires is_nothrow_policy
		: past_(duration::zero()) { if (!pause_on_start) resume(); }
	stop_watch(std::string name, log_level level = log_level::info, bool pause_on_start = false
		, std::source_location source_location = std::source_location::current()) requires std::is_same_v<LoggingPolicy, stop_watch_logging>
		: policy_(std::move(name), level, source_location), past_(duration::zero()) { if (!pause_on_start) resume(source_location); }

	stop_watch(const stop_watch&) = delete;
	stop_watch(stop_watch&&) = delete;
	stop_watch& operator = (const stop_watch&) = delete;
	stop_watch& operator = (stop_watch&&) = delete;
	
	[[nodiscard]] duration elapsed() const noexcept { return past_ + lap_elapsed(); }
	[[nodiscard]] duration lap_elapsed() const noexcept { auto now = clock::now(); return now - start_.value_or(now); }

	[[nodiscard]] bool paused() const noexcept { return !start_.has_value(); }
	[[nodiscard]] bool running() const noexcept { return start_.has_value(); }

	void pause(std::source_location source_location = std::source_location::current()) noexcept(is_nothrow_policy) {
		if (paused()) {
			policy_.on_action("is already paused", source_location);
			return;
		}
		past_ += lap_elapsed();
		start_.reset();
		policy_.on_action("paused", source_location);
	}
	void resume(std::source_location source_location = std::source_location::current()) noexcept(is_nothrow_policy) {
		if (running()) {
			policy_.on_action("is already running", source_location);
			return;
		}
		start_ = clock::now();
		policy_.on_action(past_ != duration::zero() ? "resumed" : "started", source_location);
	}
	void reset(bool pause_on_start = false, std::source_location source_location = std::source_location::current()) noexcept(is_nothrow_policy) {
		policy_.on_action("reset", this, source_location);
		start_.reset();
		past_ = duration::zero();
		if (!pause_on_start) resume(source_location);
	}
	duration lap(std::source_location source_location = std::source_location::current()) noexcept(is_nothrow_policy) {
		if (!running()) {
			policy_.on_action("isn't running", source_location);
			return duration::zero();
		}
		policy_.on_action("lapped", this, source_location);
		auto now = clock::now();
		auto d = now - *start_;
		past_ += d;
		start_ = now;
		return d;
	}

	[[nodiscard]] auto pause_scope(std::source_location source_location = std::source_location::current()) noexcept(is_nothrow_policy) { return pause_guard{ this, source_location }; }
	[[nodiscard]] auto run_scope(std::source_location source_location = std::source_location::current()) noexcept(is_nothrow_policy) { return run_guard{ this, source_location }; }

	~stop_watch() {
		try { policy_.on_action("ended", this); }
		catch (...) {}
	}

private:

	[[no_unique_address]] LoggingPolicy policy_;
	std::optional<std::chrono::time_point<clock>> start_;
	duration past_;
};

using timer = stop_watch<stop_watch_logging>;

}
