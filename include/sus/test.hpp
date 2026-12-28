#pragma once

#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <meta>
#include <optional>
#include <source_location>
#include <stacktrace>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "benchmark.hpp"
#include "console.hpp"
#include "debug.hpp"
#include "progress_bar.hpp"
#include "reflect.hpp"
#include "scope_guard.hpp"
#include "serialize/cli.hpp"
#include "serialize/json.hpp"
#include "time.hpp"

namespace spaceless::ut {

struct tag {
	const char* value = "";
	consteval tag(std::string_view s) : value(std::define_static_string(s)) {}
};

struct name {
	const char* value = "";
	consteval name(std::string_view s) : value(std::define_static_string(s)) {}
};

struct skip {
	const char* reason = "";
	consteval skip(std::string_view s = "") : reason(std::define_static_string(s)) {}
};

struct serial_t {};
inline constexpr serial_t serial{};

struct approx {
	double target = 0.0;
	double rel_tol = 1e-6;
	double abs_tol = 1e-12;

	constexpr explicit approx(double v) noexcept : target(v) {}
	[[nodiscard]] constexpr approx rel(double r) const noexcept { auto a = *this; a.rel_tol = r; return a; }
	[[nodiscard]] constexpr approx abs(double t) const noexcept { auto a = *this; a.abs_tol = t; return a; }

	[[nodiscard]] bool matches(double v) const noexcept {
		if (!std::isfinite(v) || !std::isfinite(target)) return false;
		double diff = std::abs(v - target);
		double scale = std::max(std::abs(v), std::abs(target));
		return diff <= abs_tol || diff <= rel_tol * scale;
	}

	friend bool operator == (double lhs, const approx& rhs) noexcept { return rhs.matches(lhs); }
	friend bool operator == (const approx& lhs, double rhs) noexcept { return lhs.matches(rhs); }
	friend bool operator != (double lhs, const approx& rhs) noexcept { return !rhs.matches(lhs); }
	friend bool operator != (const approx& lhs, double rhs) noexcept { return !lhs.matches(rhs); }
};

struct cli_option {
	[[=arg::short_name('f'), =arg::desc("Substring filter matching suite::test")]] std::string filter;
	[[=arg::short_name('t'), =arg::desc("Run only tests with this tag")]] std::string tag;
	[[=arg::short_name('x'), =arg::desc("Exclude tests matching tag or substring")]] std::string exclude;
	[[=arg::short_name('l'), =arg::desc("List matching tests and exit")]] bool list = false;
	[[=arg::short_name('j'), =arg::desc("Parallel worker threads (0 = hardware concurrency)")]] size_t jobs = 1;
	[[=arg::desc("Shuffle test execution order")]] bool shuffle = false;
	[[=arg::desc("Random seed for shuffling (0 = random)")]] uint64_t seed = 0;
	[[=arg::desc("Repeat test run N times")]] size_t repeat = 1;
	[[=arg::desc("Stop on first failure")]] bool bail = false;
	[[=arg::desc("Trigger debugger breakpoint on failure")]] bool break_on_failure = false;
	[[=arg::desc("Include benchmark cases")]] bool bench = false;
	[[=arg::desc("Save benchmark results to JSON baseline file")]] std::string save_baseline;
	[[=arg::desc("Compare benchmark results against JSON baseline file")]] std::string compare;
	[[=arg::desc("Emit JSON test report")]] bool json = false;
	[[=arg::short_name('v'), =arg::desc("Print passing tests as well")]] bool verbose = false;
	[[=arg::desc("Disable colored output")]] bool no_color = false;
	[[=arg::desc("Disable live progress bar")]] bool no_progress = false;
};

struct failure_record {
	std::string assertion;
	std::string reason;
	std::string file;
	uint32_t line = 0;
	std::vector<std::string> scopes;
	std::vector<std::string> notes;
	std::string stacktrace;
};

struct case_result {
	std::string suite_name;
	std::string test_name;
	std::string full_name;
	bool is_bench = false;
	bool passed = false;
	bool skipped = false;
	std::string skip_reason;
	size_t assertions = 0;
	duration elapsed{ 0 };
	std::vector<failure_record> failures;
	std::vector<bench::result> benchmarks;
	std::optional<size_t> baseline_index;
};

struct run_summary {
	size_t total = 0;
	size_t passed = 0;
	size_t failed = 0;
	size_t skipped = 0;
	size_t assertions = 0;
	uint64_t seed = 0;
	duration elapsed{ 0 };
	std::vector<case_result> cases;
};

namespace detail {

struct skip_exception {
	std::string reason;
};

struct test_case_entry {
	std::string suite_name;
	std::string test_name;
	std::string full_name;
	std::vector<std::string> tags;
	bool is_bench = false;
	bool is_serial = false;
	bool is_skipped = false;
	std::string skip_reason;
	std::function<void()> fn;
};

void register_case(test_case_entry entry);
void add_note(std::string note);
bool push_scope(std::string label);
void pop_scope() noexcept;
bool in_active_case() noexcept;
void record_unexpected_exception(std::string_view assertion, std::string_view reason);
void consume_fatal_failure() noexcept;

}

inline void resume_timing() noexcept {
	bench::resume_timing();
}

inline void pause_timing() noexcept {
	bench::pause_timing();
}

[[noreturn]] inline void skip_test(std::string reason = {}) {
	throw detail::skip_exception{ std::move(reason) };
}

inline void info(std::string note) {
	detail::add_note(std::move(note));
}

template<typename... Args>
void info(std::format_string<decltype(spaceless::detail::format_arg(std::declval<const Args&>()))...> fmt, Args&&... args) {
	detail::add_note(std::format(fmt, spaceless::detail::format_arg(args)...));
}

class case_guard {
public:
	explicit case_guard(std::string label) : active_(detail::push_scope(std::move(label))) {}

