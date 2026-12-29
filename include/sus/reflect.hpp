#pragma once

#include <cstddef>
#include <meta>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace spaceless::reflect {

template<std::meta::info M>
struct info_c {
	static constexpr std::meta::info value = M;
	constexpr operator std::meta::info () const noexcept { return M; }
};

template<std::meta::info M>
using member_type_t = typename [:std::meta::type_of(M):];

template<std::meta::info M>
using field_value_t = std::remove_cvref_t<typename [:std::meta::type_of(M):]>;

template<typename T>
[[nodiscard]] consteval std::meta::info type_of() noexcept {
	return std::meta::dealias(^^std::remove_cvref_t<T>);
}

[[nodiscard]] consteval std::string_view identifier_or_empty(std::meta::info r) {
	if (std::meta::has_identifier(r))
		return std::meta::identifier_of(r);
	return {};
}

template<typename T>
[[nodiscard]] consteval std::string_view identifier_or_empty() {
	return identifier_or_empty(type_of<T>());
}

[[nodiscard]] consteval std::string_view name_of(std::meta::info r) {
	if (std::meta::has_identifier(r))
		return std::meta::identifier_of(r);
	return std::meta::display_string_of(r);
}

template<typename T>
[[nodiscard]] consteval std::string_view name_of() {
	return name_of(type_of<T>());
}

[[nodiscard]] consteval std::string_view display_name_of(std::meta::info r) {
	return std::meta::display_string_of(r);
}

template<typename T>
[[nodiscard]] consteval std::string_view display_name_of() {
	return std::meta::display_string_of(^^T);
}

[[nodiscard]] consteval std::string_view qualified_name_of(std::meta::info r) {
	if (std::meta::has_identifier(r)) {
		std::vector<std::string_view> parts;
		parts.push_back(std::meta::identifier_of(r));
		auto cur = r;
		while (std::meta::has_parent(cur)) {
			cur = std::meta::parent_of(cur);
			if (cur == ^^::) break;
			if (std::meta::has_identifier(cur))
				parts.push_back(std::meta::identifier_of(cur));
		}
		std::string full;
		for (size_t i = parts.size(); i > 0; --i) {
			if (!full.empty()) full += "::";
			full += parts[i - 1];
		}
		return std::define_static_string(full);
	}
	return std::meta::display_string_of(r);
}

template<typename T>
[[nodiscard]] consteval std::string_view qualified_name_of() {
	return qualified_name_of(type_of<T>());
}

template<typename T, std::meta::info Tmpl>
[[nodiscard]] consteval bool is_specialization_of() noexcept {
	constexpr auto r = type_of<T>();
	if constexpr (std::meta::has_template_arguments(r))
		return std::meta::template_of(r) == Tmpl;
	return false;
}

template<typename T>
[[nodiscard]] consteval bool is_in_namespace(std::meta::info ns) noexcept {
	constexpr auto r = type_of<T>();
	if constexpr (std::meta::has_parent(r)) {
		auto p = std::meta::parent_of(r);
		while (p != ^^::) {
			if (p == ns) return true;
			if (!std::meta::has_parent(p)) break;
			p = std::meta::parent_of(p);
		}
	}
	return false;
}

template<typename T>
[[nodiscard]] consteval bool is_std_type() noexcept {
	return is_in_namespace<T>(^^std);
}

template<typename Ann>
[[nodiscard]] consteval bool has_annotation(std::meta::info r) {
	return !std::meta::annotations_of_with_type(r, ^^Ann).empty();
}

template<typename T, typename Ann>
[[nodiscard]] consteval bool has_annotation() {
	using U = std::remove_cvref_t<T>;
	if constexpr (std::is_class_v<U> || std::is_enum_v<U>)
		return has_annotation<Ann>(type_of<U>());
	return false;
}

template<typename Ann>
[[nodiscard]] consteval std::optional<Ann> annotation(std::meta::info r) {
	if (auto a = std::meta::annotations_of_with_type(r, ^^Ann); !a.empty())
		return std::meta::extract<Ann>(a[0]);
	return std::nullopt;
}

template<typename T, typename Ann>
[[nodiscard]] consteval std::optional<Ann> annotation() {
	using U = std::remove_cvref_t<T>;
	if constexpr (std::is_class_v<U> || std::is_enum_v<U>)
		return annotation<Ann>(type_of<U>());
	return std::nullopt;
}

template<typename Ann>
[[nodiscard]] consteval Ann annotation_or(std::meta::info r, Ann fallback) {
	if (auto a = annotation<Ann>(r); a) return *a;
	return fallback;
}

template<typename T, typename Ann>
[[nodiscard]] consteval Ann annotation_or(Ann fallback) {
	if (auto a = annotation<T, Ann>(); a) return *a;
	return fallback;
}

