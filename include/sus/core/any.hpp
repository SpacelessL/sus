#pragma once

#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <format>
#include <meta>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "../diag/debug.hpp"
#include "../serialize/core.hpp"
#include "../serialize/schema.hpp"
#include "../serialize/text.hpp"
#include "reflect.hpp"

namespace spaceless {

struct copyable {};

struct move_only {
	move_only() = default;
	move_only(const move_only&) = delete;
	move_only(move_only&&) = default;
	move_only& operator = (const move_only&) = delete;
	move_only& operator = (move_only&&) = default;
};

struct immovable {
	immovable() = default;
	immovable(const immovable&) = delete;
	immovable(immovable&&) = delete;
	immovable& operator = (const immovable&) = delete;
	immovable& operator = (immovable&&) = delete;
};

namespace detail {

template<typename T>
consteval std::string_view any_type_name() {
	using U = std::remove_cvref_t<T>;
	if constexpr (constexpr auto ann = reflect::annotation<U, ser::type_id>(); ann)
		return ann->name;
	return reflect::qualified_name_of<U>();
}

template<typename T>
consteval uint64_t any_type_hash() {
	return ser::detail::fnv1a_sv(14695981039346656037ull, any_type_name<T>());
}

template<typename T>
concept AnySerializable = ser::detail::is_serializable<T, true>();

struct any_vtable {
	std::string_view type_name;
	uint64_t type_hash = 0;
	void (*destroy)(void* storage) noexcept = nullptr;
	void (*move)(void* dst, void* src) noexcept = nullptr;
	void (*copy)(void* dst, const void* src) = nullptr;
	bool (*equals)(const void* a, const void* b) = nullptr;
	void* (*ptr)(void* storage) noexcept = nullptr;
	ser::status (*encode)(const void* obj, ser::any_encoder& enc) = nullptr;
};

struct any_factory {
	std::string_view type_name;
	uint64_t type_hash = 0;
	size_t sbo_size = 0;
	size_t sbo_align = alignof(void*);
	const any_vtable* vtable = nullptr;
	ser::status (*decode)(void* storage, size_t sbo_size, ser::any_decoder& dec) = nullptr;
};

bool register_any_factory(const any_factory& factory);
std::optional<any_factory> find_any_factory(uint64_t type_hash, size_t sbo_size, size_t sbo_align) noexcept;
std::optional<any_factory> find_any_factory(std::string_view type_name, size_t sbo_size, size_t sbo_align) noexcept;

consteval size_t effective_sbo_align(size_t requested) noexcept {
	return requested < alignof(void*) ? alignof(void*) : requested;
}

consteval size_t effective_sbo_size(size_t requested, size_t align) noexcept {
	if (requested == 0) return 0;
	size_t min_buf = requested < sizeof(void*) ? sizeof(void*) : requested;
	size_t a = effective_sbo_align(align);
	size_t total = ((min_buf + sizeof(void*) + a - 1) / a) * a;
	return total - sizeof(void*);
}

template<typename T, size_t SboSize, size_t SboAlign, bool Movable = true>
inline constexpr bool any_use_sbo_v = sizeof(T) <= SboSize
	&& alignof(T) <= SboAlign
	&& (!Movable || std::is_nothrow_move_constructible_v<T>);

template<typename T, size_t SboSize, size_t SboAlign, bool Movable = true, typename... Args>
T* any_construct(void* storage, Args&&... args) {
	if constexpr (any_use_sbo_v<T, SboSize, SboAlign, Movable>)
		return std::construct_at(reinterpret_cast<T*>(storage), std::forward<Args>(args)...);
	else {
		auto* p = new T(std::forward<Args>(args)...);
		*reinterpret_cast<T**>(storage) = p;
		return p;
	}
}

template<typename T, size_t SboSize, size_t SboAlign, bool Movable = true>
constexpr any_vtable make_base_vtable() noexcept {
	any_vtable vt{};
	vt.type_name = any_type_name<T>();
	vt.type_hash = any_type_hash<T>();
	vt.destroy = [](void* s) noexcept {
		if constexpr (any_use_sbo_v<T, SboSize, SboAlign, Movable>)
			std::destroy_at(std::launder(reinterpret_cast<T*>(s)));
		else {
			auto** p = reinterpret_cast<T**>(s);
			delete *p;
			*p = nullptr;
		}
	};
	if constexpr (Movable) {
		vt.move = [](void* dst, void* src) noexcept {
			if constexpr (any_use_sbo_v<T, SboSize, SboAlign, Movable>) {
				auto* sp = std::launder(reinterpret_cast<T*>(src));
				std::construct_at(reinterpret_cast<T*>(dst), std::move(*sp));
				std::destroy_at(sp);
			}
			else {
				auto** dp = reinterpret_cast<T**>(dst);
				auto** sp = reinterpret_cast<T**>(src);
				*dp = *sp;
				*sp = nullptr;
			}
		};
	}
	if constexpr (std::is_copy_constructible_v<T>) {
		vt.copy = [](void* dst, const void* src) {
			if constexpr (any_use_sbo_v<T, SboSize, SboAlign, Movable>)
				std::construct_at(reinterpret_cast<T*>(dst), *std::launder(reinterpret_cast<const T*>(src)));
			else
				*reinterpret_cast<T**>(dst) = new T(**reinterpret_cast<const T* const*>(src));
		};
	}
	if constexpr (std::equality_comparable<T>) {
		vt.equals = [](const void* a, const void* b) {
			return *static_cast<const T*>(a) == *static_cast<const T*>(b);
		};
	}
	vt.ptr = [](void* s) noexcept -> void* {
		if constexpr (any_use_sbo_v<T, SboSize, SboAlign, Movable>)
			return std::launder(reinterpret_cast<T*>(s));
		else
			return *reinterpret_cast<T**>(s);
	};
	if constexpr (AnySerializable<T>) {
		vt.encode = [](const void* obj, ser::any_encoder& enc) {
			return ser::serialize(enc, *static_cast<const T*>(obj));
		};
	}
	return vt;
}

template<typename T, bool BasesFirst>
consteval void collect_public_methods(std::vector<std::meta::info>& out, std::string_view filter = {}) {
	using U = std::remove_cvref_t<T>;
	if constexpr (!std::is_class_v<U>) return;
	else {
		constexpr auto r = reflect::type_of<U>();
		constexpr auto ctx = std::meta::access_context::unchecked();
		auto add_own = [&] {
			for (auto m : std::meta::members_of(r, ctx)) {
				if (std::meta::is_function(m)
					&& !std::meta::is_special_member_function(m)
					&& !std::meta::is_operator_function(m)
					&& !std::meta::is_conversion_function(m)
					&& !std::meta::is_static_member(m)
					&& std::meta::is_public(m)
					&& std::meta::has_identifier(m)
					&& (filter.empty() || std::meta::identifier_of(m) == filter))
					out.push_back(m);
			}
		};
		auto add_bases = [&] {
			template for (constexpr auto b : std::define_static_array(std::meta::bases_of(r, ctx))) {
				if constexpr (!std::meta::is_virtual(b)) {
					using BaseT = std::remove_cvref_t<typename [:std::meta::type_of(b):]>;
					collect_public_methods<BaseT, BasesFirst>(out, filter);
				}
			}
		};
		if constexpr (BasesFirst) { add_bases(); add_own(); }
		else { add_own(); add_bases(); }
	}
}

template<typename Spec>
consteval std::vector<std::meta::info> spec_methods() {
	using U = std::remove_cvref_t<Spec>;
	static_assert(!reflect::has_virtual_base<U>(), "Virtual bases are not supported in any<Spec>");
	std::vector<std::meta::info> out;
	collect_public_methods<U, true>(out);
	return out;
}

template<typename Spec>
inline constexpr bool has_spec_methods_v = !spec_methods<Spec>().empty();

template<typename R, bool IsNoexcept, typename... Args>
struct any_sig_helper {
	template<std::meta::info M, bool IsConst>
	struct slot {
		using ptr_t = std::conditional_t<IsConst,
			R (*)(const void*, Args...) noexcept(IsNoexcept),
			R (*)(void*, Args...) noexcept(IsNoexcept)>;
		std::conditional_t<IsConst, const void*, void*> obj;
		ptr_t fn;

