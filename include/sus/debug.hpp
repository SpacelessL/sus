#pragma once

#include <concepts>
#include <cstddef>
#include <format>
#include <meta>
#include <optional>
#include <ranges>
#include <source_location>
#include <stacktrace>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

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
decltype(auto) format_arg(const T& x);

template<typename T>
std::string debug_format_nested(const T& x);

inline std::string debug_quote_string(std::string_view sv) {
	std::string out;
	out.reserve(sv.size() + 2);
	out.push_back('"');
	for (char ch : sv) {
		switch (ch) {
		case '"':  out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:   out.push_back(ch); break;
		}
	}
	out.push_back('"');
	return out;
}

template<typename T>
void debug_format_struct_members(const T& x, std::string& out, bool& first) {
	using U = std::remove_cvref_t<T>;
	constexpr auto r = std::meta::dealias(^^U);
	constexpr auto ctx = std::meta::access_context::unchecked();
	template for (constexpr auto b : std::define_static_array(std::meta::bases_of(r, ctx))) {
		using BaseT = typename [:std::meta::type_of(b):];
		debug_format_struct_members(static_cast<const BaseT&>(x), out, first);
	}
	template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(r, ctx))) {
		if (!first) out += ", ";
		first = false;
		out += std::meta::identifier_of(m);
		out += ": ";
		out += debug_format_nested(x.[:m:]);
	}
}

template<typename T>
consteval bool debug_has_members() {
	using U = std::remove_cvref_t<T>;
	if constexpr (!std::is_class_v<U>) return false;
	else {
		constexpr auto r = std::meta::dealias(^^U);
		constexpr auto ctx = std::meta::access_context::unchecked();
		if constexpr (!std::meta::nonstatic_data_members_of(r, ctx).empty())
			return true;
		bool any = false;
		template for (constexpr auto b : std::define_static_array(std::meta::bases_of(r, ctx))) {
			using BaseT = typename [:std::meta::type_of(b):];
			if constexpr (debug_has_members<BaseT>())
				any = true;
		}
		return any;
	}
}

template<typename T>
struct is_debug_optional : std::false_type {};
template<typename T>
struct is_debug_optional<std::optional<T>> : std::true_type {};

template<typename T>
struct is_debug_variant : std::false_type {};
template<typename... Ts>
struct is_debug_variant<std::variant<Ts...>> : std::true_type {};

template<typename T>
struct is_debug_tuple : std::false_type {};
template<typename A, typename B>
struct is_debug_tuple<std::pair<A, B>> : std::true_type {};
template<typename... Ts>
struct is_debug_tuple<std::tuple<Ts...>> : std::true_type {};

template<typename T>
std::string debug_format_fallback(const T& x) {
	using U = std::remove_cvref_t<T>;
	if constexpr (std::is_same_v<U, std::byte>)
		return std::format("{:#04x}", static_cast<unsigned>(std::to_integer<unsigned char>(x)));
	else if constexpr (std::is_pointer_v<U>) {
		if constexpr (std::is_function_v<std::remove_pointer_t<U>>)
			return x ? std::format("<{} @ fn>", type_name<U>()) : std::string("nullptr");
		else
			return x ? std::format("{}", static_cast<const void*>(x)) : std::string("nullptr");
	}
	else if constexpr (is_debug_optional<U>::value)
		return x ? debug_format_nested(*x) : std::string("nullopt");
	else if constexpr (is_debug_variant<U>::value) {
		if (x.valueless_by_exception()) return "<valueless>";
		return std::visit([](const auto& alt) { return debug_format_nested(alt); }, x);
	}
	else if constexpr (is_debug_tuple<U>::value) {
		std::string out = "(";
		bool first = true;
		std::apply([&](const auto&... elems) {
			(([&] {
				if (!first) out += ", ";
				first = false;
				out += debug_format_nested(elems);
			}()), ...);
		}, x);
		out += ')';
		return out;
	}
	else if constexpr (std::ranges::range<U> && requires { typename U::key_type; typename U::mapped_type; }) {
		std::string out = "{";
		bool first = true;
		for (const auto& [k, v] : x) {
			if (!first) out += ", ";
			first = false;
			out += debug_format_nested(k);
			out += ": ";
			out += debug_format_nested(v);
		}
		out += '}';
		return out;
	}
	else if constexpr (std::ranges::range<U>) {
		std::string out = "[";
		bool first = true;
		for (const auto& elem : x) {
			if (!first) out += ", ";
			first = false;
			out += debug_format_nested(elem);
		}
		out += ']';
		return out;
	}
	else if constexpr (std::is_class_v<U> && std::is_aggregate_v<U> && debug_has_members<U>()) {
		constexpr auto r = std::meta::dealias(^^U);
		std::string out;
		if constexpr (std::meta::has_identifier(r))
			out += std::meta::identifier_of(r);
		out += "{ ";
		bool first = true;
		debug_format_struct_members(x, out, first);
		out += " }";
		return out;
	}
	else
		return std::format("<{} @ {}>", type_name<U>(), static_cast<const void*>(&x));
}

template<typename T>
std::string debug_format_nested(const T& x) {
	using U = std::remove_cvref_t<T>;
	if constexpr (std::is_same_v<U, std::string> || std::is_same_v<U, std::string_view>)
		return debug_quote_string(x);
	else if constexpr (std::formattable<U, char>)
		return std::format("{}", x);
	else
		return debug_format_fallback(x);
}

template<typename T>
decltype(auto) format_arg(const T& x) {
	using U = std::remove_cvref_t<T>;
	if constexpr (std::formattable<U, char>)
		return (x);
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

	explicit operator bool () const noexcept(noexcept(static_cast<bool>(lhs))) { return static_cast<bool>(lhs); }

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
inline assert_expr_result eval_assert(const expr_lhs<L>& e) noexcept(noexcept(static_cast<bool>(e))) { return { static_cast<bool>(e), {} }; }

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

[[noreturn]] void report_error(std::string_view assertion, std::string_view reason = "", std::stacktrace trace = std::stacktrace::current(), std::source_location loc = std::source_location::current());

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
