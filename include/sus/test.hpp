#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <meta>
#include <source_location>
#include <stacktrace>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "benchmark.hpp"
#include "console.hpp"
#include "debug.hpp"
#include "progress_bar.hpp"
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

struct bench_t {};
inline constexpr bench_t bench{};

struct ignore_t {};
inline constexpr ignore_t ignore{};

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
	[[=arg::short_name('j'), =arg::desc("Parallel worker threads (0 = hardware concurrency)")]] int jobs = 1;
	[[=arg::desc("Shuffle test execution order")]] bool shuffle = false;
	[[=arg::desc("Random seed for shuffling (0 = random)")]] uint64_t seed = 0;
	[[=arg::desc("Repeat test run N times")]] int repeat = 1;
	[[=arg::desc("Stop on first failure")]] bool bail = false;
	[[=arg::desc("Trigger debugger breakpoint on failure")]] bool break_on_failure = false;
	[[=arg::desc("Include benchmark cases")]] bool bench = false;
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
	double elapsed_ms = 0.0;
	std::vector<failure_record> failures;
	std::vector<bench::result> benchmarks;
};

struct run_summary {
	size_t total = 0;
	size_t passed = 0;
	size_t failed = 0;
	size_t skipped = 0;
	size_t assertions = 0;
	uint64_t seed = 0;
	double elapsed_ms = 0.0;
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

template<typename Derived>
struct suite {
protected:
	template<typename Fn>
	static void warmup(Fn&& fn, size_t iterations) { bench::warmup(std::forward<Fn>(fn), iterations); }

	template<typename Fn, typename Rep, typename Period>
	static void warmup(Fn&& fn, std::chrono::duration<Rep, Period> duration) { bench::warmup(std::forward<Fn>(fn), duration); }

	template<typename Fn>
	static void warmup(Fn&& fn) { bench::warmup(std::forward<Fn>(fn)); }

	template<typename Fn>
	static bench::result measure(Fn&& fn, bench::option opt = {}, std::string label = {}) {
		return bench::measure(std::forward<Fn>(fn), opt, std::move(label));
	}

	[[nodiscard]] static bench::pause_guard pause_timing() noexcept { return bench::pause_timing(); }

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
		constexpr auto r = std::meta::dealias(^^Derived);
		constexpr auto ctx = std::meta::access_context::unchecked();

		std::string suite_disp;
		if constexpr (!std::meta::annotations_of_with_type(r, ^^name).empty()) {
			constexpr auto ann = std::meta::extract<name>(std::meta::annotations_of_with_type(r, ^^name)[0]);
			suite_disp = ann.value;
		}
		else if constexpr (std::meta::has_identifier(r))
			suite_disp = std::string(std::meta::identifier_of(r));
		else
			suite_disp = std::string(std::meta::display_string_of(r));

		std::vector<std::string> suite_tags;
		template for (constexpr auto a : std::define_static_array(std::meta::annotations_of_with_type(r, ^^tag))) {
			constexpr auto tv = std::meta::extract<tag>(a);
			suite_tags.emplace_back(tv.value);
		}
		constexpr bool suite_serial = !std::meta::annotations_of_with_type(r, ^^serial_t).empty();
		constexpr bool suite_skipped = !std::meta::annotations_of_with_type(r, ^^skip).empty();
		std::string suite_skip_reason;
		if constexpr (suite_skipped) {
			constexpr auto sv = std::meta::extract<skip>(std::meta::annotations_of_with_type(r, ^^skip)[0]);
			suite_skip_reason = sv.reason;
		}

		template for (constexpr auto m : std::define_static_array(std::meta::members_of(r, ctx))) {
			if constexpr (std::meta::is_function(m)
				&& !std::meta::is_special_member_function(m)
				&& !std::meta::is_operator_function(m)
				&& !std::meta::is_conversion_function(m)
				&& !std::meta::is_static_member(m)
				&& std::meta::is_public(m)
				&& std::meta::has_identifier(m)) {
				constexpr std::string_view mname = std::meta::identifier_of(m);
				constexpr bool is_ignored = !std::meta::annotations_of_with_type(m, ^^ignore_t).empty();
				constexpr bool is_lifecycle = (mname == "setup" || mname == "teardown");
				if constexpr (!is_ignored && !is_lifecycle) {
					using Ret = typename [:std::meta::return_type_of(m):];
					static_assert(std::meta::parameters_of(m).empty() && std::is_void_v<Ret>
						, "Public non-static methods in ut::suite<Derived> must be void() (make helpers private or annotate [[=ut::ignore]])");

					constexpr bool method_bench = !std::meta::annotations_of_with_type(m, ^^bench_t).empty() || mname.starts_with("bench_");
					constexpr bool method_serial = suite_serial || !std::meta::annotations_of_with_type(m, ^^serial_t).empty();
					constexpr bool method_skipped = !std::meta::annotations_of_with_type(m, ^^skip).empty();

					detail::test_case_entry entry;
					entry.suite_name = suite_disp;
					if constexpr (!std::meta::annotations_of_with_type(m, ^^name).empty()) {
						constexpr auto nm = std::meta::extract<name>(std::meta::annotations_of_with_type(m, ^^name)[0]);
						entry.test_name = nm.value;
					}
					else
						entry.test_name = std::string(mname);

					entry.full_name = entry.suite_name + "::" + entry.test_name;
					entry.tags = suite_tags;
					template for (constexpr auto a : std::define_static_array(std::meta::annotations_of_with_type(m, ^^tag))) {
						constexpr auto tv = std::meta::extract<tag>(a);
						entry.tags.emplace_back(tv.value);
					}
					entry.is_bench = method_bench;
					entry.is_serial = method_serial;
					entry.is_skipped = suite_skipped || method_skipped;
					if constexpr (method_skipped) {
						constexpr auto sv = std::meta::extract<skip>(std::meta::annotations_of_with_type(m, ^^skip)[0]);
						entry.skip_reason = sv.reason;
					}
					else
						entry.skip_reason = suite_skip_reason;

					entry.fn = [] {
						Derived instance;
						if constexpr (requires { instance.setup(); })
							instance.setup();
						SCOPE_EXIT([&] {
							if constexpr (requires { instance.teardown(); })
								instance.teardown();
						});
						instance.[:m:]();
					};
					detail::register_case(std::move(entry));
				}
			}
		}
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