		R operator () (Args... args) const noexcept(IsNoexcept) {
			return fn(obj, std::forward<Args>(args)...);
		}
	};

	template<typename T, std::meta::info M, bool IsConst>
	static consteval std::optional<std::meta::info> find_match() noexcept {
		using U = std::remove_cvref_t<T>;
		if constexpr (!std::is_class_v<U>) return std::nullopt;
		else {
			using ObjT = std::conditional_t<IsConst, const U&, U&>;
			std::optional<std::meta::info> matched;
			template for (constexpr auto tm : std::define_static_array([] {
				std::vector<std::meta::info> v;
				collect_public_methods<U, false>(v, std::meta::identifier_of(M));
				return v;
			}())) {
				if (!matched) {
					if constexpr ((!IsConst || std::meta::is_const(tm))
						&& (!IsNoexcept || std::meta::is_noexcept(tm))
						&& ((std::is_void_v<R> && requires (ObjT o, Args&&... a) { { o.[:tm:](std::forward<Args>(a)...) } -> std::same_as<void>; })
							|| (!std::is_void_v<R> && requires (ObjT o, Args&&... a) { { o.[:tm:](std::forward<Args>(a)...) } -> std::convertible_to<R>; })))
						matched = tm;
				}
			}
			return matched;
		}
	}

