#pragma once

#include <string>
#include <stdexcept>
#include <format>
#include <stacktrace>
#include <source_location>

#include "macro.hpp"

namespace spaceless {

struct assert_error : std::runtime_error {
	std::stacktrace trace;
	std::source_location loc;
	assert_error(const std::string& err_msg, std::stacktrace trace, std::source_location loc) : std::runtime_error(err_msg), trace(std::move(trace)), loc(std::move(loc)) {}
};

namespace detail {
template<typename T>
struct format_arg_hook {
	static const T& wrap(const T& x) noexcept { return x; }
};

template<typename T>
decltype(auto) format_arg(const T& x) noexcept {
	if constexpr (std::formattable<std::remove_cvref_t<T>, char>)
		return (x);
	else
		return format_arg_hook<std::remove_cvref_t<T>>::wrap(x);
}

std::string get_error_reason(std::string_view reason, auto&&... args) { return (std::format("{}{}", reason, sizeof...(args) ? "\n\twherein:" : "") + ... + args); }
[[noreturn]] void report_error(std::string_view assertion, std::string_view reason = "", std::stacktrace trace = std::stacktrace::current(), std::source_location loc = std::source_location::current());
}

#define SHOW(x) std::format("{}:\t{}", #x, ::spaceless::detail::format_arg(x))

#define SUS_DETAIL_SHOW_ARG(x) , "\n\t\t" + SHOW(x)
#define SUS_DETAIL_SHOW_ARGS(...) FOR_EACH(SUS_DETAIL_SHOW_ARG, __VA_ARGS__)

#define SUS_DETAIL_ASSERT_IMPL(assertion, value, ...) \
do { \
	if (!(value)) [[unlikely]] \
		::spaceless::detail::report_error(assertion \
			__VA_OPT__(, ::spaceless::detail::get_error_reason(FIRST_ONLY(__VA_ARGS__) SUS_DETAIL_SHOW_ARGS(FIRST_IGNORED(__VA_ARGS__))))); \
} while (false)

#ifdef SUS_DISABLE_DEBUG_MESSAGES
#define ASSERT(value, ...) SUS_DETAIL_ASSERT_IMPL("ASSERT() failed", value)
#else
#define ASSERT(value, ...) SUS_DETAIL_ASSERT_IMPL("ASSERT(" #value ") failed", value, __VA_ARGS__)
#endif

#if defined(NDEBUG) && !defined(SUS_ENABLE_DEBUG_MACROS) && !defined(SUS_DISABLE_DEBUG_MACROS)
#define SUS_DISABLE_DEBUG_MACROS
#endif

#ifdef SUS_DISABLE_DEBUG_MACROS
#define DASSERT(...) ((void)0)
#else
#define DASSERT(...) ASSERT(__VA_ARGS__)
#endif

#define UNREACHABLE(...) SUS_DETAIL_ASSERT_IMPL("UNREACHABLE", false, __VA_ARGS__)
#define UNIMPLEMENTED(...) SUS_DETAIL_ASSERT_IMPL("UNIMPLEMENTED", false, __VA_ARGS__)

}
 