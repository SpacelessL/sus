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
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../io/console.hpp"
#include "../diag/debug.hpp"
#include "../io/io.hpp"
#include "../math/math.hpp"
#include "../core/reflect.hpp"
#include "../core/scope_guard.hpp"
#include "../serialize/json.hpp"
#include "../time/stop_watch.hpp"
#include "../io/table.hpp"
#include "../time/time.hpp"

namespace spaceless::bench {

template<typename T>
inline void do_not_optimize(T&& value) noexcept {
#if defined(__GNUC__) || defined(__clang__)
	using U = std::remove_cvref_t<T>;
	constexpr bool reg_ok = (std::is_integral_v<U> || std::is_pointer_v<U> || std::is_enum_v<U>)
		&& sizeof(U) <= sizeof(void*);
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
	bool timer_bias = false;
};

namespace detail {

struct timer_state {
	bool active = false;
	bool running = false;
	stop_watch<>::clock::time_point seg_start{};
	duration accumulated{ 0 };
	size_t transitions = 0;
};

inline timer_state& thread_timer_state() noexcept {
	thread_local timer_state st;
	return st;
}

using result_hook_fn = void(*)(void* ctx, const result& res, bool is_baseline);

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

struct batch_sample {
	double timed_s = 0.0;
	double wall_s = 0.0;
	size_t transitions = 0;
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

inline result summarize_samples(std::vector<double> raw_batch_sec, std::vector<double> transitions
	, size_t iters, size_t items_per_iter, size_t bytes_per_iter, std::string unit, std::string name) {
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
	double clk_ovh = clock_overhead_sec();
	res.short_sample = med_batch < 20.0 * clk_ovh;

	if (!transitions.empty()) {
		std::sort(transitions.begin(), transitions.end());
		double med_trans = sorted_quantile(transitions, 0.5);
		res.timer_bias = (med_trans > 0.0) && (med_trans * clk_ovh > 0.05 * med_batch);
	}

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
		batch_sample s = run_batch(iters);
		if (s.timed_s >= target_s * 0.5 || s.wall_s >= target_s * 2.0 || iters >= (size_t(1) << 28))
			break;
		double eff = std::max(s.timed_s, s.wall_s * 0.25);
		if (eff <= 1e-9) iters *= 16;
		else {
			double scale = std::clamp(target_s / eff, 2.0, 16.0);
			iters = std::max(iters + 1, static_cast<size_t>(static_cast<double>(iters) * scale));
		}
	}
	return iters;
}

inline void notify_hook(const result& res, bool is_baseline) {
	auto& hook = thread_result_hook();
	if (hook.fn) hook.fn(hook.ctx, res, is_baseline);
}

template<typename Fn>
inline void invoke_bench_fn(Fn& fn) {
	if constexpr (std::is_void_v<std::invoke_result_t<Fn&>>)
		fn();
	else
		do_not_optimize(fn());
}

template<typename Fn>
result run_measure(Fn&& fn, option opt, std::string name, bool start_paused, bool is_baseline) {
	if (opt.samples == 0) opt.samples = 1;
	if (opt.min_iters == 0) opt.min_iters = 1;
	if (opt.items_per_iter == 0) opt.items_per_iter = 1;

	auto run_batch = [&](size_t iters) -> batch_sample {
		if (opt.cold_cache) evict_cache();
		auto& st = thread_timer_state();
		st.active = true;
		st.accumulated = duration::zero();
		st.transitions = 0;
		SCOPE_EXIT([&] {
			st.active = false;
			st.running = false;
		});

		auto wall_t0 = stop_watch<>::clock::now();
		if (start_paused) {
			st.running = false;
			for (size_t i = 0; i < iters; ++i) {
				st.running = false;
				invoke_bench_fn(fn);
				if (st.running) {
					st.accumulated += stop_watch<>::clock::now() - st.seg_start;
					st.running = false;
					++st.transitions;
				}
			}
		}
		else {
			st.running = true;
			st.seg_start = wall_t0;
			for (size_t i = 0; i < iters; ++i)
				invoke_bench_fn(fn);
			if (st.running) {
				st.accumulated += stop_watch<>::clock::now() - st.seg_start;
				st.running = false;
			}
		}
		auto wall_t1 = stop_watch<>::clock::now();
		return { st.accumulated.count(), duration(wall_t1 - wall_t0).count(), st.transitions };
	};

	if (opt.warmup > duration::zero()) {
		stop_watch<> sw;
		while (sw.elapsed() < opt.warmup)
			(void)run_batch(opt.min_iters);
	}

	size_t iters = calibrate_iters(run_batch, opt);

	std::vector<double> raw_batch_sec;
	std::vector<double> trans;
	raw_batch_sec.reserve(opt.samples);
	trans.reserve(opt.samples);
	for (size_t s = 0; s < opt.samples; ++s) {
		auto b = run_batch(iters);
		raw_batch_sec.push_back(b.timed_s);
		trans.push_back(static_cast<double>(b.transitions));
	}

	auto res = summarize_samples(std::move(raw_batch_sec), std::move(trans), iters
		, opt.items_per_iter, opt.bytes_per_iter, opt.unit, std::move(name));
	notify_hook(res, is_baseline);
	return res;
}

template<typename SetupFn, typename BenchFn>
result run_measure_with_setup(SetupFn&& setup, BenchFn&& fn, option opt, std::string name, bool is_baseline) {
	if (opt.samples == 0) opt.samples = 1;
	if (opt.min_iters == 0) opt.min_iters = 1;
	if (opt.items_per_iter == 0) opt.items_per_iter = 1;

	auto run_batch = [&](size_t iters) -> batch_sample {
		auto& st = thread_timer_state();
		SCOPE_EXIT([&] {
			st.active = false;
			st.running = false;
		});
		auto wall_t0 = stop_watch<>::clock::now();
		if constexpr (std::invocable<SetupFn&, size_t>) {
			auto state = setup(iters);
			if (opt.cold_cache) evict_cache();
			st.active = true;
			st.running = true;
			st.accumulated = duration::zero();
			st.transitions = 0;
			st.seg_start = stop_watch<>::clock::now();
			for (size_t i = 0; i < iters; ++i) {
				if constexpr (std::is_void_v<std::invoke_result_t<BenchFn&, decltype(state)&, size_t>>)
					fn(state, i);
				else
					do_not_optimize(fn(state, i));
			}
			if (st.running) {
				st.accumulated += stop_watch<>::clock::now() - st.seg_start;
				st.running = false;
			}
			st.active = false;
		}
		else {
			auto state = setup();
			if (opt.cold_cache) evict_cache();
			st.active = true;
			st.running = true;
			st.accumulated = duration::zero();
			st.transitions = 0;
			st.seg_start = stop_watch<>::clock::now();
			for (size_t i = 0; i < iters; ++i) {
				if constexpr (std::is_void_v<std::invoke_result_t<BenchFn&, decltype(state)&>>)
					fn(state);
				else
					do_not_optimize(fn(state));
			}
			if (st.running) {
				st.accumulated += stop_watch<>::clock::now() - st.seg_start;
				st.running = false;
			}
			st.active = false;
		}
		auto wall_t1 = stop_watch<>::clock::now();
		return { st.accumulated.count(), duration(wall_t1 - wall_t0).count(), st.transitions };
	};

	if (opt.warmup > duration::zero()) {
		stop_watch<> sw;
		while (sw.elapsed() < opt.warmup)
			(void)run_batch(opt.min_iters);
	}

	size_t iters = calibrate_iters(run_batch, opt);

	std::vector<double> raw_batch_sec;
	std::vector<double> trans;
	raw_batch_sec.reserve(opt.samples);
	trans.reserve(opt.samples);
	for (size_t s = 0; s < opt.samples; ++s) {
		auto b = run_batch(iters);
		raw_batch_sec.push_back(b.timed_s);
		trans.push_back(static_cast<double>(b.transitions));
	}

	auto res = summarize_samples(std::move(raw_batch_sec), std::move(trans), iters
		, opt.items_per_iter, opt.bytes_per_iter, opt.unit, std::move(name));
	notify_hook(res, is_baseline);
	return res;
}

}

inline void resume_timing() noexcept {
	auto& st = detail::thread_timer_state();
	if (st.active && !st.running) {
		st.seg_start = stop_watch<>::clock::now();
		st.running = true;
	}
}

inline void pause_timing() noexcept {
	auto& st = detail::thread_timer_state();
	if (st.active && st.running) {
		st.accumulated += stop_watch<>::clock::now() - st.seg_start;
		st.running = false;
		++st.transitions;
	}
}

template<typename Fn>
void warmup(Fn&& fn, size_t iterations) {
	for (size_t i = 0; i < iterations; ++i)
		detail::invoke_bench_fn(fn);
}

template<typename Fn>
void warmup(Fn&& fn, duration d) {
	stop_watch<> sw;
	while (sw.elapsed() < d)
		detail::invoke_bench_fn(fn);
}

template<typename Fn>
void warmup(Fn&& fn) {
	warmup(std::forward<Fn>(fn), duration{ std::chrono::milliseconds(50) });
}

template<typename Fn>
result measure(Fn&& fn, option opt = {}, std::string name = {}) {
	return detail::run_measure(std::forward<Fn>(fn), std::move(opt), std::move(name), false, false);
}

template<typename SetupFn, typename BenchFn>
result measure_with_setup(SetupFn&& setup, BenchFn&& fn, option opt = {}, std::string name = {}) {
	return detail::run_measure_with_setup(std::forward<SetupFn>(setup), std::forward<BenchFn>(fn), std::move(opt), std::move(name), false);
}

template<typename Fn>
class bench_case {
public:
	bench_case(std::string_view name, Fn fn, option opt = {})
		: name_(name), fn_(std::move(fn)), opt_(std::move(opt)) {}

