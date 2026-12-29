#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>

#include "any_of.hpp"
#include "debug.hpp"
#include "io.hpp"
#include "reflect.hpp"
#include "serialize.hpp"

namespace spaceless {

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

struct any_vtable : sbo_vtable_base {
	uint64_t type_hash = 0;
	bool (*equals)(const void* a, const void* b) = nullptr;
	ser::status (*encode)(const void* obj, ser::any_encoder& enc) = nullptr;
};

struct any_factory {
	std::string_view type_name;
	uint64_t type_hash = 0;
	size_t sbo_size = 0;
	const any_vtable* vtable = nullptr;
	ser::status (*decode)(void* storage, size_t sbo_size, ser::any_decoder& dec) = nullptr;
};

bool register_any_factory(const any_factory& factory);
std::optional<any_factory> find_any_factory(uint64_t type_hash, size_t sbo_size) noexcept;
std::optional<any_factory> find_any_factory(std::string_view type_name, size_t sbo_size) noexcept;

template<typename T, size_t SboSize>
const any_vtable* get_any_vtable() noexcept {
	static constexpr any_vtable vt = [] {
		any_vtable res{ make_sbo_vtable<T, SboSize>(any_type_name<T>()) };
		res.type_hash = any_type_hash<T>();
		if constexpr (std::equality_comparable<T>) {
			res.equals = [](const void* a, const void* b) {
				return *static_cast<const T*>(a) == *static_cast<const T*>(b);
			};
		}
		if constexpr (AnySerializable<T>) {
			res.encode = [](const void* obj, ser::any_encoder& enc) {
				return ser::serialize(enc, *static_cast<const T*>(obj));
			};
		}
		return res;
	}();
	return &vt;
}

template<typename T, size_t SboSize>
struct any_registrar {
	static inline const bool registered = [] {
		if constexpr (AnySerializable<T>) {
			any_factory f{
				.type_name = any_type_name<T>(),
				.type_hash = any_type_hash<T>(),
				.sbo_size = SboSize,
				.vtable = get_any_vtable<T, SboSize>(),
				.decode = [](void* storage, size_t, ser::any_decoder& dec) -> ser::status {
					T val{};
					if (auto res = ser::deserialize(dec, val); !res) return res;
					sbo_construct<T, SboSize>(storage, std::move(val));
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

template<size_t SboSize = 32, bool Copyable = true>
class basic_any : public detail::any_storage<detail::any_vtable, SboSize, Copyable> {
	using base_t = detail::any_storage<detail::any_vtable, SboSize, Copyable>;
	friend struct ser::codec<basic_any<SboSize, Copyable>>;

public:
	using base_t::base_t;

	template<typename T, typename U = std::decay_t<T>>
	requires (!std::same_as<U, basic_any> && (!Copyable || std::is_copy_constructible_v<U>))
	basic_any(T&& value) { emplace<U>(std::forward<T>(value)); }

	template<typename T, typename U = std::decay_t<T>>
	requires (!std::same_as<U, basic_any> && (!Copyable || std::is_copy_constructible_v<U>))
	basic_any& operator = (T&& value) {
		basic_any tmp(std::forward<T>(value));
		*this = std::move(tmp);
		return *this;
	}

	template<typename T, typename... Args>
	requires (!Copyable || std::is_copy_constructible_v<std::decay_t<T>>)
	std::decay_t<T>& emplace(Args&&... args) {
		using U = std::decay_t<T>;
		(void)&detail::any_registrar<U, SboSize>::registered;
		return this->template emplace_impl<U>(detail::get_any_vtable<U, SboSize>(), std::forward<Args>(args)...);
	}

	[[nodiscard]] uint64_t type_hash() const noexcept { return this->vtable_ ? this->vtable_->type_hash : 0; }

	template<typename T>
	[[nodiscard]] bool is() const noexcept {
		return this->vtable_ && this->vtable_->type_hash == detail::any_type_hash<std::decay_t<T>>();
	}

	template<typename T>
	[[nodiscard]] T* try_as() noexcept { return is<T>() ? static_cast<T*>(this->raw_ptr()) : nullptr; }

	template<typename T>
	[[nodiscard]] const T* try_as() const noexcept { return is<T>() ? static_cast<const T*>(this->raw_ptr()) : nullptr; }

	template<typename T>
	[[nodiscard]] T& as() {
		auto* p = try_as<T>();
		ASSERT(p != nullptr, "spaceless::any type mismatch", this->type_name(), detail::any_type_name<T>());
		return *p;
	}

	template<typename T>
	[[nodiscard]] const T& as() const {
		auto* p = try_as<T>();
		ASSERT(p != nullptr, "spaceless::any type mismatch", this->type_name(), detail::any_type_name<T>());
		return *p;
	}

	template<typename T>
	[[nodiscard]] T take() {
		T out = std::move(as<T>());
		this->reset();
		return out;
	}

	[[nodiscard]] bool operator == (const basic_any& rhs) const {
		if (this->vtable_ != rhs.vtable_) return false;
		if (!this->vtable_) return true;
		if (!this->vtable_->equals) return false;
		return this->vtable_->equals(this->raw_ptr(), rhs.raw_ptr());
	}
};

using any = basic_any<32, true>;
using unique_any = basic_any<32, false>;

template<typename T, size_t SboSize = 32>
inline void register_any_type() noexcept {
	(void)&detail::any_registrar<std::decay_t<T>, SboSize>::registered;
}

namespace ser {

template<size_t SboSize, bool Copyable>
struct codec<basic_any<SboSize, Copyable>> {
	using A = basic_any<SboSize, Copyable>;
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
	static status deserialize(Dec& dec, A& a) {
		a.reset();
		auto r = dec.read_any([&](std::string_view type_name, uint64_t type_hash, any_decoder& sub) -> status {
			auto f = !type_name.empty()
				? spaceless::detail::find_any_factory(type_name, SboSize)
				: spaceless::detail::find_any_factory(type_hash, SboSize);
			if (!f || !f->decode)
				return std::unexpected(errc::unknown_type);
			if constexpr (Copyable)
				if (!f->vtable || !f->vtable->copy)
					return std::unexpected(errc::unknown_type);
			if (auto dr = f->decode(a.raw_storage(), SboSize, sub); !dr) return dr;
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

template<size_t SboSize, bool Copyable>
struct std::formatter<spaceless::basic_any<SboSize, Copyable>> : spaceless::ser::detail::pretty_formatter_base {
	template<class FmtContext>
	auto format(const spaceless::basic_any<SboSize, Copyable>& a, FmtContext& ctx) const {
		spaceless::ser::text_options opt{};
		opt.pretty = pretty;
		spaceless::ser::detail::out_iter_writer w(ctx.out());
		spaceless::ser::text_encoder enc(w, opt);
		(void)spaceless::ser::serialize(enc, a);
		return std::move(w).out();
	}
};