	template<typename... Args>
	requires (sizeof...(Args) > 0)
	case_guard(std::format_string<decltype(spaceless::detail::format_arg(std::declval<const Args&>()))...> fmt, Args&&... args)
		: case_guard(std::format(fmt, spaceless::detail::format_arg(args)...)) {}

	~case_guard() {
		if (active_) detail::pop_scope();
	}

	case_guard(const case_guard&) = delete;
	case_guard& operator = (const case_guard&) = delete;

private:
	bool active_ = false;
};

template<typename Fn>
class param_case {
public:
	param_case(std::string_view name, Fn fn, bench::option opt = {})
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
	Self&& with(this Self&& self, bench::option opt) {
		self.opt_ = std::move(opt);
		return std::forward<Self>(self);
	}

	template<typename... Ts, typename... Args>
	requires (sizeof...(Ts) > 0 || sizeof...(Args) > 0)
	void test(Args&&... args) {
		case_guard guard(format_label<Ts...>(args...));
		if (detail::in_active_case()) {
			try {
				invoke<Ts...>(std::forward<Args>(args)...);
			}
			catch (const assert_error&) {
				detail::consume_fatal_failure();
			}
			catch (const detail::skip_exception&) {
				throw;
			}
			catch (const std::exception& e) {
				detail::record_unexpected_exception("uncaught std::exception", e.what());
			}
			catch (...) {
				detail::record_unexpected_exception("uncaught unknown exception", "");
			}
		}
		else {
			invoke<Ts...>(std::forward<Args>(args)...);
		}
	}

	void test() = delete("plain 0-arg _case cannot be used with .test(); use RAII case_guard(...) for plain test blocks");

	template<typename... Ts, typename... Args>
	bench::result bench(Args&&... args) {
		return run_bench<Ts...>(false, false, args...);
	}

	template<typename... Ts, typename... Args>
	bench::result baseline(Args&&... args) {
		return run_bench<Ts...>(false, true, args...);
	}

