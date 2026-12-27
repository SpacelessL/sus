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
#include <vector>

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
inline constexpr bool is_debug_string_v = std::is_same_v<std::remove_cvref_t<T>, std::string>
	|| std::is_same_v<std::remove_cvref_t<T>, std::string_view>;

template<typename T>
consteval bool is_debug_diffable() {
	using U = std::remove_cvref_t<T>;
	if constexpr (is_debug_string_v<U>) return false;
	else if constexpr (is_debug_optional<U>::value || is_debug_variant<U>::value || is_debug_tuple<U>::value) return true;
	else if constexpr (std::ranges::range<U>) return true;
	else if constexpr (std::is_class_v<U> && std::is_aggregate_v<U> && debug_has_members<U>()) return true;
	else return false;
}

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
	if constexpr (is_debug_string_v<U>)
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

template<typename T>
void debug_diff_collect(const T& a, const T& b, std::string_view path, std::vector<std::string>& diffs, size_t max_diffs, size_t depth);

template<typename T>
void debug_diff_struct_members(const T& a, const T& b, std::string_view path, std::vector<std::string>& diffs, size_t max_diffs, size_t depth) {
	using U = std::remove_cvref_t<T>;
	constexpr auto r = std::meta::dealias(^^U);
	constexpr auto ctx = std::meta::access_context::unchecked();
	template for (constexpr auto base : std::define_static_array(std::meta::bases_of(r, ctx))) {
		if (diffs.size() >= max_diffs) return;
		using BaseT = typename [:std::meta::type_of(base):];
		debug_diff_struct_members(static_cast<const BaseT&>(a), static_cast<const BaseT&>(b), path, diffs, max_diffs, depth);
	}
	template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(r, ctx))) {
		if (diffs.size() >= max_diffs) return;
		std::string sub(path);
		sub.push_back('.');
		sub += std::meta::identifier_of(m);
		debug_diff_collect(a.[:m:], b.[:m:], sub, diffs, max_diffs, depth + 1);
	}
}

template<typename T>
void debug_diff_collect(const T& a, const T& b, std::string_view path, std::vector<std::string>& diffs, size_t max_diffs, size_t depth) {
	if (diffs.size() >= max_diffs) return;
	using U = std::remove_cvref_t<T>;
	auto emit_leaf = [&] {
		std::string_view label = path.empty() ? std::string_view("<root>") : path;
		diffs.push_back(std::format("{}: {} != {}", label, debug_format_nested(a), debug_format_nested(b)));
	};

	if constexpr (requires { { a == b } -> std::convertible_to<bool>; }) {
		if (static_cast<bool>(a == b)) return;
	}
	if (depth >= 16) {
		emit_leaf();
		return;
	}

	if constexpr (is_debug_string_v<U>)
		emit_leaf();
	else if constexpr (is_debug_optional<U>::value) {
		if (a.has_value() != b.has_value())
			emit_leaf();
		else if (a.has_value())
			debug_diff_collect(*a, *b, std::string(path) + ".*", diffs, max_diffs, depth + 1);
	}
	else if constexpr (is_debug_variant<U>::value) {
		if (a.index() != b.index())
			diffs.push_back(std::format("{}.index(): {} ({}) != {} ({})", path, a.index(), debug_format_nested(a), b.index(), debug_format_nested(b)));
		else if (!a.valueless_by_exception()) {
			[&]<size_t... Is>(std::index_sequence<Is...>) {
				(([&] {
					if (a.index() == Is)
						debug_diff_collect(std::get<Is>(a), std::get<Is>(b), path, diffs, max_diffs, depth + 1);
				}()), ...);
			}(std::make_index_sequence<std::variant_size_v<U>>{});
		}
	}
	else if constexpr (is_debug_tuple<U>::value) {
		[&]<size_t... Is>(std::index_sequence<Is...>) {
			(([&] {
				if (diffs.size() < max_diffs)
					debug_diff_collect(std::get<Is>(a), std::get<Is>(b), std::format("{}[{}]", path, Is), diffs, max_diffs, depth + 1);
			}()), ...);
		}(std::make_index_sequence<std::tuple_size_v<U>>{});
	}
	else if constexpr (std::ranges::range<U> && requires { typename U::key_type; typename U::mapped_type; a.find(std::declval<const typename U::key_type&>()); }) {
		for (const auto& [k, v] : a) {
			if (diffs.size() >= max_diffs) return;
			auto it = b.find(k);
			if (it == b.end())
				diffs.push_back(std::format("{}[{}]: {} != <missing>", path, debug_format_nested(k), debug_format_nested(v)));
			else
				debug_diff_collect(v, it->second, std::format("{}[{}]", path, debug_format_nested(k)), diffs, max_diffs, depth + 1);
		}
		for (const auto& [k, v] : b) {
			if (diffs.size() >= max_diffs) return;
			if (a.find(k) == a.end())
				diffs.push_back(std::format("{}[{}]: <missing> != {}", path, debug_format_nested(k), debug_format_nested(v)));
		}
	}
	else if constexpr (std::ranges::range<U>) {
		auto ia = std::ranges::begin(a);
		auto ea = std::ranges::end(a);
		auto ib = std::ranges::begin(b);
		auto eb = std::ranges::end(b);
		size_t idx = 0;
		for (; ia != ea && ib != eb && diffs.size() < max_diffs; ++ia, ++ib, ++idx)
			debug_diff_collect(*ia, *ib, std::format("{}[{}]", path, idx), diffs, max_diffs, depth + 1);
		if (diffs.size() < max_diffs && (ia != ea || ib != eb)) {
			size_t na = idx, nb = idx;
			for (; ia != ea; ++ia) ++na;
			for (; ib != eb; ++ib) ++nb;
			diffs.push_back(std::format("{}.size(): {} != {}", path, na, nb));
		}
	}
	else if constexpr (std::is_class_v<U> && std::is_aggregate_v<U> && debug_has_members<U>())
		debug_diff_struct_members(a, b, path, diffs, max_diffs, depth);
	else
		emit_leaf();
}

