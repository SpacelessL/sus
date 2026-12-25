#pragma once

#include <format>
#include <meta>
#include <source_location>
#include <stacktrace>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "macro.hpp"

namespace spaceless {

template<typename T>
[[nodiscard]] consteval std::string_view type_name() noexcept {
	return std::meta::display_string_of(^^T);
}

struct assert_error : std::runtime_error {
	std::stacktrace trace;
	std::source_location loc;
	assert_error(const std::string& err_msg, std::stacktrace trace, std::source_location loc) : std::runtime_error(err_msg), trace(std::move(trace)), loc(std::move(loc)) {}
};

namespace detail {

template<typename T>
struct format_arg_hook {
	static constexpr bool specialized = false;
	static const T& wrap(const T& x) noexcept { return x; }
};

template<typename T>
decltype(auto) format_arg(const T& x);

template<typename T>
std::string debug_format_fallback(const T& x) {
	using U = std::remove_cvref_t<T>;
	if constexpr (std::is_pointer_v<U>) {
		if constexpr (std::is_function_v<std::remove_pointer_t<U>>)
			return x ? std::format("<{} @ fn>", type_name<U>()) : std::string("nullptr");
		else
			return x ? std::format("{}", static_cast<const void*>(x)) : std::string("nullptr");
	}
	else if constexpr (std::is_class_v<U>) {
		constexpr auto r = std::meta::dealias(^^U);
		constexpr auto ctx = std::meta::access_context::unchecked();
		static constexpr auto members = std::define_static_array(std::meta::nonstatic_data_members_of(r, ctx));
		if constexpr (members.size() > 0 && std::is_aggregate_v<U>) {
			std::string out;
			if constexpr (std::meta::has_identifier(r))
				out += std::meta::identifier_of(r);
			out += "{ ";
			bool first = true;
			template for (constexpr auto m : members) {
				if (!first) out += ", ";
				first = false;
				out += std::meta::identifier_of(m);
				out += ": ";
				out += std::format("{}", format_arg(x.[:m:]));
			}
			out += " }";
			return out;
		}
		else
			return std::format("<{} @ {}>", type_name<U>(), static_cast<const void*>(&x));
	}
	else
		return std::format("<{} @ {}>", type_name<U>(), static_cast<const void*>(&x));
}

template<typename T>
decltype(auto) format_arg(const T& x) {
	using U = std::remove_cvref_t<T>;
	if constexpr (std::formattable<U, char>)
		return (x);
	else if constexpr (format_arg_hook<U>::specialized)
		return format_arg_hook<U>::wrap(x);
	else
		return debug_format_fallback(x);
}

struct assert_expr_result {
	bool ok;
	std::string expanded;
	explicit operator bool () const noexcept { return ok; }
};

template<typename L>
struct expr_lhs {
	L lhs;

	explicit operator bool () const noexcept { return static_cast<bool>(lhs); }

	template<typename R>
	assert_expr_result operator == (const R& rhs) const {
		if (static_cast<bool>(lhs == rhs)) [[likely]] return { true, {} };
		return { false, std::format("{} == {}", format_arg(lhs), format_arg(rhs)) };
	}
	template<typename R>
	assert_expr_result operator != (const R& rhs) const {
		if (static_cast<bool>(lhs != rhs)) [[likely]] return { true, {} };
		return { false, std::format("{} != {}", format_arg(lhs), format_arg(rhs)) };
	}
	template<typename R>
	assert_expr_result operator < (const R& rhs) const {
		if (static_cast<bool>(lhs < rhs)) [[likely]] return { true, {} };
		return { false, std::format("{} < {}", format_arg(lhs), format_arg(rhs)) };
	}
	template<typename R>
	assert_expr_result operator <= (const R& rhs) const {
		if (static_cast<bool>(lhs <= rhs)) [[likely]] return { true, {} };
		return { false, std::format("{} <= {}", format_arg(lhs), format_arg(rhs)) };
	}
	template<typename R>
	assert_expr_result operator > (const R& rhs) const {
		if (static_cast<bool>(lhs > rhs)) [[likely]] return { true, {} };
		return { false, std::format("{} > {}", format_arg(lhs), format_arg(rhs)) };
	}
	template<typename R>
	assert_expr_result operator >= (const R& rhs) const {
		if (static_cast<bool>(lhs >= rhs)) [[likely]] return { true, {} };
		return { false, std::format("{} >= {}", format_arg(lhs), format_arg(rhs)) };
	}

