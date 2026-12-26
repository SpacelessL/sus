#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <format>
#include <meta>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace spaceless {

struct bit_flags_t {};
inline constexpr bit_flags_t bit_flags{};

struct enum_ignore_t {};
inline constexpr enum_ignore_t enum_ignore{};

struct enum_alias {
	const char* name;
	consteval enum_alias(std::string_view s) : name(std::define_static_string(s)) {}
};

struct case_insensitive_t {
	constexpr bool operator () (char a, char b) const noexcept {
		auto lower = [](unsigned char c) constexpr noexcept {
			return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c + ('a' - 'A')) : c;
		};
		return lower(static_cast<unsigned char>(a)) == lower(static_cast<unsigned char>(b));
	}
};
inline constexpr case_insensitive_t case_insensitive{};

template<typename T>
concept Enum = std::is_enum_v<T>;

template<typename>
struct is_bit_flags : std::false_type {};

namespace detail {

template<typename T>
consteval bool has_bit_flags_annotation() {
	using U = std::remove_cv_t<T>;
	if constexpr (std::is_enum_v<U>)
		return !std::meta::annotations_of_with_type(std::meta::dealias(^^U), ^^bit_flags_t).empty();
	else
		return false;
}

template<Enum E>
consteval size_t enum_visible_count() {
	using U = std::remove_cv_t<E>;
	size_t n = 0;
	for (auto e : std::meta::enumerators_of(std::meta::dealias(^^U)))
		if (std::meta::annotations_of_with_type(e, ^^enum_ignore_t).empty())
			++n;
	return n;
}

template<Enum E>
consteval std::string_view enumerator_name(std::meta::info e) {
	if (auto anns = std::meta::annotations_of_with_type(e, ^^enum_alias); !anns.empty())
		return std::meta::extract<enum_alias>(anns[0]).name;
	return std::meta::identifier_of(e);
}

template<Enum E>
struct enum_meta {
	using U = std::remove_cv_t<E>;
	static constexpr auto refl = std::meta::dealias(^^U);
	static constexpr size_t count = enum_visible_count<U>();

	static constexpr std::array<std::pair<U, std::string_view>, count> entries = [] {
		std::array<std::pair<U, std::string_view>, count> arr{};
		size_t i = 0;
		for (auto e : std::meta::enumerators_of(refl)) {
			if (!std::meta::annotations_of_with_type(e, ^^enum_ignore_t).empty())
				continue;
			arr[i++] = { std::meta::extract<U>(e), enumerator_name<U>(e) };
		}
		return arr;
	}();

	static constexpr std::array<U, count> values = [] {
		std::array<U, count> arr{};
		for (size_t i = 0; i < count; ++i)
			arr[i] = entries[i].first;
		return arr;
	}();

	static constexpr std::array<std::string_view, count> names = [] {
		std::array<std::string_view, count> arr{};
		for (size_t i = 0; i < count; ++i)
			arr[i] = entries[i].second;
		return arr;
	}();

	static constexpr std::array<std::pair<U, std::string_view>, count> greedy_flags = [] {
		using Unsigned = std::make_unsigned_t<std::underlying_type_t<U>>;
		auto arr = entries;
		std::stable_sort(arr.begin(), arr.end(), [](const auto& a, const auto& b) {
			return std::popcount(static_cast<Unsigned>(std::to_underlying(a.first)))
				> std::popcount(static_cast<Unsigned>(std::to_underlying(b.first)));
		});
		return arr;
	}();

	static constexpr std::string_view type_name = std::meta::has_identifier(refl)
		? std::meta::identifier_of(refl)
		: std::string_view{};
};

constexpr bool sv_equal(std::string_view a, std::string_view b, auto&& eq) noexcept {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); ++i)
		if (!eq(a[i], b[i])) return false;
	return true;
}

constexpr std::string_view trim_sv(std::string_view sv) noexcept {
	while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) sv.remove_prefix(1);
	while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t')) sv.remove_suffix(1);
	return sv;
}

}

template<typename T>
inline constexpr bool is_bit_flags_v = is_bit_flags<T>::value || detail::has_bit_flags_annotation<T>();