template<typename Ann>
[[nodiscard]] consteval std::vector<Ann> annotations_of(std::meta::info r) {
	std::vector<Ann> out;
	for (auto a : std::meta::annotations_of_with_type(r, ^^Ann))
		out.push_back(std::meta::extract<Ann>(a));
	return out;
}

template<typename T, typename Ann>
[[nodiscard]] consteval std::vector<Ann> annotations_of() {
	using U = std::remove_cvref_t<T>;
	if constexpr (std::is_class_v<U> || std::is_enum_v<U>)
		return annotations_of<Ann>(type_of<U>());
	return {};
}

template<std::meta::info R, typename Ann, typename Fn>
constexpr void for_each_annotation(Fn&& fn) {
	template for (constexpr auto a : std::define_static_array(std::meta::annotations_of_with_type(R, ^^Ann))) {
		constexpr auto val = std::meta::extract<Ann>(a);
		fn(val);
	}
}

template<typename T, typename Ann, typename Fn>
constexpr void for_each_annotation(Fn&& fn) {
	using U = std::remove_cvref_t<T>;
	if constexpr (std::is_class_v<U> || std::is_enum_v<U>)
		for_each_annotation<type_of<U>(), Ann>(std::forward<Fn>(fn));
}

namespace detail {

template<typename Base, typename Derived>
constexpr decltype(auto) cast_to_base(Derived&& obj) noexcept {
	if constexpr (std::is_const_v<std::remove_reference_t<Derived>>)
		return static_cast<const Base&>(obj);
	else if constexpr (std::is_lvalue_reference_v<Derived>)
		return static_cast<Base&>(obj);
	else
		return static_cast<Base&&>(obj);
}

template<std::meta::info M, typename Fn>
constexpr void invoke_meta(Fn&& fn) {
	if constexpr (requires { fn.template operator()<M>(); })
		fn.template operator()<M>();
	else
		fn(info_c<M>{});
}

template<std::meta::info M, typename Fn, typename Val>
constexpr void invoke_member(Fn&& fn, Val&& val) {
	if constexpr (requires { fn.template operator()<M>(std::forward<Val>(val)); })
		fn.template operator()<M>(std::forward<Val>(val));
	else if constexpr (requires { fn(info_c<M>{}, std::forward<Val>(val)); })
		fn(info_c<M>{}, std::forward<Val>(val));
	else
		fn(std::meta::identifier_of(M), std::forward<Val>(val));
}

template<std::meta::info M, typename Fn, typename ValA, typename ValB>
constexpr void invoke_member_pair(Fn&& fn, ValA&& a, ValB&& b) {
	if constexpr (requires { fn.template operator()<M>(std::forward<ValA>(a), std::forward<ValB>(b)); })
		fn.template operator()<M>(std::forward<ValA>(a), std::forward<ValB>(b));
	else if constexpr (requires { fn(info_c<M>{}, std::forward<ValA>(a), std::forward<ValB>(b)); })
		fn(info_c<M>{}, std::forward<ValA>(a), std::forward<ValB>(b));
	else
		fn(std::meta::identifier_of(M), std::forward<ValA>(a), std::forward<ValB>(b));
}

}

template<typename T>
[[nodiscard]] consteval bool has_virtual_base() {
	using U = std::remove_cvref_t<T>;
	if constexpr (!std::is_class_v<U>) return false;
	else {
		constexpr auto r = type_of<U>();
		constexpr auto ctx = std::meta::access_context::unchecked();
		bool found = false;
		template for (constexpr auto b : std::define_static_array(std::meta::bases_of(r, ctx))) {
			if constexpr (std::meta::is_virtual(b))
				found = true;
			else {
				using BaseT = std::remove_cvref_t<typename [:std::meta::type_of(b):]>;
				if constexpr (has_virtual_base<BaseT>())
					found = true;
			}
		}
		return found;
	}
}

template<typename T>
[[nodiscard]] consteval size_t field_count() {
	using U = std::remove_cvref_t<T>;
	if constexpr (!std::is_class_v<U>) return 0;
	else {
		constexpr auto r = type_of<U>();
		constexpr auto ctx = std::meta::access_context::unchecked();
		size_t n = std::meta::nonstatic_data_members_of(r, ctx).size();
		template for (constexpr auto b : std::define_static_array(std::meta::bases_of(r, ctx))) {
			if constexpr (!std::meta::is_virtual(b)) {
				using BaseT = std::remove_cvref_t<typename [:std::meta::type_of(b):]>;
				n += field_count<BaseT>();
			}
		}
		return n;
	}
}

template<typename T>
[[nodiscard]] consteval bool has_fields() {
	return field_count<T>() > 0;
}