	template<typename... Ts, typename... Args>
	bench::result bench_paused(Args&&... args) {
		return run_bench<Ts...>(true, false, args...);
	}

	template<typename... Ts, typename... Args>
	bench::result baseline_paused(Args&&... args) {
		return run_bench<Ts...>(true, true, args...);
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
	decltype(auto) invoke(Args&&... args) {
		if constexpr (sizeof...(Ts) > 0)
			return fn_.template operator()<Ts...>(std::forward<Args>(args)...);
		else
			return fn_(std::forward<Args>(args)...);
	}

	template<typename... Ts, typename... Args>
	bench::result run_bench(bool start_paused, bool is_baseline, Args&... args) {
		std::string label = format_label<Ts...>(args...);
		return bench::detail::run_measure([&]() -> decltype(auto) {
			if constexpr (sizeof...(Ts) > 0)
				return fn_.template operator()<Ts...>(args...);
			else
				return fn_(args...);
		}, opt_, std::move(label), start_paused, is_baseline);
	}

	std::string_view name_;
	Fn fn_;
	bench::option opt_;
};

struct case_builder {
	std::string_view name;

	template<typename Fn>
	[[nodiscard]] auto operator = (Fn&& fn) const {
		return param_case<std::decay_t<Fn>>(name, std::forward<Fn>(fn));
	}

	template<typename Fn>
	[[nodiscard]] auto operator () (Fn&& fn) const {
		return param_case<std::decay_t<Fn>>(name, std::forward<Fn>(fn));
	}
};

namespace literals {

[[nodiscard]] constexpr case_builder operator ""_case (const char* s, size_t n) noexcept {
	return case_builder{ std::string_view(s, n) };
}

}

template<typename Derived>
struct suite {
protected:
	template<typename Fn>
	static void warmup(Fn&& fn, size_t iterations) { bench::warmup(std::forward<Fn>(fn), iterations); }

	template<typename Fn>
	static void warmup(Fn&& fn, duration d) { bench::warmup(std::forward<Fn>(fn), d); }

	template<typename Fn>
	static void warmup(Fn&& fn) { bench::warmup(std::forward<Fn>(fn)); }

	template<typename Fn>
	static bench::result measure(Fn&& fn, bench::option opt = {}, std::string label = {}) {
		return bench::measure(std::forward<Fn>(fn), std::move(opt), std::move(label));
	}

	template<typename Fn>
	static bench::result measure_baseline(Fn&& fn, bench::option opt = {}, std::string label = {}) {
		return bench::measure_baseline(std::forward<Fn>(fn), std::move(opt), std::move(label));
	}

	template<typename Fn>
	static bench::result measure_paused(Fn&& fn, bench::option opt = {}, std::string label = {}) {
		return bench::measure_paused(std::forward<Fn>(fn), std::move(opt), std::move(label));
	}

	template<typename Fn>
	static bench::result measure_baseline_paused(Fn&& fn, bench::option opt = {}, std::string label = {}) {
		return bench::measure_baseline_paused(std::forward<Fn>(fn), std::move(opt), std::move(label));
	}

	template<typename SetupFn, typename BenchFn>
	static bench::result measure_with_setup(SetupFn&& setup, BenchFn&& fn, bench::option opt = {}, std::string label = {}) {
		return bench::measure_with_setup(std::forward<SetupFn>(setup), std::forward<BenchFn>(fn), std::move(opt), std::move(label));
	}

	template<typename SetupFn, typename BenchFn>
	static bench::result measure_baseline_with_setup(SetupFn&& setup, BenchFn&& fn, bench::option opt = {}, std::string label = {}) {
		return bench::measure_baseline_with_setup(std::forward<SetupFn>(setup), std::forward<BenchFn>(fn), std::move(opt), std::move(label));
	}

	static void resume_timing() noexcept { ut::resume_timing(); }
	static void pause_timing() noexcept { ut::pause_timing(); }

	template<typename T>
	static void do_not_optimize(T&& v) noexcept { bench::do_not_optimize(std::forward<T>(v)); }