template<typename T>
concept BitFlags = Enum<T> && is_bit_flags_v<T>;

}

template<spaceless::BitFlags T>
constexpr T operator ~ (T lhs) noexcept { return T(~std::to_underlying(lhs)); }

template<spaceless::BitFlags T>
constexpr T operator & (T lhs, T rhs) noexcept { return T(std::to_underlying(lhs) & std::to_underlying(rhs)); }
template<spaceless::BitFlags T>
constexpr T operator | (T lhs, T rhs) noexcept { return T(std::to_underlying(lhs) | std::to_underlying(rhs)); }
template<spaceless::BitFlags T>
constexpr T operator ^ (T lhs, T rhs) noexcept { return T(std::to_underlying(lhs) ^ std::to_underlying(rhs)); }

template<spaceless::BitFlags T>
constexpr T& operator &= (T& lhs, T rhs) noexcept { return lhs = lhs & rhs; }
template<spaceless::BitFlags T>
constexpr T& operator |= (T& lhs, T rhs) noexcept { return lhs = lhs | rhs; }
template<spaceless::BitFlags T>
constexpr T& operator ^= (T& lhs, T rhs) noexcept { return lhs = lhs ^ rhs; }

namespace spaceless {

template<BitFlags T>
constexpr bool contains_all(T t, T option) noexcept { return (t & option) == option; }
template<BitFlags T>
constexpr bool contains_any(T t, T options) noexcept { return (t & options) != T(0); }
template<BitFlags T>
constexpr bool contains_none(T t, T options) noexcept { return !contains_any(t, options); }

template<BitFlags auto Option>
constexpr bool contains_all(decltype(Option) t) noexcept { return (t & Option) == Option; }
template<BitFlags auto Option>
constexpr bool contains_any(decltype(Option) t) noexcept { return (t & Option) != decltype(Option)(0); }
template<BitFlags auto Option>
constexpr bool contains_none(decltype(Option) t) noexcept { return !contains_any<Option>(t); }

template<Enum E>
[[nodiscard]] consteval size_t enum_count() noexcept {
	return detail::enum_meta<E>::count;
}

template<Enum E>
[[nodiscard]] consteval std::string_view enum_type_name() noexcept {
	return detail::enum_meta<E>::type_name;
}

template<Enum E>
[[nodiscard]] constexpr const auto& enum_values() noexcept {
	return detail::enum_meta<E>::values;
}

template<Enum E>
[[nodiscard]] constexpr const auto& enum_names() noexcept {
	return detail::enum_meta<E>::names;
}

template<Enum E>
[[nodiscard]] constexpr const auto& enum_entries() noexcept {
	return detail::enum_meta<E>::entries;
}

template<Enum E>
[[nodiscard]] constexpr std::string_view enum_name(E value) noexcept {
	for (const auto& [v, name] : detail::enum_meta<E>::entries)
		if (v == value) return name;
	return {};
}

template<Enum auto V>
[[nodiscard]] consteval std::string_view enum_name() noexcept {
	return enum_name(V);
}

template<Enum E>
[[nodiscard]] constexpr std::optional<size_t> enum_index(E value) noexcept {
	const auto& vals = detail::enum_meta<E>::values;
	for (size_t i = 0; i < vals.size(); ++i)
		if (vals[i] == value) return i;
	return std::nullopt;
}

template<Enum E>
[[nodiscard]] constexpr E enum_value(size_t index) noexcept {
	return detail::enum_meta<E>::values[index];
}

template<Enum E>
[[nodiscard]] constexpr std::optional<E> enum_cast(std::underlying_type_t<E> value) noexcept {
	for (E v : detail::enum_meta<E>::values)
		if (std::to_underlying(v) == value) return v;
	return std::nullopt;
}

template<Enum E>
[[nodiscard]] constexpr std::optional<E> enum_cast(std::string_view name) noexcept {
	for (const auto& [v, n] : detail::enum_meta<E>::entries)
		if (n == name) return v;
	return std::nullopt;
}

template<Enum E, typename Pred>
requires std::predicate<Pred, char, char>
[[nodiscard]] constexpr std::optional<E> enum_cast(std::string_view name, Pred&& eq) noexcept {
	for (const auto& [v, n] : detail::enum_meta<E>::entries)
		if (detail::sv_equal(n, name, eq)) return v;
	return std::nullopt;
}

template<Enum E>
[[nodiscard]] constexpr bool enum_contains(E value) noexcept {
	return enum_index(value).has_value();
}

template<Enum E>
[[nodiscard]] constexpr bool enum_contains(std::underlying_type_t<E> value) noexcept {
	return enum_cast<E>(value).has_value();
}

template<Enum E>
[[nodiscard]] constexpr bool enum_contains(std::string_view name) noexcept {
	return enum_cast<E>(name).has_value();
}

template<Enum E, typename Pred>
requires std::predicate<Pred, char, char>
[[nodiscard]] constexpr bool enum_contains(std::string_view name, Pred&& eq) noexcept {
	return enum_cast<E>(name, std::forward<Pred>(eq)).has_value();
}

template<Enum E, typename Fn>
constexpr void enum_for_each(Fn&& fn) {
	constexpr auto vals = detail::enum_meta<E>::values;
	[&]<size_t... Is>(std::index_sequence<Is...>) {
		(fn(std::integral_constant<E, vals[Is]>{}), ...);
	}(std::make_index_sequence<vals.size()>{});
}

template<Enum E, typename Fn>
constexpr decltype(auto) enum_switch(Fn&& fn, E value) {
	constexpr auto vals = detail::enum_meta<E>::values;
	if constexpr (vals.size() == 0)
		return;
	else {
		using R = decltype(fn(std::integral_constant<E, vals[0]>{}));
		if constexpr (std::is_void_v<R>) {
			[&]<size_t... Is>(std::index_sequence<Is...>) {
				((vals[Is] == value ? (fn(std::integral_constant<E, vals[Is]>{}), true) : false) || ...);
			}(std::make_index_sequence<vals.size()>{});
		}
		else {
			std::optional<R> res;
			[&]<size_t... Is>(std::index_sequence<Is...>) {
				((vals[Is] == value ? (res.emplace(fn(std::integral_constant<E, vals[Is]>{})), true) : false) || ...);
			}(std::make_index_sequence<vals.size()>{});
			return res;
		}
	}
}

template<BitFlags E>
[[nodiscard]] constexpr std::string enum_flags_name(E value, std::string_view sep = " | ") {
	using U = std::make_unsigned_t<std::underlying_type_t<E>>;
	U orig = static_cast<U>(std::to_underlying(value));
	U remaining = orig;
	if (orig == 0) {
		if (auto name = enum_name(E(0)); !name.empty())
			return std::string(name);
		return "0";
	}
	std::string out;
	for (const auto& [v, name] : detail::enum_meta<E>::greedy_flags) {
		U bits = static_cast<U>(std::to_underlying(v));
		if (bits == 0) continue;
		if ((orig & bits) == bits && (remaining & bits) != 0) {
			if (!out.empty()) out += sep;
			out += name;
			remaining &= ~bits;
			if (remaining == 0) break;
		}
	}
	if (remaining != 0) return {};
	return out;
}

template<BitFlags E, typename Pred = std::equal_to<char>>
requires std::predicate<Pred, char, char>
[[nodiscard]] constexpr std::optional<E> enum_flags_cast(std::string_view str, Pred&& eq = {}) noexcept {
	using U = std::make_unsigned_t<std::underlying_type_t<E>>;
	str = detail::trim_sv(str);
	if (str.empty()) return std::nullopt;
	if (str == "0") return static_cast<E>(0);
	U acc = 0;
	while (true) {
		size_t bar = str.find('|');
		std::string_view token = detail::trim_sv(bar == std::string_view::npos ? str : str.substr(0, bar));
		if (token.empty()) return std::nullopt;
		auto v = enum_cast<E>(token, eq);
		if (!v) return std::nullopt;
		acc |= static_cast<U>(std::to_underlying(*v));
		if (bar == std::string_view::npos) break;
		str.remove_prefix(bar + 1);
	}
	return static_cast<E>(acc);
}

template<BitFlags E>
[[nodiscard]] constexpr bool enum_flags_contains(E value) noexcept {
	using U = std::make_unsigned_t<std::underlying_type_t<E>>;
	U orig = static_cast<U>(std::to_underlying(value));
	U remaining = orig;
	if (orig == 0) return true;
	for (const auto& [v, name] : detail::enum_meta<E>::greedy_flags) {
		U bits = static_cast<U>(std::to_underlying(v));
		if (bits != 0 && (orig & bits) == bits && (remaining & bits) != 0) {
			remaining &= ~bits;
			if (remaining == 0) return true;
		}
	}
	return remaining == 0;
}

template<Enum E, typename V>
class enum_array {
public:
	using value_type = V;
	static constexpr size_t count = enum_count<E>();