template<typename L, typename R>
std::string debug_format_eq_failure(const L& lhs, const R& rhs) {
	using UL = std::remove_cvref_t<L>;
	using UR = std::remove_cvref_t<R>;
	if constexpr (std::is_same_v<UL, UR> && is_debug_diffable<UL>()) {
		std::vector<std::string> diffs;
		constexpr size_t kMaxDiffs = 16;
		debug_diff_collect(lhs, rhs, "", diffs, kMaxDiffs, 0);
		if (!diffs.empty()) {
			std::string out = "diff:";
			for (const auto& d : diffs) {
				out += "\n\t\t";
				out += d;
			}
			if (diffs.size() >= kMaxDiffs)
				out += "\n\t\t...";
			return out;
		}
	}
	return std::format("{} == {}", format_arg(lhs), format_arg(rhs));
}

struct assert_expr_result {
	bool ok;
	std::string expanded;
	explicit operator bool () const noexcept { return ok; }
};

template<typename T>
inline constexpr bool is_safe_int_cmp_v = std::is_integral_v<std::remove_cvref_t<T>>
	&& !std::is_same_v<std::remove_cvref_t<T>, bool>
	&& !std::is_same_v<std::remove_cvref_t<T>, char>
	&& !std::is_same_v<std::remove_cvref_t<T>, signed char>
	&& !std::is_same_v<std::remove_cvref_t<T>, unsigned char>
	&& !std::is_same_v<std::remove_cvref_t<T>, wchar_t>
	&& !std::is_same_v<std::remove_cvref_t<T>, char8_t>
	&& !std::is_same_v<std::remove_cvref_t<T>, char16_t>
	&& !std::is_same_v<std::remove_cvref_t<T>, char32_t>;

template<typename L>
struct expr_lhs {
	L lhs;

	explicit operator bool () const noexcept(noexcept(static_cast<bool>(lhs))) { return static_cast<bool>(lhs); }