	template<typename T, std::meta::info TM, bool IsConst>
	static R thunk_impl(std::conditional_t<IsConst, const void*, void*> p, Args... args) noexcept(IsNoexcept) {
		if constexpr (IsConst)
			return static_cast<const T*>(p)->[:TM:](std::forward<Args>(args)...);
		else
			return static_cast<T*>(p)->[:TM:](std::forward<Args>(args)...);
	}

	template<typename T, std::meta::info M, bool IsConst>
	static constexpr auto make_thunk() noexcept {
		constexpr auto tm = *find_match<T, M, IsConst>();
		return &thunk_impl<std::remove_cvref_t<T>, tm, IsConst>;
	}
};

template<std::meta::info M>
consteval auto deduce_any_sig() {
	using R = typename [:std::meta::return_type_of(M):];
	constexpr auto params = std::define_static_array(std::meta::parameters_of(M));
	return [&]<size_t... Is>(std::index_sequence<Is...>) {
		return any_sig_helper<R, std::meta::is_noexcept(M), typename [:std::meta::type_of(params[Is]):]...>{};
	}(std::make_index_sequence<params.size()>{});
}

template<std::meta::info M> using any_sig_t = decltype(deduce_any_sig<M>());
template<std::meta::info M> using any_slot_t = typename any_sig_t<M>::template slot<M, std::meta::is_const(M)>;
template<std::meta::info M> using any_fn_ptr_t = typename any_slot_t<M>::ptr_t;

template<std::meta::info... Ms>
struct overload_slot : any_slot_t<Ms>... {
	using any_slot_t<Ms>::operator ()...;
};

struct method_group {
	std::string_view name;
	std::vector<size_t> indices;
};

template<typename Spec, bool ConstOnly>
consteval std::vector<method_group> group_methods() {
	auto all = spec_methods<Spec>();
	std::vector<method_group> groups;
	for (size_t i = 0; i < all.size(); ++i) {
		if (ConstOnly && !std::meta::is_const(all[i])) continue;
		std::string_view nm = std::meta::identifier_of(all[i]);
		bool merged = false;
		for (auto& g : groups) {
			if (g.name == nm) {
				g.indices.push_back(i);
				merged = true;
				break;
			}
		}
		if (!merged) groups.push_back({ nm, { i } });
	}
	return groups;
}

template<typename Spec, bool ConstOnly, size_t GroupIdx>
consteval auto group_indices_array() {
	constexpr size_t K = group_methods<Spec, ConstOnly>()[GroupIdx].indices.size();
	auto groups = group_methods<Spec, ConstOnly>();
	std::array<size_t, K> arr{};
	for (size_t j = 0; j < K; ++j) arr[j] = groups[GroupIdx].indices[j];
	return arr;
}

consteval std::string make_vt_field_name(size_t i) {
	std::string s = "m_";
	size_t base = s.size();
	do { s.push_back(static_cast<char>('0' + (i % 10))); i /= 10; } while (i > 0);
	for (size_t l = base, r = s.size() - 1; l < r; ++l, --r) std::swap(s[l], s[r]);
	return s;
}

template<typename Spec>
struct any_spec_types {
	struct method_vtable;
	struct proxy;
	struct const_proxy;