	constexpr V& operator [] (E e) noexcept { return data_[*enum_index(e)]; }
	constexpr const V& operator [] (E e) const noexcept { return data_[*enum_index(e)]; }

	constexpr V* try_get(E e) noexcept {
		auto idx = enum_index(e);
		return idx ? &data_[*idx] : nullptr;
	}
	constexpr const V* try_get(E e) const noexcept {
		auto idx = enum_index(e);
		return idx ? &data_[*idx] : nullptr;
	}

	constexpr auto begin() noexcept { return data_.begin(); }
	constexpr auto end() noexcept { return data_.end(); }
	constexpr auto begin() const noexcept { return data_.begin(); }
	constexpr auto end() const noexcept { return data_.end(); }
	[[nodiscard]] static constexpr size_t size() noexcept { return count; }
	constexpr void fill(const V& v) { data_.fill(v); }

	std::array<V, count> data_{};
};

}

template<spaceless::Enum E, typename CharT>
requires std::same_as<CharT, char>
struct std::formatter<E, CharT> {
	enum class mode : uint8_t { name, qualified, decimal };
	mode m = mode::name;

	template<class ParseContext>
	[[nodiscard]] constexpr auto parse(ParseContext& ctx) {
		auto it = ctx.begin();
		if (it != ctx.end() && *it != '}') {
			switch (*it) {
			case 'q': m = mode::qualified; ++it; break;
			case 'd': m = mode::decimal; ++it; break;
			default: throw std::format_error("Invalid format specifier for enum");
			}
		}
		if (it != ctx.end() && *it != '}')
			throw std::format_error("Invalid format specifier for enum");
		return it;
	}