	template<typename Self>
	Self&& warmup(this Self&& self, duration d) noexcept {
		self.opt_.warmup = d;
		return std::forward<Self>(self);
	}

	template<typename Self>
	Self&& min_time(this Self&& self, duration d) noexcept {
		self.opt_.min_time = d;
		return std::forward<Self>(self);
	}

	template<typename Self>
	Self&& samples(this Self&& self, size_t n) noexcept {
		self.opt_.samples = n;
		return std::forward<Self>(self);
	}

	template<typename Self>
	Self&& min_iters(this Self&& self, size_t n) noexcept {
		self.opt_.min_iters = n;
		return std::forward<Self>(self);
	}

	template<typename Self>
	Self&& bytes_per_iter(this Self&& self, size_t n) noexcept {
		self.opt_.bytes_per_iter = n;
		return std::forward<Self>(self);
	}

	template<typename Self>
	Self&& items_per_iter(this Self&& self, size_t n) noexcept {
		self.opt_.items_per_iter = n;
		return std::forward<Self>(self);
	}

	template<typename Self>
	Self&& unit(this Self&& self, std::string u) {
		self.opt_.unit = std::move(u);
		return std::forward<Self>(self);
	}

	template<typename Self>
	Self&& cold_cache(this Self&& self, bool on = true) noexcept {
		self.opt_.cold_cache = on;
		return std::forward<Self>(self);
	}