	consteval {
		auto all = spec_methods<Spec>();
		std::vector<std::meta::info> vt_specs;
		for (size_t i = 0; i < all.size(); ++i) {
			auto pt = std::meta::substitute(^^any_fn_ptr_t, { std::meta::reflect_constant(all[i]) });
			vt_specs.push_back(std::meta::data_member_spec(pt, { .name = make_vt_field_name(i) }));
		}
		std::meta::define_aggregate(^^method_vtable, vt_specs);

		auto build_proxy = [&](std::meta::info target, bool const_only) {
			auto groups = const_only ? group_methods<Spec, true>() : group_methods<Spec, false>();
			std::vector<std::meta::info> px_specs;
			for (const auto& g : groups) {
				std::meta::info member_t{};
				if (g.indices.size() == 1)
					member_t = std::meta::substitute(^^any_slot_t, { std::meta::reflect_constant(all[g.indices[0]]) });
				else {
					std::vector<std::meta::info> args;
					for (size_t idx : g.indices) args.push_back(std::meta::reflect_constant(all[idx]));
					member_t = std::meta::substitute(^^overload_slot, args);
				}
				px_specs.push_back(std::meta::data_member_spec(member_t, { .name = g.name }));
			}
			std::meta::define_aggregate(target, px_specs);
		};
		build_proxy(^^proxy, false);
		build_proxy(^^const_proxy, true);
	}
};

template<typename Spec>
struct any_spec_vtable : any_vtable {
	typename any_spec_types<std::remove_cvref_t<Spec>>::method_vtable methods{};
};

template<typename Spec>
using any_vtable_for_t = std::conditional_t<has_spec_methods_v<Spec>, any_spec_vtable<Spec>, any_vtable>;

template<typename T, typename Spec>
consteval bool models_spec() noexcept {
	if constexpr (!has_spec_methods_v<Spec>)
		return true;
	else {
		constexpr bool const_only = std::is_const_v<std::remove_reference_t<Spec>>;
		bool ok = true;
		template for (constexpr auto m : std::define_static_array(spec_methods<Spec>())) {
			if constexpr (!const_only || std::meta::is_const(m)) {
				if constexpr (!any_sig_t<m>::template find_match<T, m, std::meta::is_const(m)>().has_value())
					ok = false;
			}
		}
		return ok;
	}
}

template<typename Spec, typename T>
constexpr typename any_spec_types<std::remove_cvref_t<Spec>>::method_vtable make_method_vtable() noexcept {
	using PlainSpec = std::remove_cvref_t<Spec>;
	using vt_t = typename any_spec_types<PlainSpec>::method_vtable;
	constexpr bool const_only = std::is_const_v<std::remove_reference_t<Spec>>;
	vt_t res{};
	constexpr auto all = std::define_static_array(spec_methods<PlainSpec>());
	constexpr auto fields = std::define_static_array(std::meta::nonstatic_data_members_of(^^vt_t, std::meta::access_context::unchecked()));
	[&]<size_t... Is>(std::index_sequence<Is...>) {
		(([&] {
			constexpr auto M = all[Is];
			if constexpr (!const_only || std::meta::is_const(M))
				res.[:fields[Is]:] = any_sig_t<M>::template make_thunk<T, M, std::meta::is_const(M)>();
		}()), ...);
	}(std::make_index_sequence<all.size()>{});
	return res;
}

template<typename Spec, typename T>
const typename any_spec_types<std::remove_cvref_t<Spec>>::method_vtable* get_method_vtable() noexcept {
	static constexpr auto vt = make_method_vtable<Spec, T>();
	return &vt;
}

template<typename Spec, typename T, size_t SboSize, size_t SboAlign>
const any_vtable_for_t<Spec>* get_any_vtable() noexcept {
	constexpr bool movable = std::is_move_constructible_v<Spec>;
	if constexpr (!has_spec_methods_v<Spec>) {
		static constexpr any_vtable vt = make_base_vtable<T, SboSize, SboAlign, movable>();
		return &vt;
	}
	else {
		static constexpr any_spec_vtable<Spec> vt{
			make_base_vtable<T, SboSize, SboAlign, movable>(),
			make_method_vtable<Spec, T>(),
		};
		return &vt;
	}
}

template<typename Spec, bool ConstOnly, size_t GroupIdx, typename PtrT, size_t... Js>
auto make_overload_slot(PtrT obj, const typename any_spec_types<Spec>::method_vtable* vt, std::index_sequence<Js...>) noexcept {
	using vt_t = typename any_spec_types<Spec>::method_vtable;
	constexpr auto all = std::define_static_array(spec_methods<Spec>());
	constexpr auto vt_fields = std::define_static_array(std::meta::nonstatic_data_members_of(^^vt_t, std::meta::access_context::unchecked()));
	constexpr auto idxs = group_indices_array<Spec, ConstOnly, GroupIdx>();
	return overload_slot<all[idxs[Js]]...>{ any_slot_t<all[idxs[Js]]>{ obj, vt->[:vt_fields[idxs[Js]]:] }... };
}

template<typename Spec, bool ConstOnly, size_t GroupIdx, typename PtrT>
auto make_group_slot(PtrT obj, const typename any_spec_types<Spec>::method_vtable* vt) noexcept {
	using vt_t = typename any_spec_types<Spec>::method_vtable;
	constexpr auto all = std::define_static_array(spec_methods<Spec>());
	constexpr auto vt_fields = std::define_static_array(std::meta::nonstatic_data_members_of(^^vt_t, std::meta::access_context::unchecked()));
	constexpr auto idxs = group_indices_array<Spec, ConstOnly, GroupIdx>();
	if constexpr (idxs.size() == 1)
		return any_slot_t<all[idxs[0]]>{ obj, vt->[:vt_fields[idxs[0]]:] };
	else
		return make_overload_slot<Spec, ConstOnly, GroupIdx>(obj, vt, std::make_index_sequence<idxs.size()>{});
}

template<typename Spec, bool ConstOnly, typename PtrT>
auto make_proxy_holder(PtrT obj, const typename any_spec_types<Spec>::method_vtable* vt) noexcept {
	using px_t = std::conditional_t<ConstOnly,
		typename any_spec_types<Spec>::const_proxy,
		typename any_spec_types<Spec>::proxy>;
	struct holder {
		px_t px;
		const px_t* operator -> () const noexcept { return &px; }
	};
	constexpr size_t G = group_methods<Spec, ConstOnly>().size();
	return holder{ [&]<size_t... Gs>(std::index_sequence<Gs...>) {
		return px_t{ make_group_slot<Spec, ConstOnly, Gs>(obj, vt)... };
	}(std::make_index_sequence<G>{}) };
}

template<typename T, size_t SboSize, size_t SboAlign>
struct any_registrar {
	static inline const bool registered = [] {
		if constexpr (AnySerializable<T>) {
			any_factory f{
				.type_name = any_type_name<T>(),
				.type_hash = any_type_hash<T>(),
				.sbo_size = SboSize,
				.sbo_align = SboAlign,
				.vtable = get_any_vtable<copyable, T, SboSize, SboAlign>(),
				.decode = [](void* storage, size_t, ser::any_decoder& dec) -> ser::status {
					T val{};
					if (auto res = ser::deserialize(dec, val); !res) return res;
					any_construct<T, SboSize, SboAlign>(storage, std::move(val));
					return {};
				},
			};
			return register_any_factory(f);
		}
		else
			return false;
	}();
};

}

template<typename T, typename Spec>
concept Models = detail::models_spec<T, Spec>();

template<typename Spec = copyable, size_t SboSize = 32, size_t SboAlign = alignof(void*)>
class any {
	static_assert(!std::is_const_v<Spec>, "owning any<Spec> cannot be const-qualified; use const any<Spec> or any<const Spec&>");
	static_assert(!std::is_rvalue_reference_v<Spec>, "any<Spec&&> is not supported");
	static_assert(std::has_single_bit(detail::effective_sbo_align(SboAlign)), "SboAlign must be a power of two");
	using vt_t = detail::any_vtable_for_t<Spec>;
	friend struct ser::codec<any<Spec, SboSize, SboAlign>>;

public:
	static constexpr size_t sbo_align = detail::effective_sbo_align(SboAlign);
	static constexpr size_t sbo_size = detail::effective_sbo_size(SboSize, sbo_align);
	static constexpr bool is_copyable = std::is_copy_constructible_v<Spec>;
	static constexpr bool is_movable = std::is_move_constructible_v<Spec>;
	static constexpr bool has_spec = detail::has_spec_methods_v<Spec>;

