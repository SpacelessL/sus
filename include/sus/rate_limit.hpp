#pragma once

#include <chrono>
#include <atomic>
#include <limits>
#include <optional>
#include <cstdint>
#include <cmath>
#include <algorithm>

#include "debug.hpp"

namespace spaceless {

template<typename T>
struct rate_limit_result {
	int64_t index;
	T last, cur;
};

class rate_limited_counter {
public:
	using result = rate_limit_result<int64_t>;

	rate_limited_counter() noexcept = default;
	rate_limited_counter(const rate_limited_counter&) = delete;
	rate_limited_counter& operator = (const rate_limited_counter&) = delete;
	rate_limited_counter(rate_limited_counter&& rhs) noexcept
		: n_(rhs.n_.load(std::memory_order_relaxed))
		, last_(rhs.last_.load(std::memory_order_relaxed))
		, initialized_(rhs.initialized_.load(std::memory_order_relaxed)) {}
	rate_limited_counter& operator = (rate_limited_counter&& rhs) noexcept {
		n_.store(rhs.n_.load(std::memory_order_relaxed), std::memory_order_relaxed);
		last_.store(rhs.last_.load(std::memory_order_relaxed), std::memory_order_relaxed);
		initialized_.store(rhs.initialized_.load(std::memory_order_relaxed), std::memory_order_relaxed);
		return *this;
	}

	[[nodiscard]] std::optional<result> update(int64_t cur, int64_t interval) noexcept {
		int64_t last = last_.load(std::memory_order_acquire);
		bool init = initialized_.load(std::memory_order_acquire);

		do {
			if (init) {
				bool too_soon = interval > 0 && (cur < last || (static_cast<uint64_t>(cur) - static_cast<uint64_t>(last)) < static_cast<uint64_t>(interval));
				if (too_soon) return std::nullopt;
				if (interval <= 0 && cur < last) {
					cur = last;
					break;
				}
			}
			else {
				if (!initialized_.compare_exchange_weak(init, true, std::memory_order_acq_rel, std::memory_order_acquire)) {
					last = last_.load(std::memory_order_acquire);
					continue;
				}
				last_.store(cur, std::memory_order_release);
				return result{ .index = n_.fetch_add(1, std::memory_order_release) + 1, .last = cur, .cur = cur };
			}
		} while (!last_.compare_exchange_weak(last, cur, std::memory_order_acq_rel, std::memory_order_acquire));

		return result{ .index = n_.fetch_add(1, std::memory_order_release) + 1, .last = last, .cur = cur };
	}
	[[nodiscard]] int64_t current() const noexcept {
		return n_.load(std::memory_order_acquire);
	}
	void reset() noexcept {
		n_.store(0, std::memory_order_release);
		initialized_.store(false, std::memory_order_release);
		last_.store(0, std::memory_order_release);
	}

private:
	std::atomic_int64_t n_ = 0, last_ = 0;
	std::atomic_bool initialized_ = false;
};

template<typename Clock = std::chrono::steady_clock>
class time_rate_limited_counter {
public:
	using clock = Clock;
	using result = rate_limit_result<typename clock::time_point>;

	template<typename Duration>
	[[nodiscard]] auto update(const Duration& d) noexcept requires(!std::convertible_to<Duration, double>) {
		return update(std::chrono::duration_cast<std::chrono::duration<double>>(d).count());
	}
	[[nodiscard]] std::optional<result> update(std::chrono::duration<double> interval) noexcept {
		using rep_t = typename clock::duration::rep;
		constexpr double max_sec = std::chrono::duration<double>(clock::duration::max()).count() * 0.5;
		double sec = interval.count();
		int64_t ticks = 0;
		if (std::isnan(sec) || sec <= 0.0) ticks = 0;
		else if (!std::isfinite(sec) || sec >= max_sec) ticks = static_cast<int64_t>(std::numeric_limits<rep_t>::max() / 2);
		else ticks = static_cast<int64_t>(std::chrono::duration_cast<typename clock::duration>(interval).count());

		if (auto res = counter_.update(current().time_since_epoch().count(), ticks); res)
			return result{ .index = res->index
				, .last = typename clock::time_point(typename clock::duration(res->last))
				, .cur = typename clock::time_point(typename clock::duration(res->cur)) };
		return std::nullopt;
	}
	[[nodiscard]] std::optional<result> update(double interval_seconds) noexcept {
		return update(std::chrono::duration<double>{ interval_seconds });
	}
	std::optional<result> force_update() noexcept { return update(0); }
	[[nodiscard]] int64_t count() const noexcept { return counter_.current(); }
	void reset() noexcept { counter_.reset(); }
	[[nodiscard]] static typename clock::time_point current() { return clock::now(); }
private:
	rate_limited_counter counter_;
};

template<typename Clock = std::chrono::steady_clock>
class exponential_rate_limiter {
public:
	using clock = Clock;
	using duration = std::chrono::duration<double>;
	using result = rate_limit_result<typename clock::time_point>;

	exponential_rate_limiter(double initial_seconds = 1.0, double factor = 2.0, double max_seconds = 60.0)
		: initial_(initial_seconds), factor_(factor), max_(max_seconds) {
		ASSERT(initial_seconds >= 0 && factor >= 1.0 && max_seconds >= initial_seconds
			, "Invalid exponential_rate_limiter parameters", initial_seconds, factor, max_seconds);
	}

	template<typename D1, typename D2>
	exponential_rate_limiter(const D1& initial, double factor, const D2& max_interval)
		requires(!std::convertible_to<D1, double> && !std::convertible_to<D2, double>)
		: exponential_rate_limiter(
			std::chrono::duration_cast<duration>(initial).count(),
			factor,
			std::chrono::duration_cast<duration>(max_interval).count()) {}

	[[nodiscard]] std::optional<result> update() noexcept {
		return counter_.update(current_interval());
	}

	void reset() noexcept { counter_.reset(); }
	[[nodiscard]] int64_t count() const noexcept { return counter_.count(); }

	[[nodiscard]] duration current_interval() const noexcept {
		int64_t n = counter_.count();
		if (n == 0 || initial_ == 0.0) return duration{ 0 };
		return duration{ std::min(max_, initial_ * std::pow(factor_, static_cast<double>(n - 1))) };
	}

private:
	time_rate_limited_counter<Clock> counter_;
	double initial_, factor_, max_;
};

template<typename Clock = std::chrono::steady_clock>
class rate_limit_guard {
public:
	using clock = Clock;

	rate_limit_guard(time_rate_limited_counter<Clock>* counter) : counter_(counter) { ASSERT(counter); }

	rate_limit_guard& first(int n) noexcept { first_ = n; return *this; }
	rate_limit_guard& every(int n) { ASSERT(n > 0, "Interval needs to be greater than zero", n); n_ = n; return *this; }
	rate_limit_guard& interval(std::chrono::duration<double> d) {
		ASSERT(d >= std::chrono::duration<double>::zero(), "Interval needs to be greater than or equal to zero", d);
		interval_ = d;
		return *this;
	}
	rate_limit_guard& interval(double seconds) { return interval(std::chrono::duration<double>{ seconds }); }

	[[nodiscard]] bool tick() const noexcept {
		auto n = counter_->update(interval_);
		if (!n || (n_ != 1 && n->index % n_ != 1)) return false;
		return first_ < 0 || n->index <= first_ * n_;
	}

private:
	time_rate_limited_counter<Clock>* counter_;
	int64_t first_ = -1, n_ = 1;
	std::chrono::duration<double> interval_{ 0 };
};

}