	template<typename Self>
	Self&& with(this Self&& self, option opt) {
		self.opt_ = std::move(opt);
		return std::forward<Self>(self);
	}

	template<typename... Ts, typename... Args>
	result run(Args&&... args) {
		return execute<Ts...>(false, false, args...);
	}

	template<typename... Ts, typename... Args>
	result baseline(Args&&... args) {
		return execute<Ts...>(false, true, args...);
	}

	template<typename... Ts, typename... Args>
	result run_paused(Args&&... args) {
		return execute<Ts...>(true, false, args...);
	}

	template<typename... Ts, typename... Args>
	result baseline_paused(Args&&... args) {
		return execute<Ts...>(true, true, args...);
	}

private:
	template<typename... Ts, typename... Args>
	std::string format_label(const Args&... args) const {
		std::string label(name_);
		if constexpr (sizeof...(Ts) > 0) {
			label.push_back('<');
			bool first = true;
			(([&] {
				if (!first) label += ", ";
				first = false;
				label += reflect::display_name_of<Ts>();
			}()), ...);
			label.push_back('>');
		}
		if constexpr (sizeof...(Args) > 0) {
			label.push_back('(');
			bool first = true;
			(([&] {
				if (!first) label += ", ";
				first = false;
				label += std::format("{}", spaceless::detail::format_arg(args));
			}()), ...);
			label.push_back(')');
		}
		return label;
	}

