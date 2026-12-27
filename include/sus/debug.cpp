#include "debug.hpp"
#include "logging.hpp"

#if !defined(SUS_DISABLE_DEBUG_BREAK) && __has_include(<debugging>)
#include <debugging>
#endif

namespace spaceless::detail {

namespace {
thread_local assert_hook t_assert_hook{};
thread_local int t_expect_throw_depth = 0;
}

scoped_assert_hook::scoped_assert_hook(assert_hook hook) noexcept
	: prev(std::exchange(t_assert_hook, hook)) {}

scoped_assert_hook::~scoped_assert_hook() {
	t_assert_hook = prev;
}

scoped_expect_throw::scoped_expect_throw() noexcept
	: prev_depth(t_expect_throw_depth++) {}

scoped_expect_throw::~scoped_expect_throw() {
	t_expect_throw_depth = prev_depth;
}

static std::string indent_lines(std::string_view s) {
	std::string out;
	out.reserve(s.size() + 64);
	for (char c : s) {
		out.push_back(c);
		if (c == '\n') out.push_back('\t');
	}
	return out;
}

void record_assert_pass() noexcept {
	if (t_assert_hook.on_pass && t_expect_throw_depth == 0)
		t_assert_hook.on_pass(t_assert_hook.ctx);
}

void report_error(std::string_view assertion, std::string_view reason, std::stacktrace trace, std::source_location loc) {
	if (t_expect_throw_depth > 0)
		throw assert_error(std::format("{}{}{}", assertion, reason.empty() ? "" : " : ", reason), std::move(trace), loc);

	if (t_assert_hook.on_failure) {
		bool should_break = t_assert_hook.on_failure(t_assert_hook.ctx, true, assertion, reason, trace, loc);
#if !defined(SUS_DISABLE_DEBUG_BREAK) && __has_include(<debugging>)
		if (should_break) std::breakpoint_if_debugging();
#else
		(void)should_break;
#endif
		throw assert_error(std::format("{}{}{}", assertion, reason.empty() ? "" : " : ", reason), std::move(trace), loc);
	}

#if !defined(SUS_DISABLE_DEBUG_BREAK) && __has_include(<debugging>)
	std::breakpoint_if_debugging();
#endif
	log_dispatcher dispatcher(loc);
	dispatcher.get_proxy(log_level::critical)("\n{}{}{}\nStacktrace:\n\t{}", assertion, reason.empty() ? "." : ": ", reason, indent_lines(std::to_string(trace)));
	logging::flush();
	throw assert_error(std::format("{}{}{}", assertion, reason.empty() ? "" : " : ", reason), std::move(trace), loc);
}

void report_check(std::string_view assertion, std::string_view reason, std::stacktrace trace, std::source_location loc) {
	if (t_assert_hook.on_failure && t_expect_throw_depth == 0) {
		bool should_break = t_assert_hook.on_failure(t_assert_hook.ctx, false, assertion, reason, trace, loc);
#if !defined(SUS_DISABLE_DEBUG_BREAK) && __has_include(<debugging>)
		if (should_break) std::breakpoint_if_debugging();
#else
		(void)should_break;
#endif
		return;
	}
	report_error(assertion, reason, std::move(trace), loc);
}

}