	any() noexcept = default;
	any(std::nullptr_t) noexcept {}
	~any() { reset(); }

	any(const any& rhs) requires is_copyable {
		if (rhs.vtable_) {
			rhs.vtable_->copy(storage_, rhs.storage_);
			vtable_ = rhs.vtable_;
		}
	}

	any& operator = (const any& rhs) requires is_copyable {
		if (this != &rhs) {
			any tmp(rhs);
			*this = std::move(tmp);
		}
		return *this;
	}

	any(any&& rhs) noexcept requires is_movable {
		if (rhs.vtable_) {
			rhs.vtable_->move(storage_, rhs.storage_);
			vtable_ = std::exchange(rhs.vtable_, nullptr);
		}
	}

	any& operator = (any&& rhs) noexcept requires is_movable {
		if (this != &rhs) {
			reset();
			if (rhs.vtable_) {
				rhs.vtable_->move(storage_, rhs.storage_);
				vtable_ = std::exchange(rhs.vtable_, nullptr);
			}
		}
		return *this;
	}

	template<typename T, typename... Args>
	requires ((!is_copyable || std::is_copy_constructible_v<std::decay_t<T>>)
		&& std::constructible_from<std::decay_t<T>, Args...>
		&& Models<std::decay_t<T>, Spec>)
	explicit any(std::in_place_type_t<T>, Args&&... args) {
		emplace<T>(std::forward<Args>(args)...);
	}