	[[noreturn]] static void skip_test(std::string reason = {}) { ut::skip_test(std::move(reason)); }

	static void info(std::string note) { ut::info(std::move(note)); }

	template<typename... Args>
	static void info(std::format_string<decltype(spaceless::detail::format_arg(std::declval<const Args&>()))...> fmt, Args&&... args) {
		ut::info(fmt, std::forward<Args>(args)...);
	}

	[[nodiscard]] static constexpr ut::approx approx(double v) noexcept { return ut::approx(v); }

private:
	static bool register_suite() {
		constexpr auto suite_name_ann = reflect::annotation<Derived, name>();
		std::string suite_disp = suite_name_ann ? std::string(suite_name_ann->value) : std::string(reflect::name_of<Derived>());

		std::vector<std::string> suite_tags;
		reflect::for_each_annotation<Derived, tag>([&](const tag& tv) {
			suite_tags.emplace_back(tv.value);
		});
		constexpr bool suite_serial = reflect::has_annotation<Derived, serial_t>();
		constexpr auto suite_skip_ann = reflect::annotation<Derived, skip>();
		constexpr bool suite_skipped = suite_skip_ann.has_value();
		std::string suite_skip_reason = suite_skip_ann ? std::string(suite_skip_ann->reason) : std::string{};

		reflect::for_each_method<Derived>([&]<std::meta::info M>() {
			constexpr std::string_view mname = std::meta::identifier_of(M);
			constexpr bool is_test = mname.starts_with("test_");
			constexpr bool is_bench = mname.starts_with("bench_");
			if constexpr (is_test || is_bench) {
				using Ret = typename [:std::meta::return_type_of(M):];
				static_assert(std::meta::parameters_of(M).empty() && std::is_void_v<Ret>
					, "test_* and bench_* methods in ut::suite<Derived> must have signature void()");

				constexpr bool method_serial = suite_serial || reflect::has_annotation<serial_t>(M);
				constexpr auto method_skip_ann = reflect::annotation<skip>(M);
				constexpr bool method_skipped = method_skip_ann.has_value();

				detail::test_case_entry entry;
				entry.suite_name = suite_disp;
				if constexpr (constexpr auto nm = reflect::annotation<name>(M); nm)
					entry.test_name = nm->value;
				else if constexpr (is_test && mname.size() > 5)
					entry.test_name = std::string(mname.substr(5));
				else if constexpr (is_bench && mname.size() > 6)
					entry.test_name = std::string(mname.substr(6));
				else
					entry.test_name = std::string(mname);

				entry.full_name = entry.suite_name + "::" + entry.test_name;
				entry.tags = suite_tags;
				reflect::for_each_annotation<M, tag>([&](const tag& tv) {
					entry.tags.emplace_back(tv.value);
				});
				entry.is_bench = is_bench;
				entry.is_serial = method_serial;
				entry.is_skipped = suite_skipped || method_skipped;
				entry.skip_reason = method_skip_ann ? std::string(method_skip_ann->reason) : suite_skip_reason;

				entry.fn = [] {
					Derived instance;
					if constexpr (requires { instance.setup(); })
						instance.setup();
					SCOPE_EXIT([&] {
						if constexpr (requires { instance.teardown(); })
							instance.teardown();
					});
					instance.[:M:]();
				};
				detail::register_case(std::move(entry));
			}
		});
		return true;
	}

	static inline const bool reg_ = register_suite();
	template<const bool*> struct force_odr {};
	using force_t = force_odr<&reg_>;
};

[[nodiscard]] run_summary run(const cli_option& opt);
[[nodiscard]] int run(int argc, char** argv);

}

template<>
struct std::formatter<spaceless::ut::approx> {
	constexpr auto parse(std::format_parse_context& ctx) { return ctx.begin(); }
	auto format(const spaceless::ut::approx& a, std::format_context& ctx) const {
		return std::format_to(ctx.out(), "approx({:g})", a.target);
	}
};
