#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "math.hpp"
#include "stop_watch.hpp"

namespace spaceless::bench {

template<typename T>
inline void do_not_optimize(T&& value) noexcept {
#if defined(__GNUC__) || defined(__clang__)
	if constexpr (std::is_lvalue_reference_v<T>)
		asm volatile("" : "+m"(value) : : "memory");
	else {
		auto copy = value;
		asm volatile("" : "+m"(copy) : : "memory");
	}
#else
	volatile auto* p = &value;
	(void)p;
#endif
}

inline void clobber_memory() noexcept {
#if defined(__GNUC__) || defined(__clang__)
	asm volatile("" : : : "memory");
#endif
}

struct option {
	double warmup_time = 0.05;
	double min_time = 0.2;
	size_t samples = 16;
	size_t min_iters = 1;
	size_t bytes_per_iter = 0;
};

struct result {
	std::string name;
	size_t samples = 0;
	size_t iterations_per_sample = 0;
	double min_ns = 0.0;
	double median_ns = 0.0;
	double mean_ns = 0.0;
	double p99_ns = 0.0;
	double stddev_ns = 0.0;
	double ops_per_sec = 0.0;
	double bytes_per_sec = 0.0;
};

namespace detail {

struct pause_state {
	int depth = 0;
	stop_watch<>::clock::time_point start{};
	stop_watch<>::duration paused{ 0 };
};

inline pause_state& thread_pause_state() noexcept {
	thread_local pause_state st;
	return st;
}

using result_hook_fn = void(*)(void* ctx, const result& res);

struct result_hook {
	result_hook_fn fn = nullptr;
	void* ctx = nullptr;
};

inline result_hook& thread_result_hook() noexcept {
	thread_local result_hook hook;
	return hook;
}

struct scoped_result_hook {
	result_hook prev;
	explicit scoped_result_hook(result_hook h) noexcept : prev(std::exchange(thread_result_hook(), h)) {}
	~scoped_result_hook() { thread_result_hook() = prev; }
	scoped_result_hook(const scoped_result_hook&) = delete;
	scoped_result_hook& operator = (const scoped_result_hook&) = delete;
};

}

class pause_guard {
public:
	pause_guard() noexcept {
		auto& st = detail::thread_pause_state();
		if (st.depth++ == 0)
			st.start = stop_watch<>::clock::now();
	}
	~pause_guard() {
		auto& st = detail::thread_pause_state();
		if (--st.depth == 0)
			st.paused += stop_watch<>::clock::now() - st.start;
	}
	pause_guard(const pause_guard&) = delete;
	pause_guard& operator = (const pause_guard&) = delete;
};

[[nodiscard]] inline pause_guard pause_timing() noexcept { return {}; }

template<typename Fn>
void warmup(Fn&& fn, size_t iterations) {
	for (size_t i = 0; i < iterations; ++i) {
		if constexpr (std::is_void_v<std::invoke_result_t<Fn&>>)
			fn();
		else
			do_not_optimize(fn());
	}
}

template<typename Fn, typename Rep, typename Period>
void warmup(Fn&& fn, std::chrono::duration<Rep, Period> duration) {
	stop_watch<> sw;
	while (sw.elapsed() < duration) {
		if constexpr (std::is_void_v<std::invoke_result_t<Fn&>>)
			fn();
		else
			do_not_optimize(fn());
	}
}

template<typename Fn>
void warmup(Fn&& fn) {
	warmup(std::forward<Fn>(fn), std::chrono::milliseconds(50));
}

template<typename Fn>
result measure(Fn&& fn, option opt = {}, std::string name = {}) {
	if (opt.samples == 0) opt.samples = 1;
	if (opt.min_iters == 0) opt.min_iters = 1;

	auto run_batch = [&](size_t iters) -> double {
		auto& pst = detail::thread_pause_state();
		pst.paused = stop_watch<>::duration{ 0 };
		auto t0 = stop_watch<>::clock::now();
		for (size_t i = 0; i < iters; ++i) {
			if constexpr (std::is_void_v<std::invoke_result_t<Fn&>>)
				fn();
			else
				do_not_optimize(fn());
		}
		auto t1 = stop_watch<>::clock::now();
		double total_ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
		double paused_ns = std::chrono::duration<double, std::nano>(pst.paused).count();
		return total_ns > paused_ns ? (total_ns - paused_ns) : 0.0;
	};

	if (opt.warmup_time > 0.0)
		warmup(fn, std::chrono::duration<double>(opt.warmup_time));

	size_t iters = opt.min_iters;
	double target_sample_ns = (opt.min_time > 0.0 ? (opt.min_time * 1e9) : 5e7) / static_cast<double>(opt.samples);
	if (target_sample_ns < 5e5) target_sample_ns = 5e5;

	while (true) {
		double ns = run_batch(iters);
		if (ns >= target_sample_ns * 0.5 || iters >= (size_t(1) << 28)) break;
		if (ns <= 1.0) iters *= 16;
		else {
			double scale = std::clamp(target_sample_ns / ns, 2.0, 16.0);
			iters = std::max(iters + 1, static_cast<size_t>(static_cast<double>(iters) * scale));
		}
	}

	std::vector<double> per_iter_ns;
	per_iter_ns.reserve(opt.samples);
	accumulator<double> sum_ns;
	for (size_t s = 0; s < opt.samples; ++s) {
		double v = run_batch(iters) / static_cast<double>(iters);
		per_iter_ns.push_back(v);
		sum_ns += v;
	}

	std::sort(per_iter_ns.begin(), per_iter_ns.end());
	double mean = static_cast<double>(sum_ns) / static_cast<double>(per_iter_ns.size());
	accumulator<double> var_acc;
	for (double v : per_iter_ns) {
		double d = v - mean;
		var_acc += d * d;
	}
	double stddev = per_iter_ns.size() > 1
		? std::sqrt(static_cast<double>(var_acc) / static_cast<double>(per_iter_ns.size() - 1))
		: 0.0;

	size_t mid = per_iter_ns.size() / 2;
	double median = (per_iter_ns.size() % 2 == 1)
		? per_iter_ns[mid]
		: 0.5 * (per_iter_ns[mid - 1] + per_iter_ns[mid]);
	size_t p99_idx = std::min(per_iter_ns.size() - 1, static_cast<size_t>(std::ceil(0.99 * static_cast<double>(per_iter_ns.size()))) - 1);

	result res;
	res.name = std::move(name);
	res.samples = per_iter_ns.size();
	res.iterations_per_sample = iters;
	res.min_ns = per_iter_ns.front();
	res.median_ns = median;
	res.mean_ns = mean;
	res.p99_ns = per_iter_ns[p99_idx];
	res.stddev_ns = stddev;
	res.ops_per_sec = median > 0.0 ? (1e9 / median) : 0.0;
	res.bytes_per_sec = (opt.bytes_per_iter > 0 && median > 0.0) ? (static_cast<double>(opt.bytes_per_iter) * 1e9 / median) : 0.0;

	auto& hook = detail::thread_result_hook();
	if (hook.fn) hook.fn(hook.ctx, res);
	return res;
}

}