	template<typename T, typename U = std::decay_t<T>>
	requires (!std::same_as<U, any> && !std::same_as<U, std::nullptr_t>
		&& (!is_copyable || std::is_copy_constructible_v<U>)
		&& std::constructible_from<U, T&&>
		&& Models<U, Spec>)
	any(T&& value) { emplace<U>(std::forward<T>(value)); }

	template<typename T, typename U = std::decay_t<T>>
	requires (is_movable && !std::same_as<U, any> && !std::same_as<U, std::nullptr_t>
		&& (!is_copyable || std::is_copy_constructible_v<U>)
		&& std::constructible_from<U, T&&>
		&& Models<U, Spec>)
	any& operator = (T&& value) {
		any tmp(std::forward<T>(value));
		*this = std::move(tmp);
		return *this;
	}

	template<typename T, typename... Args>
	requires ((!is_copyable || std::is_copy_constructible_v<std::decay_t<T>>) && Models<std::decay_t<T>, Spec>)
	std::decay_t<T>& emplace(Args&&... args) {
		using U = std::decay_t<T>;
		reset();
		if constexpr (!has_spec && is_movable)
			(void)&detail::any_registrar<U, sbo_size, sbo_align>::registered;
		U* p = detail::any_construct<U, sbo_size, sbo_align, is_movable>(storage_, std::forward<Args>(args)...);
		vtable_ = detail::get_any_vtable<Spec, U, sbo_size, sbo_align>();
		return *p;
	}

	void reset() noexcept {
		if (vtable_) {
			vtable_->destroy(storage_);
			vtable_ = nullptr;
		}
	}