template<typename T>
[[nodiscard]] consteval bool has_member_named(std::string_view target) {
	using U = std::remove_cvref_t<T>;
	if constexpr (!std::is_class_v<U>) return false;
	else {
		constexpr auto ctx = std::meta::access_context::unchecked();
		for (auto m : std::meta::members_of(type_of<U>(), ctx))
			if (std::meta::has_identifier(m) && std::meta::identifier_of(m) == target)
				return true;
		return false;
	}
}

template<typename T, typename Fn>
constexpr void for_each_direct_base(Fn&& fn) {
	using U = std::remove_cvref_t<T>;
	constexpr auto r = type_of<U>();
	constexpr auto ctx = std::meta::access_context::unchecked();
	template for (constexpr auto b : std::define_static_array(std::meta::bases_of(r, ctx)))
		detail::invoke_meta<b>(fn);
}

template<typename T, typename Fn>
constexpr void for_each_field(Fn&& fn) {
	using U = std::remove_cvref_t<T>;
	constexpr auto r = type_of<U>();
	constexpr auto ctx = std::meta::access_context::unchecked();
	template for (constexpr auto b : std::define_static_array(std::meta::bases_of(r, ctx))) {
		static_assert(!std::meta::is_virtual(b), "Virtual base classes are not supported in reflect::for_each_field");
		using BaseT = std::remove_cvref_t<typename [:std::meta::type_of(b):]>;
		for_each_field<BaseT>(fn);
	}
	template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(r, ctx)))
		detail::invoke_meta<m>(fn);
}

template<typename T, typename Fn>
constexpr void for_each_member(T&& obj, Fn&& fn) {
	using U = std::remove_cvref_t<T>;
	constexpr auto r = type_of<U>();
	constexpr auto ctx = std::meta::access_context::unchecked();
	template for (constexpr auto b : std::define_static_array(std::meta::bases_of(r, ctx))) {
		static_assert(!std::meta::is_virtual(b), "Virtual base classes are not supported in reflect::for_each_member");
		using BaseT = std::remove_cvref_t<typename [:std::meta::type_of(b):]>;
		for_each_member(detail::cast_to_base<BaseT>(std::forward<T>(obj)), fn);
	}
	template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(r, ctx)))
		detail::invoke_member<m>(fn, std::forward<T>(obj).[:m:]);
}

template<typename T, typename Fn>
constexpr void for_each_member_pair(const T& a, const T& b, Fn&& fn) {
	using U = std::remove_cvref_t<T>;
	constexpr auto r = type_of<U>();
	constexpr auto ctx = std::meta::access_context::unchecked();
	template for (constexpr auto base : std::define_static_array(std::meta::bases_of(r, ctx))) {
		static_assert(!std::meta::is_virtual(base), "Virtual base classes are not supported in reflect::for_each_member_pair");
		using BaseT = std::remove_cvref_t<typename [:std::meta::type_of(base):]>;
		for_each_member_pair(static_cast<const BaseT&>(a), static_cast<const BaseT&>(b), fn);
	}
	template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(r, ctx)))
		detail::invoke_member_pair<m>(fn, a.[:m:], b.[:m:]);
}

template<typename T, typename Fn>
constexpr void for_each_method(Fn&& fn) {
	using U = std::remove_cvref_t<T>;
	constexpr auto r = type_of<U>();
	constexpr auto ctx = std::meta::access_context::unchecked();
	template for (constexpr auto m : std::define_static_array(std::meta::members_of(r, ctx))) {
		if constexpr (std::meta::is_function(m)
			&& !std::meta::is_special_member_function(m)
			&& !std::meta::is_operator_function(m)
			&& !std::meta::is_conversion_function(m)
			&& !std::meta::is_static_member(m)
			&& std::meta::is_public(m)
			&& std::meta::has_identifier(m))
			detail::invoke_meta<m>(fn);
	}
}

template<typename E, typename Fn>
requires std::is_enum_v<std::remove_cvref_t<E>>
constexpr void for_each_enumerator(Fn&& fn) {
	constexpr auto r = type_of<E>();
	template for (constexpr auto e : std::define_static_array(std::meta::enumerators_of(r)))
		detail::invoke_meta<e>(fn);
}

template<typename T>
[[nodiscard]] constexpr bool struct_equal(const T& a, const T& b) {
	bool eq = true;
	for_each_member_pair(a, b, [&]<std::meta::info>(const auto& va, const auto& vb) {
		if (!eq) return;
		using V = std::remove_cvref_t<decltype(va)>;
		if constexpr (requires { { va == vb } -> std::convertible_to<bool>; }) {
			if (!static_cast<bool>(va == vb)) eq = false;
		}
		else if constexpr (std::is_class_v<V> && has_fields<V>()) {
			if (!struct_equal(va, vb)) eq = false;
		}
		else
			static_assert(false, "reflect::struct_equal requires members to be equality-comparable or reflected structs");
	});
	return eq;
}

}