	template<typename R>
	assert_expr_result operator == (const R& rhs) const {
		bool ok = [&] {
			if constexpr (is_safe_int_cmp_v<L> && is_safe_int_cmp_v<R>)
				return std::cmp_equal(lhs, rhs);
			else
				return static_cast<bool>(lhs == rhs);
		}();
		if (ok) [[likely]] return { true, {} };
		return { false, debug_format_eq_failure(lhs, rhs) };
	}
	template<typename R>
	assert_expr_result operator != (const R& rhs) const {
		bool ok = [&] {
			if constexpr (is_safe_int_cmp_v<L> && is_safe_int_cmp_v<R>)
				return std::cmp_not_equal(lhs, rhs);
			else
				return static_cast<bool>(lhs != rhs);
		}();
		if (ok) [[likely]] return { true, {} };
		return { false, std::format("{} != {}", format_arg(lhs), format_arg(rhs)) };
	}
	template<typename R>
	assert_expr_result operator < (const R& rhs) const {
		bool ok = [&] {
			if constexpr (is_safe_int_cmp_v<L> && is_safe_int_cmp_v<R>)
				return std::cmp_less(lhs, rhs);
			else
				return static_cast<bool>(lhs < rhs);
		}();
		if (ok) [[likely]] return { true, {} };
		return { false, std::format("{} < {}", format_arg(lhs), format_arg(rhs)) };
	}
	template<typename R>
	assert_expr_result operator <= (const R& rhs) const {
		bool ok = [&] {
			if constexpr (is_safe_int_cmp_v<L> && is_safe_int_cmp_v<R>)
				return std::cmp_less_equal(lhs, rhs);
			else
				return static_cast<bool>(lhs <= rhs);
		}();
		if (ok) [[likely]] return { true, {} };
		return { false, std::format("{} <= {}", format_arg(lhs), format_arg(rhs)) };
	}
	template<typename R>
	assert_expr_result operator > (const R& rhs) const {
		bool ok = [&] {
			if constexpr (is_safe_int_cmp_v<L> && is_safe_int_cmp_v<R>)
				return std::cmp_greater(lhs, rhs);
			else
				return static_cast<bool>(lhs > rhs);
		}();
		if (ok) [[likely]] return { true, {} };
		return { false, std::format("{} > {}", format_arg(lhs), format_arg(rhs)) };
	}
	template<typename R>
	assert_expr_result operator >= (const R& rhs) const {
		bool ok = [&] {
			if constexpr (is_safe_int_cmp_v<L> && is_safe_int_cmp_v<R>)
				return std::cmp_greater_equal(lhs, rhs);
			else
				return static_cast<bool>(lhs >= rhs);
		}();
		if (ok) [[likely]] return { true, {} };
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

struct assert_hook {
	void(*on_pass)(void* ctx) noexcept = nullptr;
	bool(*on_failure)(void* ctx, bool fatal, std::string_view assertion, std::string_view reason, const std::stacktrace& trace, const std::source_location& loc) = nullptr;
	void* ctx = nullptr;
};

struct scoped_assert_hook {
	assert_hook prev;
	explicit scoped_assert_hook(assert_hook hook) noexcept;
	~scoped_assert_hook();
	scoped_assert_hook(const scoped_assert_hook&) = delete;
	scoped_assert_hook& operator = (const scoped_assert_hook&) = delete;
};

struct scoped_expect_throw {
	int prev_depth = 0;
	scoped_expect_throw() noexcept;
	~scoped_expect_throw();
	scoped_expect_throw(const scoped_expect_throw&) = delete;
	scoped_expect_throw& operator = (const scoped_expect_throw&) = delete;
};

void record_assert_pass() noexcept;
[[noreturn]] void report_error(std::string_view assertion, std::string_view reason = "", std::stacktrace trace = std::stacktrace::current(), std::source_location loc = std::source_location::current());
void report_check(std::string_view assertion, std::string_view reason = "", std::stacktrace trace = std::stacktrace::current(), std::source_location loc = std::source_location::current());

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
	else \
		::spaceless::detail::record_assert_pass(); \
} while (false)

#define SUS_DETAIL_CHECK_IMPL(assertion, expr, ...) \
do { \
	if (auto sus_detail_res_ = ::spaceless::detail::eval_assert(::spaceless::detail::decomposer{} << expr); !sus_detail_res_.ok) [[unlikely]] \
		::spaceless::detail::report_check(assertion \
			, ::spaceless::detail::get_error_reason(sus_detail_res_.expanded \
				__VA_OPT__(, FIRST_ONLY(__VA_ARGS__) SUS_DETAIL_SHOW_ARGS(FIRST_IGNORED(__VA_ARGS__))))); \
	else \
		::spaceless::detail::record_assert_pass(); \
} while (false)

#ifdef SUS_DISABLE_DEBUG_MESSAGES
#define ASSERT(expr, ...) SUS_DETAIL_ASSERT_IMPL("ASSERT() failed", expr)
#define CHECK(expr, ...) SUS_DETAIL_CHECK_IMPL("CHECK() failed", expr)
#else
#define ASSERT(expr, ...) SUS_DETAIL_ASSERT_IMPL("ASSERT(" #expr ") failed", expr, __VA_ARGS__)
#define CHECK(expr, ...) SUS_DETAIL_CHECK_IMPL("CHECK(" #expr ") failed", expr, __VA_ARGS__)
#endif

#define REQUIRE(expr, ...) ASSERT(expr __VA_OPT__(, __VA_ARGS__))

#define SUS_DETAIL_THROWS_IMPL(report_fn, macro_name, expr) \
do { \
	bool sus_detail_threw_ = false; \
	try { \
		::spaceless::detail::scoped_expect_throw sus_detail_et_; \
		(void)(expr); \
	} \
	catch (...) { sus_detail_threw_ = true; } \
	if (!sus_detail_threw_) [[unlikely]] \
		report_fn(macro_name "(" #expr ") failed", "expected an exception, but none was thrown"); \
	else \
		::spaceless::detail::record_assert_pass(); \
} while (false)

#define SUS_DETAIL_THROWS_AS_IMPL(report_fn, macro_name, expr, ExType) \
do { \
	int sus_detail_state_ = 0; \
	std::string sus_detail_other_; \
	try { \
		::spaceless::detail::scoped_expect_throw sus_detail_et_; \
		(void)(expr); \
	} \
	catch (const ExType&) { sus_detail_state_ = 1; } \
	catch (const std::exception& e) { sus_detail_state_ = 2; sus_detail_other_ = e.what(); } \
	catch (...) { sus_detail_state_ = 3; } \
	if (sus_detail_state_ == 0) [[unlikely]] \
		report_fn(macro_name "(" #expr ", " #ExType ") failed", "expected exception of type " #ExType ", but none was thrown"); \
	else if (sus_detail_state_ == 2) [[unlikely]] \
		report_fn(macro_name "(" #expr ", " #ExType ") failed", std::format("expected exception of type " #ExType ", got std::exception: {}", sus_detail_other_)); \
	else if (sus_detail_state_ == 3) [[unlikely]] \
		report_fn(macro_name "(" #expr ", " #ExType ") failed", "expected exception of type " #ExType ", got unknown exception"); \
	else \
		::spaceless::detail::record_assert_pass(); \
} while (false)

#define SUS_DETAIL_NOTHROW_IMPL(report_fn, macro_name, expr) \
do { \
	int sus_detail_state_ = 0; \
	std::string sus_detail_other_; \
	try { (void)(expr); } \
	catch (const std::exception& e) { sus_detail_state_ = 1; sus_detail_other_ = e.what(); } \
	catch (...) { sus_detail_state_ = 2; } \
	if (sus_detail_state_ == 1) [[unlikely]] \
		report_fn(macro_name "(" #expr ") failed", std::format("unexpected exception: {}", sus_detail_other_)); \
	else if (sus_detail_state_ == 2) [[unlikely]] \
		report_fn(macro_name "(" #expr ") failed", "unexpected unknown exception"); \
	else \
		::spaceless::detail::record_assert_pass(); \
} while (false)

#define CHECK_THROWS(expr) SUS_DETAIL_THROWS_IMPL(::spaceless::detail::report_check, "CHECK_THROWS", expr)
#define ASSERT_THROWS(expr) SUS_DETAIL_THROWS_IMPL(::spaceless::detail::report_error, "ASSERT_THROWS", expr)
#define REQUIRE_THROWS(expr) ASSERT_THROWS(expr)

#define CHECK_THROWS_AS(expr, ExType) SUS_DETAIL_THROWS_AS_IMPL(::spaceless::detail::report_check, "CHECK_THROWS_AS", expr, ExType)
#define ASSERT_THROWS_AS(expr, ExType) SUS_DETAIL_THROWS_AS_IMPL(::spaceless::detail::report_error, "ASSERT_THROWS_AS", expr, ExType)
#define REQUIRE_THROWS_AS(expr, ExType) ASSERT_THROWS_AS(expr, ExType)

#define CHECK_NOTHROW(expr) SUS_DETAIL_NOTHROW_IMPL(::spaceless::detail::report_check, "CHECK_NOTHROW", expr)
#define ASSERT_NOTHROW(expr) SUS_DETAIL_NOTHROW_IMPL(::spaceless::detail::report_error, "ASSERT_NOTHROW", expr)
#define REQUIRE_NOTHROW(expr) ASSERT_NOTHROW(expr)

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
