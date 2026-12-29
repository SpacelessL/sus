#pragma once

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <meta>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "debug.hpp"
#include "reflect.hpp"

namespace spaceless {

namespace detail {

struct sbo_vtable_base {
	std::string_view type_name;
	void (*destroy)(void* storage) noexcept = nullptr;
	void (*move)(void* dst, void* src) noexcept = nullptr;
	void (*copy)(void* dst, const void* src) = nullptr;
	void* (*ptr)(void* storage) noexcept = nullptr;
};

template<typename T, size_t SboSize>
inline constexpr bool sbo_fits_v = sizeof(T) <= SboSize
	&& alignof(T) <= alignof(std::max_align_t)
	&& std::is_nothrow_move_constructible_v<T>;

template<typename T, size_t SboSize, typename... Args>
T* sbo_construct(void* storage, Args&&... args) {
	if constexpr (sbo_fits_v<T, SboSize>)
		return std::construct_at(reinterpret_cast<T*>(storage), std::forward<Args>(args)...);
	else {
		auto* p = new T(std::forward<Args>(args)...);
		*reinterpret_cast<T**>(storage) = p;
		return p;
	}
}

template<typename T, size_t SboSize>
constexpr sbo_vtable_base make_sbo_vtable(std::string_view tname) noexcept {
	sbo_vtable_base vt{};
	vt.type_name = tname;
	vt.destroy = [](void* s) noexcept {
		if constexpr (sbo_fits_v<T, SboSize>)
			std::destroy_at(std::launder(reinterpret_cast<T*>(s)));
		else {
			auto** p = reinterpret_cast<T**>(s);
			delete *p;
			*p = nullptr;
		}
	};
	vt.move = [](void* dst, void* src) noexcept {
		if constexpr (sbo_fits_v<T, SboSize>) {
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
	if constexpr (std::is_copy_constructible_v<T>) {
		vt.copy = [](void* dst, const void* src) {
			if constexpr (sbo_fits_v<T, SboSize>)
				std::construct_at(reinterpret_cast<T*>(dst), *std::launder(reinterpret_cast<const T*>(src)));
			else
				*reinterpret_cast<T**>(dst) = new T(**reinterpret_cast<const T* const*>(src));
		};
	}
	vt.ptr = [](void* s) noexcept -> void* {
		if constexpr (sbo_fits_v<T, SboSize>)
			return std::launder(reinterpret_cast<T*>(s));
		else
			return *reinterpret_cast<T**>(s);
	};
	return vt;
}

template<typename VTable, size_t SboSize, bool Copyable>
class any_storage {
public:
	static constexpr size_t sbo_size = SboSize;
	static constexpr bool is_copyable = Copyable;

	any_storage() noexcept = default;
	~any_storage() { reset(); }

	any_storage(const any_storage& rhs) requires Copyable {
		if (rhs.vtable_) {
			rhs.vtable_->copy(storage_, rhs.storage_);
			vtable_ = rhs.vtable_;
		}
	}

	any_storage& operator = (const any_storage& rhs) requires Copyable {
		if (this != &rhs) {
			any_storage tmp(rhs);
			*this = std::move(tmp);
		}
		return *this;
	}

	any_storage(any_storage&& rhs) noexcept {
		if (rhs.vtable_) {
			rhs.vtable_->move(storage_, rhs.storage_);
			vtable_ = std::exchange(rhs.vtable_, nullptr);
		}
	}

	any_storage& operator = (any_storage&& rhs) noexcept {
		if (this != &rhs) {
			reset();
			if (rhs.vtable_) {
				rhs.vtable_->move(storage_, rhs.storage_);
				vtable_ = std::exchange(rhs.vtable_, nullptr);
			}
		}
		return *this;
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
	[[nodiscard]] const VTable* vtable() const noexcept { return vtable_; }
	[[nodiscard]] void* raw_ptr() noexcept { return vtable_ ? vtable_->ptr(storage_) : nullptr; }
	[[nodiscard]] const void* raw_ptr() const noexcept { return vtable_ ? vtable_->ptr(const_cast<std::byte*>(storage_)) : nullptr; }

protected:
	template<typename U, typename... Args>
	U& emplace_impl(const VTable* vt, Args&&... args) {
		reset();
		U* p = sbo_construct<U, SboSize>(storage_, std::forward<Args>(args)...);
		vtable_ = vt;
		return *p;
	}

	[[nodiscard]] void* raw_storage() noexcept { return storage_; }
	void adopt(const VTable* vt) noexcept { vtable_ = vt; }

	alignas(std::max_align_t) std::byte storage_[SboSize < sizeof(void*) ? sizeof(void*) : SboSize]{};
	const VTable* vtable_ = nullptr;
};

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
	static_assert(!reflect::has_virtual_base<std::remove_const_t<Spec>>(), "Virtual bases are not supported in any_of specs");
	std::vector<std::meta::info> out;
	collect_public_methods<std::remove_const_t<Spec>, true>(out);
	return out;
}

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
struct any_of_types {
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
struct any_of_vtable : sbo_vtable_base {
	typename any_of_types<std::remove_const_t<Spec>>::method_vtable methods{};
};

template<typename T, typename Spec>
consteval bool models_spec() noexcept {
	constexpr bool const_only = std::is_const_v<Spec>;
	bool ok = true;
	template for (constexpr auto m : std::define_static_array(spec_methods<Spec>())) {
		if constexpr (!const_only || std::meta::is_const(m)) {
			if constexpr (!any_sig_t<m>::template find_match<T, m, std::meta::is_const(m)>().has_value())
				ok = false;
		}
	}
	return ok;
}

template<typename Spec, typename T>
constexpr typename any_of_types<std::remove_const_t<Spec>>::method_vtable make_method_vtable() noexcept {
	using PlainSpec = std::remove_const_t<Spec>;
	using vt_t = typename any_of_types<PlainSpec>::method_vtable;
	constexpr bool const_only = std::is_const_v<Spec>;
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
const typename any_of_types<std::remove_const_t<Spec>>::method_vtable* get_method_vtable() noexcept {
	static constexpr auto vt = make_method_vtable<Spec, T>();
	return &vt;
}

template<typename Spec, typename T, size_t SboSize>
const any_of_vtable<Spec>* get_any_of_vtable() noexcept {
	static constexpr any_of_vtable<Spec> vt{
		make_sbo_vtable<T, SboSize>(reflect::qualified_name_of<T>()),
		make_method_vtable<Spec, T>(),
	};
	return &vt;
}

template<typename Spec, bool ConstOnly, size_t GroupIdx, typename PtrT, size_t... Js>
auto make_overload_slot(PtrT obj, const typename any_of_types<Spec>::method_vtable* vt, std::index_sequence<Js...>) noexcept {
	using vt_t = typename any_of_types<Spec>::method_vtable;
	constexpr auto all = std::define_static_array(spec_methods<Spec>());
	constexpr auto vt_fields = std::define_static_array(std::meta::nonstatic_data_members_of(^^vt_t, std::meta::access_context::unchecked()));
	constexpr auto idxs = group_indices_array<Spec, ConstOnly, GroupIdx>();
	return overload_slot<all[idxs[Js]]...>{ any_slot_t<all[idxs[Js]]>{ obj, vt->[:vt_fields[idxs[Js]]:] }... };
}

template<typename Spec, bool ConstOnly, size_t GroupIdx, typename PtrT>
auto make_group_slot(PtrT obj, const typename any_of_types<Spec>::method_vtable* vt) noexcept {
	using vt_t = typename any_of_types<Spec>::method_vtable;
	constexpr auto all = std::define_static_array(spec_methods<Spec>());
	constexpr auto vt_fields = std::define_static_array(std::meta::nonstatic_data_members_of(^^vt_t, std::meta::access_context::unchecked()));
	constexpr auto idxs = group_indices_array<Spec, ConstOnly, GroupIdx>();
	if constexpr (idxs.size() == 1)
		return any_slot_t<all[idxs[0]]>{ obj, vt->[:vt_fields[idxs[0]]:] };
	else
		return make_overload_slot<Spec, ConstOnly, GroupIdx>(obj, vt, std::make_index_sequence<idxs.size()>{});
}

template<typename Spec, bool ConstOnly, typename PtrT>
auto make_proxy_holder(PtrT obj, const typename any_of_types<Spec>::method_vtable* vt) noexcept {
	using px_t = std::conditional_t<ConstOnly,
		typename any_of_types<Spec>::const_proxy,
		typename any_of_types<Spec>::proxy>;
	struct holder {
		px_t px;
		const px_t* operator -> () const noexcept { return &px; }
	};
	constexpr size_t G = group_methods<Spec, ConstOnly>().size();
	return holder{ [&]<size_t... Gs>(std::index_sequence<Gs...>) {
		return px_t{ make_group_slot<Spec, ConstOnly, Gs>(obj, vt)... };
	}(std::make_index_sequence<G>{}) };
}

}

template<typename T, typename Spec>
concept Models = detail::models_spec<T, Spec>();

template<typename Spec>
class any_ref {
	using plain_spec_t = std::remove_const_t<Spec>;
	using vt_t = typename detail::any_of_types<plain_spec_t>::method_vtable;
	static constexpr bool is_const_spec = std::is_const_v<Spec>;
	using ptr_t = std::conditional_t<is_const_spec, const void*, void*>;

	template<typename> friend class any_ref;
	template<typename, size_t, bool> friend class basic_any_of;

	any_ref(ptr_t obj, const vt_t* vt) noexcept : obj_(obj), vt_(vt) {}

public:
	any_ref() noexcept = default;
	any_ref(std::nullptr_t) noexcept {}
	any_ref(const any_ref&) noexcept = default;
	any_ref& operator = (const any_ref&) noexcept = default;

	any_ref(const any_ref<plain_spec_t>& mut_ref) noexcept requires is_const_spec
		: obj_(mut_ref.obj_), vt_(mut_ref.vt_) {}

	template<typename T>
	requires (!is_const_spec && !std::same_as<std::remove_cvref_t<T>, any_ref> && Models<T, Spec>)
	any_ref(T& obj) noexcept : obj_(&obj), vt_(detail::get_method_vtable<Spec, T>()) {}

	template<typename T>
	requires (is_const_spec
		&& !std::same_as<std::remove_cvref_t<T>, any_ref>
		&& !std::same_as<std::remove_cvref_t<T>, any_ref<plain_spec_t>>
		&& Models<T, Spec>)
	any_ref(const T& obj) noexcept : obj_(&obj), vt_(detail::get_method_vtable<Spec, T>()) {}

	[[nodiscard]] bool has_value() const noexcept { return obj_ != nullptr && vt_ != nullptr; }
	[[nodiscard]] explicit operator bool () const noexcept { return has_value(); }

	auto operator -> () const noexcept {
		DASSERT(has_value(), "dereferencing empty any_ref");
		return detail::make_proxy_holder<plain_spec_t, is_const_spec>(obj_, vt_);
	}

private:
	ptr_t obj_ = nullptr;
	const vt_t* vt_ = nullptr;
};

template<typename Spec, size_t SboSize = 32, bool Copyable = true>
class basic_any_of : public detail::any_storage<detail::any_of_vtable<Spec>, SboSize, Copyable> {
	static_assert(!std::is_const_v<Spec>, "basic_any_of Spec should not be const-qualified");
	using base_t = detail::any_storage<detail::any_of_vtable<Spec>, SboSize, Copyable>;

public:
	using base_t::base_t;
	basic_any_of(std::nullptr_t) noexcept {}

	template<typename T, typename U = std::decay_t<T>>
	requires (!std::same_as<U, basic_any_of> && !std::same_as<U, std::nullptr_t>
		&& (!Copyable || std::is_copy_constructible_v<U>) && Models<U, Spec>)
	basic_any_of(T&& value) { emplace<U>(std::forward<T>(value)); }

	template<typename T, typename U = std::decay_t<T>>
	requires (!std::same_as<U, basic_any_of> && !std::same_as<U, std::nullptr_t>
		&& (!Copyable || std::is_copy_constructible_v<U>) && Models<U, Spec>)
	basic_any_of& operator = (T&& value) {
		basic_any_of tmp(std::forward<T>(value));
		*this = std::move(tmp);
		return *this;
	}

	template<typename T, typename... Args>
	requires ((!Copyable || std::is_copy_constructible_v<std::decay_t<T>>) && Models<std::decay_t<T>, Spec>)
	std::decay_t<T>& emplace(Args&&... args) {
		using U = std::decay_t<T>;
		return this->template emplace_impl<U>(detail::get_any_of_vtable<Spec, U, SboSize>(), std::forward<Args>(args)...);
	}

	template<typename T>
	[[nodiscard]] bool is() const noexcept {
		return this->vtable_ && this->vtable_->type_name == reflect::qualified_name_of<std::decay_t<T>>();
	}

	template<typename T>
	[[nodiscard]] T* try_as() noexcept { return is<T>() ? static_cast<T*>(this->raw_ptr()) : nullptr; }

	template<typename T>
	[[nodiscard]] const T* try_as() const noexcept { return is<T>() ? static_cast<const T*>(this->raw_ptr()) : nullptr; }

	template<typename T>
	[[nodiscard]] T& as() {
		auto* p = try_as<T>();
		ASSERT(p != nullptr, "spaceless::any_of type mismatch", this->type_name(), reflect::qualified_name_of<T>());
		return *p;
	}

	template<typename T>
	[[nodiscard]] const T& as() const {
		auto* p = try_as<T>();
		ASSERT(p != nullptr, "spaceless::any_of type mismatch", this->type_name(), reflect::qualified_name_of<T>());
		return *p;
	}

	auto operator -> () noexcept {
		DASSERT(this->has_value(), "dereferencing empty any_of");
		return detail::make_proxy_holder<Spec, false>(this->raw_ptr(), &this->vtable_->methods);
	}

	auto operator -> () const noexcept {
		DASSERT(this->has_value(), "dereferencing empty any_of");
		return detail::make_proxy_holder<Spec, true>(this->raw_ptr(), &this->vtable_->methods);
	}

	operator any_ref<Spec> () noexcept {
		return this->has_value() ? any_ref<Spec>(this->raw_ptr(), &this->vtable_->methods) : any_ref<Spec>{};
	}

	operator any_ref<const Spec> () const noexcept {
		return this->has_value() ? any_ref<const Spec>(this->raw_ptr(), &this->vtable_->methods) : any_ref<const Spec>{};
	}
};

template<typename Spec, size_t SboSize = 32>
using any_of = basic_any_of<Spec, SboSize, true>;

template<typename Spec, size_t SboSize = 32>
using unique_any_of = basic_any_of<Spec, SboSize, false>;

}