	[[nodiscard]] bool has_value() const noexcept { return vtable_ != nullptr; }
	[[nodiscard]] explicit operator bool () const noexcept { return has_value(); }
	[[nodiscard]] std::string_view type_name() const noexcept { return vtable_ ? vtable_->type_name : std::string_view{}; }
	[[nodiscard]] uint64_t type_hash() const noexcept { return vtable_ ? vtable_->type_hash : 0; }
	[[nodiscard]] const vt_t* vtable() const noexcept { return vtable_; }
	[[nodiscard]] void* raw_ptr() noexcept { return vtable_ ? vtable_->ptr(storage_) : nullptr; }
	[[nodiscard]] const void* raw_ptr() const noexcept { return vtable_ ? vtable_->ptr(const_cast<std::byte*>(storage_)) : nullptr; }

	template<typename T>
	[[nodiscard]] bool is() const noexcept {
		return vtable_ && vtable_->type_hash == detail::any_type_hash<std::decay_t<T>>();
	}

	template<typename T>
	[[nodiscard]] T* try_as() noexcept { return is<T>() ? static_cast<T*>(raw_ptr()) : nullptr; }

	template<typename T>
	[[nodiscard]] const T* try_as() const noexcept { return is<T>() ? static_cast<const T*>(raw_ptr()) : nullptr; }

	template<typename T>
	[[nodiscard]] T& as() {
		auto* p = try_as<T>();
		ASSERT(p != nullptr, "spaceless::any type mismatch", type_name(), detail::any_type_name<T>());
		return *p;
	}

	template<typename T>
	[[nodiscard]] const T& as() const {
		auto* p = try_as<T>();
		ASSERT(p != nullptr, "spaceless::any type mismatch", type_name(), detail::any_type_name<T>());
		return *p;
	}

	template<typename T>
	requires std::is_move_constructible_v<T>
	[[nodiscard]] T take() {
		T out = std::move(as<T>());
		reset();
		return out;
	}

	[[nodiscard]] bool operator == (const any& rhs) const {
		if (vtable_ != rhs.vtable_) return false;
		if (!vtable_) return true;
		if (!vtable_->equals) return false;
		return vtable_->equals(raw_ptr(), rhs.raw_ptr());
	}

	auto operator -> () noexcept requires has_spec {
		DASSERT(has_value(), "dereferencing empty any");
		return detail::make_proxy_holder<Spec, false>(raw_ptr(), &vtable_->methods);
	}

	auto operator -> () const noexcept requires has_spec {
		DASSERT(has_value(), "dereferencing empty any");
		return detail::make_proxy_holder<Spec, true>(raw_ptr(), &vtable_->methods);
	}

	operator any<Spec&> () noexcept requires has_spec {
		return has_value() ? any<Spec&>(raw_ptr(), &vtable_->methods) : any<Spec&>{};
	}

	operator any<const Spec&> () const noexcept requires has_spec {
		return has_value() ? any<const Spec&>(raw_ptr(), &vtable_->methods) : any<const Spec&>{};
	}

private:
	[[nodiscard]] void* raw_storage() noexcept { return storage_; }
	void adopt(const vt_t* vt) noexcept { vtable_ = vt; }

	alignas(sbo_align) std::byte storage_[sbo_size < sizeof(void*) ? sizeof(void*) : sbo_size]{};
	const vt_t* vtable_ = nullptr;
};

template<typename Spec, size_t SboSize, size_t SboAlign>
class any<Spec&, SboSize, SboAlign> {
	static_assert(detail::has_spec_methods_v<Spec>, "any<Spec&> requires a Spec with at least one method");
	using plain_spec_t = std::remove_const_t<Spec>;
	using vt_t = typename detail::any_spec_types<plain_spec_t>::method_vtable;
	static constexpr bool is_const_spec = std::is_const_v<Spec>;
	using ptr_t = std::conditional_t<is_const_spec, const void*, void*>;

	template<typename, size_t, size_t> friend class any;

	any(ptr_t obj, const vt_t* vt) noexcept : obj_(obj), vt_(vt) {}

public:
	any() noexcept = default;
	any(std::nullptr_t) noexcept {}
	any(const any&) noexcept = default;
	any& operator = (const any&) noexcept = default;

