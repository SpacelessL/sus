#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "console.hpp"
#include "io.hpp"
#include "math.hpp"
#include "serialize/json.hpp"
#include "stop_watch.hpp"
#include "table.hpp"
#include "time.hpp"

namespace spaceless::bench {

template<typename T>
inline void do_not_optimize(T&& value) noexcept {
#if defined(__GNUC__) || defined(__clang__)
	using U = std::remove_cvref_t<T>;
	constexpr bool reg_ok = (std::is_integral_v<U> || std::is_pointer_v<U> || std::is_enum_v<U>)
		&& sizeof(U) <= sizeof(void*);
	if constexpr (std::is_lvalue_reference_v<T>) {
		if constexpr (std::is_const_v<std::remove_reference_t<T>>) {
			if constexpr (reg_ok)
				asm volatile("" : : "rm"(value) : "memory");
			else
				asm volatile("" : : "m"(value) : "memory");
		}
		else {
			if constexpr (reg_ok)
				asm volatile("" : "+rm"(value) : : "memory");
			else
				asm volatile("" : "+m"(value) : : "memory");
		}
	}
	else {
		auto copy = value;
		if constexpr (reg_ok)
			asm volatile("" : "+rm"(copy) : : "memory");
		else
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
	duration warmup = std::chrono::milliseconds(50);
	duration min_time = std::chrono::milliseconds(200);
	size_t samples = 32;
	size_t min_iters = 1;
	size_t bytes_per_iter = 0;
	size_t items_per_iter = 1;
	std::string unit{};
	bool cold_cache = false;
	uint64_t seed = 0;
};

struct result {
	std::string name;
	std::string unit;
	size_t samples = 0;
	size_t iterations_per_sample = 0;
	size_t items_per_iter = 1;
	duration min{ 0 };
	duration median{ 0 };
	duration mean{ 0 };
	duration mad{ 0 };
	duration iqr{ 0 };
	double rsd = 0.0;
	double ops_per_sec = 0.0;
	double bytes_per_sec = 0.0;
	bool short_sample = false;
};

namespace detail {

struct pause_state {
	int depth = 0;
	stop_watch<>::clock::time_point start{};
	duration paused{ 0 };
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

inline double sorted_quantile(const std::vector<double>& sorted, double q) noexcept {
	if (sorted.empty()) return 0.0;
	if (sorted.size() == 1) return sorted[0];
	double pos = std::clamp(q, 0.0, 1.0) * static_cast<double>(sorted.size() - 1);
	size_t lo = static_cast<size_t>(std::floor(pos));
	size_t hi = std::min(sorted.size() - 1, lo + 1);
	double frac = pos - static_cast<double>(lo);
	return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
}

inline double clock_overhead_sec() noexcept {
	static const double overhead = [] {
		constexpr size_t N = 256;
		std::vector<double> deltas;
		deltas.reserve(N);
		for (size_t i = 0; i < N; ++i) {
			auto t0 = stop_watch<>::clock::now();
			auto t1 = stop_watch<>::clock::now();
			deltas.push_back(duration(t1 - t0).count());
		}
		std::sort(deltas.begin(), deltas.end());
		double med = sorted_quantile(deltas, 0.5);
		return std::max(med, 1e-9);
	}();
	return overhead;
}

inline void evict_cache() {
	constexpr size_t kBytes = 2ull << 20;
	constexpr size_t kWords = kBytes / sizeof(uint64_t);
	constexpr size_t kStride = 64 / sizeof(uint64_t);
	thread_local std::vector<uint64_t> buf(kWords, 1);
	uint64_t acc = 0;
	for (size_t i = 0; i < kWords; i += kStride) {
		buf[i] += 1;
		acc += buf[i];
	}
	do_not_optimize(acc);
	clobber_memory();
}

inline result summarize_samples(std::vector<double> raw_batch_sec, size_t iters, size_t items_per_iter
	, size_t bytes_per_iter, std::string unit, std::string name) {
	items_per_iter = std::max<size_t>(1, items_per_iter);
	result res;
	res.name = std::move(name);
	res.unit = std::move(unit);
	res.samples = raw_batch_sec.size();
	res.iterations_per_sample = iters;
	res.items_per_iter = items_per_iter;
	if (raw_batch_sec.empty()) return res;

	double denom = static_cast<double>(iters) * static_cast<double>(items_per_iter);
	std::vector<double> per_item_sec;
	per_item_sec.reserve(raw_batch_sec.size());
	accumulator<double> sum_s;
	for (double b : raw_batch_sec) {
		double v = b / denom;
		per_item_sec.push_back(v);
		sum_s += v;
	}

	std::sort(raw_batch_sec.begin(), raw_batch_sec.end());
	double med_batch = sorted_quantile(raw_batch_sec, 0.5);
	res.short_sample = med_batch < 20.0 * clock_overhead_sec();

	std::sort(per_item_sec.begin(), per_item_sec.end());
	double med = sorted_quantile(per_item_sec, 0.5);
	double q25 = sorted_quantile(per_item_sec, 0.25);
	double q75 = sorted_quantile(per_item_sec, 0.75);
	double mean_s = static_cast<double>(sum_s) / static_cast<double>(per_item_sec.size());

	std::vector<double> abs_dev;
	abs_dev.reserve(per_item_sec.size());
	for (double v : per_item_sec) abs_dev.push_back(std::abs(v - med));
	std::sort(abs_dev.begin(), abs_dev.end());
	double mad_s = sorted_quantile(abs_dev, 0.5);

	res.min = duration{ per_item_sec.front() };
	res.median = duration{ med };
	res.mean = duration{ mean_s };
	res.mad = duration{ mad_s };
	res.iqr = duration{ std::max(0.0, q75 - q25) };
	res.rsd = med > 0.0 ? (mad_s / med) : 0.0;
	res.ops_per_sec = med > 0.0 ? (1.0 / med) : 0.0;
	double per_iter_med = med * static_cast<double>(items_per_iter);
	res.bytes_per_sec = (bytes_per_iter > 0 && per_iter_med > 0.0) ? (static_cast<double>(bytes_per_iter) / per_iter_med) : 0.0;
	return res;
}

template<typename BatchFn>
size_t calibrate_iters(BatchFn&& run_batch, const option& opt) {
	size_t iters = std::max<size_t>(1, opt.min_iters);
	if (opt.cold_cache) return iters;

	size_t samples = std::max<size_t>(1, opt.samples);
	double target_s = (opt.min_time > duration::zero() ? opt.min_time.count() : 0.05) / static_cast<double>(samples);
	if (target_s < 5e-4) target_s = 5e-4;

	while (true) {
		double s = run_batch(iters);
		if (s >= target_s * 0.5 || iters >= (size_t(1) << 28)) break;
		if (s <= 1e-9) iters *= 16;
		else {
			double scale = std::clamp(target_s / s, 2.0, 16.0);
			iters = std::max(iters + 1, static_cast<size_t>(static_cast<double>(iters) * scale));
		}
	}
	return iters;
}

inline void notify_hook(const result& res) {
	auto& hook = thread_result_hook();
	if (hook.fn) hook.fn(hook.ctx, res);
}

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

template<typename Fn>
void warmup(Fn&& fn, duration d) {
	stop_watch<> sw;
	while (sw.elapsed() < d) {
		if constexpr (std::is_void_v<std::invoke_result_t<Fn&>>)
			fn();
		else
			do_not_optimize(fn());
	}
}

template<typename Fn>
void warmup(Fn&& fn) {
	warmup(std::forward<Fn>(fn), duration{ std::chrono::milliseconds(50) });
}

template<typename Fn>
result measure(Fn&& fn, option opt = {}, std::string name = {}) {
	if (opt.samples == 0) opt.samples = 1;
	if (opt.min_iters == 0) opt.min_iters = 1;
	if (opt.items_per_iter == 0) opt.items_per_iter = 1;

	auto run_batch = [&](size_t iters) -> double {
		if (opt.cold_cache) detail::evict_cache();
		auto& pst = detail::thread_pause_state();
		pst.paused = duration::zero();
		auto t0 = stop_watch<>::clock::now();
		for (size_t i = 0; i < iters; ++i) {
			if constexpr (std::is_void_v<std::invoke_result_t<Fn&>>)
				fn();
			else
				do_not_optimize(fn());
		}
		auto t1 = stop_watch<>::clock::now();
		double total_s = duration(t1 - t0).count();
		double paused_s = pst.paused.count();
		return total_s > paused_s ? (total_s - paused_s) : 0.0;
	};

	if (opt.warmup > duration::zero())
		warmup(fn, opt.warmup);

	size_t iters = detail::calibrate_iters(run_batch, opt);

	std::vector<double> raw_batch_sec;
	raw_batch_sec.reserve(opt.samples);
	for (size_t s = 0; s < opt.samples; ++s)
		raw_batch_sec.push_back(run_batch(iters));

	auto res = detail::summarize_samples(std::move(raw_batch_sec), iters, opt.items_per_iter, opt.bytes_per_iter, opt.unit, std::move(name));
	detail::notify_hook(res);
	return res;
}

template<typename SetupFn, typename BenchFn>
result measure_with_setup(SetupFn&& setup, BenchFn&& fn, option opt = {}, std::string name = {}) {
	if (opt.samples == 0) opt.samples = 1;
	if (opt.min_iters == 0) opt.min_iters = 1;
	if (opt.items_per_iter == 0) opt.items_per_iter = 1;

	auto run_batch = [&](size_t iters) -> double {
		auto& pst = detail::thread_pause_state();
		pst.paused = duration::zero();
		if constexpr (std::invocable<SetupFn&, size_t>) {
			auto state = setup(iters);
			if (opt.cold_cache) detail::evict_cache();
			auto t0 = stop_watch<>::clock::now();
			for (size_t i = 0; i < iters; ++i) {
				if constexpr (std::is_void_v<std::invoke_result_t<BenchFn&, decltype(state)&, size_t>>)
					fn(state, i);
				else
					do_not_optimize(fn(state, i));
			}
			auto t1 = stop_watch<>::clock::now();
			double total_s = duration(t1 - t0).count();
			double paused_s = pst.paused.count();
			return total_s > paused_s ? (total_s - paused_s) : 0.0;
		}
		else {
			auto state = setup();
			if (opt.cold_cache) detail::evict_cache();
			auto t0 = stop_watch<>::clock::now();
			for (size_t i = 0; i < iters; ++i) {
				if constexpr (std::is_void_v<std::invoke_result_t<BenchFn&, decltype(state)&>>)
					fn(state);
				else
					do_not_optimize(fn(state));
			}
			auto t1 = stop_watch<>::clock::now();
			double total_s = duration(t1 - t0).count();
			double paused_s = pst.paused.count();
			return total_s > paused_s ? (total_s - paused_s) : 0.0;
		}
	};

	if (opt.warmup > duration::zero()) {
		stop_watch<> sw;
		while (sw.elapsed() < opt.warmup)
			(void)run_batch(opt.min_iters);
	}

	size_t iters = detail::calibrate_iters(run_batch, opt);

	std::vector<double> raw_batch_sec;
	raw_batch_sec.reserve(opt.samples);
	for (size_t s = 0; s < opt.samples; ++s)
		raw_batch_sec.push_back(run_batch(iters));

	auto res = detail::summarize_samples(std::move(raw_batch_sec), iters, opt.items_per_iter, opt.bytes_per_iter, opt.unit, std::move(name));
	detail::notify_hook(res);
	return res;
}

[[nodiscard]] inline table results_to_table(std::span<const result> results, std::string_view name_prefix = {}, std::optional<size_t> baseline_index = std::nullopt) {
	bool has_throughput = false;
	bool has_custom_unit = false;
	for (const auto& b : results) {
		if (b.bytes_per_sec > 0.0) has_throughput = true;
		if (!b.unit.empty()) has_custom_unit = true;
	}
	bool has_speedup = baseline_index.has_value() && *baseline_index < results.size()
		&& results[*baseline_index].median.count() > 0.0;

	std::string rate_hdr = has_custom_unit ? "Rate" : "Ops/s";
	std::vector<std::string> hdrs = { "Benchmark", "Median", "Mean", "MAD", "Min", rate_hdr };
	if (has_throughput) hdrs.push_back("Throughput");
	if (has_speedup) hdrs.push_back("Speedup");

	table tbl(std::move(hdrs));
	for (size_t c = 1; c < tbl.headers().size(); ++c)
		tbl.set_column_align(c, table_align::right);

	auto st_cyan = console::style{}.fg(console::color::cyan).bold();
	auto st_warn = console::style{}.fg(console::color::yellow);
	double base_med = has_speedup ? results[*baseline_index].median.count() : 0.0;

	for (size_t i = 0; i < results.size(); ++i) {
		const auto& b = results[i];
		std::string bname;
		if (name_prefix.empty()) bname = b.name;
		else if (b.name.empty()) bname = std::string(name_prefix);
		else bname = std::string(name_prefix) + " / " + b.name;

		std::string unit_suffix = b.unit.empty() ? std::string{} : ("/" + b.unit);
		auto r = tbl.add_row();
		r["Benchmark"] = table::cell(bname).with_style(st_cyan);
		r["Median"] = table::cell(format_duration_short(b.median) + unit_suffix, b.median.count());
		r["Mean"] = format_duration_short(b.mean) + unit_suffix;
		std::string mad_str = std::format("{} ({:.1f}%){}", format_duration_short(b.mad), b.rsd * 100.0
			, b.short_sample ? " [short]" : "");
		r["MAD"] = (b.rsd > 0.05 || b.short_sample) ? table::cell(mad_str).with_style(st_warn) : table::cell(mad_str);
		r["Min"] = format_duration_short(b.min) + unit_suffix;
		r[rate_hdr] = b.unit.empty()
			? (format_si(b.ops_per_sec) + "/s")
			: (format_si(b.ops_per_sec) + " " + b.unit + "/s");
		if (has_throughput)
			r["Throughput"] = b.bytes_per_sec > 0.0 ? (format_bytes(b.bytes_per_sec) + "/s") : std::string("--");
		if (has_speedup) {
			double sp = b.median.count() > 0.0 ? (base_med / b.median.count()) : 0.0;
			r["Speedup"] = table::cell(std::format("{:.2f}x", sp), sp);
		}
	}

	if (has_speedup && results.size() > 1)
		tbl.add_color_scale({ "Speedup" }, color_scale::red_to_green());
	else if (results.size() > 1)
		tbl.add_color_scale({ "Median" }, color_scale::green_to_red());
	return tbl;
}

struct group_report {
	std::string title;
	std::optional<size_t> baseline_index;
	std::vector<result> results;
	std::vector<double> speedups;

	[[nodiscard]] table to_table() const {
		return results_to_table(results, {}, baseline_index);
	}
};

class group {
public:
	explicit group(std::string title = {}, option opt = {})
		: title_(std::move(title)), opt_(std::move(opt)) {}

	template<typename Fn>
	group& add(std::string name, Fn&& fn, size_t bytes_per_iter = 0, size_t items_per_iter = 0) {
		auto f = std::forward<Fn>(fn);
		bool cold = opt_.cold_cache;
		entries_.push_back(entry{
			.name = std::move(name),
			.bytes_per_iter = bytes_per_iter > 0 ? bytes_per_iter : opt_.bytes_per_iter,
			.items_per_iter = items_per_iter > 0 ? items_per_iter : std::max<size_t>(1, opt_.items_per_iter),
			.run_batch = [fn = std::move(f), cold](size_t iters) mutable -> double {
				if (cold) detail::evict_cache();
				auto& pst = detail::thread_pause_state();
				pst.paused = duration::zero();
				auto t0 = stop_watch<>::clock::now();
				for (size_t i = 0; i < iters; ++i) {
					if constexpr (std::is_void_v<std::invoke_result_t<decltype(fn)&>>)
						fn();
					else
						do_not_optimize(fn());
				}
				auto t1 = stop_watch<>::clock::now();
				double total_s = duration(t1 - t0).count();
				double paused_s = pst.paused.count();
				return total_s > paused_s ? (total_s - paused_s) : 0.0;
			},
		});
		return *this;
	}

	template<typename Fn>
	group& baseline(std::string name, Fn&& fn, size_t bytes_per_iter = 0, size_t items_per_iter = 0) {
		baseline_index_ = entries_.size();
		return add(std::move(name), std::forward<Fn>(fn), bytes_per_iter, items_per_iter);
	}

	template<typename SetupFn, typename BenchFn>
	group& add_with_setup(std::string name, SetupFn&& setup, BenchFn&& fn, size_t bytes_per_iter = 0, size_t items_per_iter = 0) {
		auto s = std::forward<SetupFn>(setup);
		auto f = std::forward<BenchFn>(fn);
		bool cold = opt_.cold_cache;
		entries_.push_back(entry{
			.name = std::move(name),
			.bytes_per_iter = bytes_per_iter > 0 ? bytes_per_iter : opt_.bytes_per_iter,
			.items_per_iter = items_per_iter > 0 ? items_per_iter : std::max<size_t>(1, opt_.items_per_iter),
			.run_batch = [setup = std::move(s), fn = std::move(f), cold](size_t iters) mutable -> double {
				auto& pst = detail::thread_pause_state();
				pst.paused = duration::zero();
				if constexpr (std::invocable<decltype(setup)&, size_t>) {
					auto state = setup(iters);
					if (cold) detail::evict_cache();
					auto t0 = stop_watch<>::clock::now();
					for (size_t i = 0; i < iters; ++i) {
						if constexpr (std::is_void_v<std::invoke_result_t<decltype(fn)&, decltype(state)&, size_t>>)
							fn(state, i);
						else
							do_not_optimize(fn(state, i));
					}
					auto t1 = stop_watch<>::clock::now();
					double total_s = duration(t1 - t0).count();
					double paused_s = pst.paused.count();
					return total_s > paused_s ? (total_s - paused_s) : 0.0;
				}
				else {
					auto state = setup();
					if (cold) detail::evict_cache();
					auto t0 = stop_watch<>::clock::now();
					for (size_t i = 0; i < iters; ++i) {
						if constexpr (std::is_void_v<std::invoke_result_t<decltype(fn)&, decltype(state)&>>)
							fn(state);
						else
							do_not_optimize(fn(state));
					}
					auto t1 = stop_watch<>::clock::now();
					double total_s = duration(t1 - t0).count();
					double paused_s = pst.paused.count();
					return total_s > paused_s ? (total_s - paused_s) : 0.0;
				}
			},
		});
		return *this;
	}

	template<typename SetupFn, typename BenchFn>
	group& baseline_with_setup(std::string name, SetupFn&& setup, BenchFn&& fn, size_t bytes_per_iter = 0, size_t items_per_iter = 0) {
		baseline_index_ = entries_.size();
		return add_with_setup(std::move(name), std::forward<SetupFn>(setup), std::forward<BenchFn>(fn), bytes_per_iter, items_per_iter);
	}

	[[nodiscard]] group_report run() {
		group_report rep;
		rep.title = title_;
		if (entries_.empty()) return rep;

		size_t samples = std::max<size_t>(1, opt_.samples);
		size_t n = entries_.size();

		if (opt_.warmup > duration::zero()) {
			for (auto& e : entries_) {
				stop_watch<> sw;
				while (sw.elapsed() < opt_.warmup)
					(void)e.run_batch(std::max<size_t>(1, opt_.min_iters));
			}
		}

		std::vector<size_t> iters(n, 1);
		for (size_t i = 0; i < n; ++i)
			iters[i] = detail::calibrate_iters(entries_[i].run_batch, opt_);

		std::vector<size_t> schedule;
		schedule.reserve(n * samples);
		for (size_t s = 0; s < samples; ++s)
			for (size_t i = 0; i < n; ++i)
				schedule.push_back(i);

		uint64_t seed = opt_.seed != 0 ? opt_.seed : 0x517CC1B727220A95ull;
		std::mt19937_64 rng(seed);
		std::shuffle(schedule.begin(), schedule.end(), rng);

		std::vector<std::vector<double>> buckets(n);
		for (auto& b : buckets) b.reserve(samples);

		for (size_t idx : schedule)
			buckets[idx].push_back(entries_[idx].run_batch(iters[idx]));

		rep.baseline_index = baseline_index_.value_or(0);
		rep.results.reserve(n);
		for (size_t i = 0; i < n; ++i) {
			auto r = detail::summarize_samples(std::move(buckets[i]), iters[i], entries_[i].items_per_iter
				, entries_[i].bytes_per_iter, opt_.unit, entries_[i].name);
			result hooked = r;
			if (!title_.empty())
				hooked.name = title_ + " / " + r.name;
			detail::notify_hook(hooked);
			rep.results.push_back(std::move(r));
		}

		double base_med = rep.results[*rep.baseline_index].median.count();
		rep.speedups.reserve(n);
		for (const auto& r : rep.results)
			rep.speedups.push_back((base_med > 0.0 && r.median.count() > 0.0) ? (base_med / r.median.count()) : 0.0);
		return rep;
	}

private:
	struct entry {
		std::string name;
		size_t bytes_per_iter = 0;
		size_t items_per_iter = 1;
		std::function<double(size_t)> run_batch;
	};

	std::string title_;
	option opt_;
	std::optional<size_t> baseline_index_;
	std::vector<entry> entries_;
};

struct baseline_snapshot {
	std::vector<result> results;
};

[[nodiscard]] inline ser::result<> save_baseline(const std::filesystem::path& path, std::span<const result> results) {
	baseline_snapshot snap{ .results = { results.begin(), results.end() } };
	auto json = ser::to_json(snap, { .pretty = true });
	if (!json) return std::unexpected(json.error());
	io::file_writer w(path);
	if (!w.valid()) return std::unexpected(ser::error{ ser::errc::io_error, 0, "failed to open baseline file for write" });
	if (auto r = w.write(*json); !r) return std::unexpected(ser::error{ ser::errc::io_error, 0, "failed to write baseline file" });
	if (auto r = w.finish(); !r) return std::unexpected(ser::error{ ser::errc::io_error, 0, "failed to flush baseline file" });
	return {};
}

[[nodiscard]] inline ser::result<std::vector<result>> load_baseline(const std::filesystem::path& path) {
	io::file_reader r(path);
	if (!r.valid()) return std::unexpected(ser::error{ ser::errc::io_error, 0, "failed to open baseline file for read" });
	auto content = io::read_all_string(r);
	if (!content) return std::unexpected(ser::error{ ser::errc::io_error, 0, "failed to read baseline file" });
	auto parsed = ser::from_json<baseline_snapshot>(*content);
	if (!parsed) return std::unexpected(parsed.error());
	return std::move(parsed->results);
}

[[nodiscard]] inline table diff_table(std::span<const result> current, std::span<const result> baseline) {
	std::unordered_map<std::string_view, const result*> base_map;
	base_map.reserve(baseline.size());
	for (const auto& b : baseline)
		base_map.emplace(b.name, &b);

	table tbl({ "Benchmark", "Baseline", "Current", "Speedup", "Delta (%)" });
	for (size_t c = 1; c < 5; ++c)
		tbl.set_column_align(c, table_align::right);

	auto st_cyan = console::style{}.fg(console::color::cyan).bold();
	for (const auto& cur : current) {
		auto r = tbl.add_row();
		r["Benchmark"] = table::cell(cur.name).with_style(st_cyan);
		r["Current"] = format_duration_short(cur.median);
		auto it = base_map.find(cur.name);
		if (it != base_map.end() && it->second->median.count() > 0.0 && cur.median.count() > 0.0) {
			double b_s = it->second->median.count();
			double c_s = cur.median.count();
			double sp = b_s / c_s;
			double pct = (c_s - b_s) / b_s * 100.0;
			r["Baseline"] = format_duration_short(it->second->median);
			r["Speedup"] = table::cell(std::format("{:.2f}x", sp), sp);
			r["Delta (%)"] = table::cell(std::format("{:+.1f}%", pct), pct);
		}
		else {
			r["Baseline"] = std::string("--");
			r["Speedup"] = std::string("--");
			r["Delta (%)"] = std::string("--");
		}
	}
	if (current.size() > 0)
		tbl.add_color_scale({ "Delta (%)" }, color_scale::diverging(0.0));
	return tbl;
}

}