	template<typename R>
	auto operator << (const R& rhs) const {
		auto v = lhs << rhs;
		return expr_lhs<decltype(v)>{ std::move(v) };
	}
	template<typename R>
	auto operator >> (const R& rhs) const {
		auto v = lhs >> rhs;
		return expr_lhs<decltype(v)>{ std::move(v) };
	}
	template<typename R>
	auto operator & (const R& rhs) const {
		auto v = lhs & rhs;
		return expr_lhs<decltype(v)>{ std::move(v) };
	}
	template<typename R>
	auto operator | (const R& rhs) const {
		auto v = lhs | rhs;
		return expr_lhs<decltype(v)>{ std::move(v) };
	}
	template<typename R>
	auto operator ^ (const R& rhs) const {
		auto v = lhs ^ rhs;
		return expr_lhs<decltype(v)>{ std::move(v) };
	}
};

struct decomposer {
	template<typename L>
	expr_lhs<const L&> operator << (const L& lhs) const noexcept { return { lhs }; }
};

inline assert_expr_result eval_assert(assert_expr_result r) noexcept { return r; }
inline assert_expr_result eval_assert(bool b) noexcept { return { b, {} }; }
template<typename L>
inline assert_expr_result eval_assert(const expr_lhs<L>& e) noexcept { return { static_cast<bool>(e), {} }; }

inline std::string get_error_reason(std::string_view expanded) {
	if (expanded.empty()) return {};
	return std::format("\n\texpanded:\t{}", expanded);
}

inline std::string get_error_reason(std::string_view expanded, std::string_view reason, auto&&... args) {
	std::string out(reason);
	if (!expanded.empty()) {
		out += "\n\texpanded:\t";
		out += expanded;
	}
	if constexpr (sizeof...(args) > 0) {
		out += "\n\twherein:";
		((out += args), ...);
	}
	return out;
}

[[noreturn]] void report_error(std::string_view assertion, std::string_view reason = "", std::stacktrace trace = std::stacktrace::current(1), std::source_location loc = std::source_location::current());

}

#define SHOW(x) std::format("{}:\t{}", #x, ::spaceless::detail::format_arg(x))
#define SHOW_TYPE(x) std::format("type({}):\t{}", #x, ::spaceless::type_name<decltype(x)>())

#define SUS_DETAIL_SHOW_ARG(x) , "\n\t\t" + SHOW(x)
#define SUS_DETAIL_SHOW_ARGS(...) FOR_EACH(SUS_DETAIL_SHOW_ARG, __VA_ARGS__)

#define SUS_DETAIL_ASSERT_IMPL(assertion, expr, ...) \
do { \
	if (auto sus_detail_res_ = ::spaceless::detail::eval_assert(::spaceless::detail::decomposer{} << expr); !sus_detail_res_.ok) [[unlikely]] \
		::spaceless::detail::report_error(assertion \
			, ::spaceless::detail::get_error_reason(sus_detail_res_.expanded \
				__VA_OPT__(, FIRST_ONLY(__VA_ARGS__) SUS_DETAIL_SHOW_ARGS(FIRST_IGNORED(__VA_ARGS__))))); \
} while (false)

#ifdef SUS_DISABLE_DEBUG_MESSAGES
#define ASSERT(expr, ...) SUS_DETAIL_ASSERT_IMPL("ASSERT() failed", expr)
#else
#define ASSERT(expr, ...) SUS_DETAIL_ASSERT_IMPL("ASSERT(" #expr ") failed", expr, __VA_ARGS__)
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