	template<class FmtContext>
	auto format(E value, FmtContext& ctx) const {
		if (m == mode::decimal)
			return std::format_to(ctx.out(), "{}", std::to_underlying(value));

		auto type_name = spaceless::enum_type_name<E>();
		if constexpr (spaceless::BitFlags<E>) {
			auto s = spaceless::enum_flags_name(value);
			if (!s.empty()) {
				if (m == mode::qualified && !type_name.empty()) {
					auto out = ctx.out();
					std::string_view sv = s;
					bool first = true;
					while (!sv.empty()) {
						if (!first) out = std::format_to(out, " | ");
						first = false;
						size_t pos = sv.find(" | ");
						auto part = pos == std::string_view::npos ? sv : sv.substr(0, pos);
						out = std::format_to(out, "{}::{}", type_name, part);
						if (pos == std::string_view::npos) break;
						sv.remove_prefix(pos + 3);
					}
					return out;
				}
				return std::format_to(ctx.out(), "{}", s);
			}
		}
		else {
			if (auto name = spaceless::enum_name(value); !name.empty()) {
				if (m == mode::qualified && !type_name.empty())
					return std::format_to(ctx.out(), "{}::{}", type_name, name);
				return std::format_to(ctx.out(), "{}", name);
			}
		}
		if (!type_name.empty())
			return std::format_to(ctx.out(), "{}({})", type_name, std::to_underlying(value));
		return std::format_to(ctx.out(), "{}", std::to_underlying(value));
	}
};