	template<typename... Ts, typename... Args>
	result execute(bool start_paused, bool is_baseline, Args&... args) {
		std::string label = format_label<Ts...>(args...);
		return detail::run_measure([&]() -> decltype(auto) {
			if constexpr (sizeof...(Ts) > 0)
				return fn_.template operator()<Ts...>(args...);
			else
				return fn_(args...);
		}, opt_, std::move(label), start_paused, is_baseline);
	}

	std::string name_;
	Fn fn_;
	option opt_;
};

struct bench_builder {
	std::string_view name;

	template<typename Fn>
	[[nodiscard]] auto operator = (Fn&& fn) const {
		return bench_case<std::decay_t<Fn>>(name, std::forward<Fn>(fn));
	}

	template<typename Fn>
	[[nodiscard]] auto operator () (Fn&& fn) const {
		return bench_case<std::decay_t<Fn>>(name, std::forward<Fn>(fn));
	}
};

namespace literals {

[[nodiscard]] constexpr bench_builder operator ""_bench (const char* s, size_t n) noexcept {
	return bench_builder{ std::string_view(s, n) };
}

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
		const char* flag = b.timer_bias ? " [timer-bias]" : (b.short_sample ? " [short]" : "");
		std::string mad_str = std::format("{} ({:.1f}%){}", format_duration_short(b.mad), b.rsd * 100.0, flag);
		r["MAD"] = (b.rsd > 0.05 || b.short_sample || b.timer_bias)
			? table::cell(mad_str).with_style(st_warn)
			: table::cell(mad_str);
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
		std::string unit_suffix = cur.unit.empty() ? std::string{} : ("/" + cur.unit);
		auto r = tbl.add_row();
		r["Benchmark"] = table::cell(cur.name).with_style(st_cyan);
		r["Current"] = format_duration_short(cur.median) + unit_suffix;
		auto it = base_map.find(cur.name);
		if (it != base_map.end() && it->second->median.count() > 0.0 && cur.median.count() > 0.0) {
			double b_s = it->second->median.count();
			double c_s = cur.median.count();
			double sp = b_s / c_s;
			double pct = (c_s - b_s) / b_s * 100.0;
			std::string b_suffix = it->second->unit.empty() ? std::string{} : ("/" + it->second->unit);
			r["Baseline"] = format_duration_short(it->second->median) + b_suffix;
			r["Speedup"] = table::cell(std::format("{:.2f}x", sp), sp);
			r["Delta (%)"] = table::cell(std::format("{:+.1f}%", pct), pct);
		}
		else {
			r["Baseline"] = std::string("--");
			r["Speedup"] = std::string("--");
			r["Delta (%)"] = std::string("--");
		}
	}
	if (!current.empty())
		tbl.add_color_scale({ "Delta (%)" }, color_scale::diverging(0.0));
	return tbl;
}

}