	any(const any<plain_spec_t&, SboSize, SboAlign>& mut_ref) noexcept requires is_const_spec
		: obj_(mut_ref.obj_), vt_(mut_ref.vt_) {}

	template<typename T>
	requires (!is_const_spec && !std::same_as<std::remove_cvref_t<T>, any> && Models<T, Spec>)
	any(T& obj) noexcept : obj_(&obj), vt_(detail::get_method_vtable<Spec, T>()) {}

	template<typename T>
	requires (is_const_spec
		&& !std::same_as<std::remove_cvref_t<T>, any>
		&& !std::same_as<std::remove_cvref_t<T>, any<plain_spec_t&, SboSize, SboAlign>>
		&& Models<T, Spec>)
	any(const T& obj) noexcept : obj_(&obj), vt_(detail::get_method_vtable<Spec, T>()) {}

	[[nodiscard]] bool has_value() const noexcept { return obj_ != nullptr && vt_ != nullptr; }
	[[nodiscard]] explicit operator bool () const noexcept { return has_value(); }

	auto operator -> () const noexcept {
		DASSERT(has_value(), "dereferencing empty any<Spec&>");
		return detail::make_proxy_holder<plain_spec_t, is_const_spec>(obj_, vt_);
	}

private:
	ptr_t obj_ = nullptr;
	const vt_t* vt_ = nullptr;
};

template<typename T, size_t SboSize = 32, size_t SboAlign = alignof(void*)>
inline void register_any_type() noexcept {
	constexpr size_t a = detail::effective_sbo_align(SboAlign);
	(void)&detail::any_registrar<std::decay_t<T>, detail::effective_sbo_size(SboSize, a), a>::registered;
}

namespace ser {

template<typename Spec, size_t SboSize, size_t SboAlign>
requires (!std::is_reference_v<Spec>)
struct codec<any<Spec, SboSize, SboAlign>> {
	using A = any<Spec, SboSize, SboAlign>;
	static constexpr type_kind schema_kind = type_kind::any_;

	template<typename Enc>
	static status serialize(Enc& enc, const A& a) {
		const auto* vt = a.vtable();
		return enc.write_any(
			a.has_value(),
			vt ? vt->type_name : std::string_view{},
			vt ? vt->type_hash : 0,
			vt && vt->encode != nullptr,
			[&](any_encoder& sub) -> status { return vt->encode(a.raw_ptr(), sub); });
	}

	template<typename Dec>
	requires (!A::has_spec && A::is_movable)
	static status deserialize(Dec& dec, A& a) {
		a.reset();
		auto r = dec.read_any([&](std::string_view type_name, uint64_t type_hash, any_decoder& sub) -> status {
			auto f = !type_name.empty()
				? spaceless::detail::find_any_factory(type_name, A::sbo_size, A::sbo_align)
				: spaceless::detail::find_any_factory(type_hash, A::sbo_size, A::sbo_align);
			if (!f || !f->decode)
				return std::unexpected(errc::unknown_type);
			if constexpr (A::is_copyable)
				if (!f->vtable || !f->vtable->copy)
					return std::unexpected(errc::unknown_type);
			if (auto dr = f->decode(a.raw_storage(), A::sbo_size, sub); !dr) return dr;
			a.adopt(f->vtable);
			return {};
		});
		if (!r) {
			a.reset();
			return r;
		}
		return {};
	}
};

}
}

template<typename Spec, size_t SboSize, size_t SboAlign>
requires (!std::is_reference_v<Spec>)
struct std::formatter<spaceless::any<Spec, SboSize, SboAlign>> : spaceless::ser::detail::pretty_formatter_base {
	template<class FmtContext>
	auto format(const spaceless::any<Spec, SboSize, SboAlign>& a, FmtContext& ctx) const {
		spaceless::ser::text_options opt{};
		opt.pretty = pretty;
		spaceless::ser::detail::out_iter_writer w(ctx.out());
		spaceless::ser::text_encoder enc(w, opt);
		(void)spaceless::ser::serialize(enc, a);
		return std::move(w).out();
	}
};
