#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <format>
#include <meta>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "debug.hpp"
#include "io.hpp"
#include "serialize.hpp"

namespace spaceless {

namespace detail {

consteval std::string_view qualified_reflection_name(std::meta::info r) {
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
consteval std::string_view any_type_name() {
	using U = std::remove_cvref_t<T>;
	constexpr auto r = std::meta::dealias(^^U);
	if constexpr (std::is_class_v<U> || std::is_enum_v<U>) {
		if constexpr (!std::meta::annotations_of_with_type(r, ^^ser::type_id).empty())
			return std::meta::extract<ser::type_id>(std::meta::annotations_of_with_type(r, ^^ser::type_id)[0]).name;
	}
	return qualified_reflection_name(r);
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
	ser::status (*encode_binary)(const void* obj, io::writer_ref& w) = nullptr;
	ser::status (*encode_json)(const void* obj, io::writer_ref& w, ser::json_options opt) = nullptr;
	ser::status (*encode_text)(const void* obj, io::writer_ref& w, ser::text_options opt) = nullptr;
};

struct any_factory {
	std::string_view type_name;
	uint64_t type_hash = 0;
	size_t sbo_size = 0;
	const any_vtable* vtable = nullptr;
	ser::status (*decode_binary)(void* storage, size_t sbo_size, io::reader_ref& r, size_t max_alloc, int max_depth) = nullptr;
	ser::status (*decode_json)(void* storage, size_t sbo_size, io::reader_ref& r, ser::json_options opt) = nullptr;
};

bool register_any_factory(const any_factory& factory);
std::optional<any_factory> find_any_factory(uint64_t type_hash, size_t sbo_size) noexcept;
std::optional<any_factory> find_any_factory(std::string_view type_name, size_t sbo_size) noexcept;

template<typename T, size_t SboSize>
inline constexpr bool any_use_sbo_v = sizeof(T) <= SboSize
	&& alignof(T) <= alignof(std::max_align_t)
	&& std::is_nothrow_move_constructible_v<T>;

template<typename T, size_t SboSize, typename... Args>
T* any_construct(void* storage, Args&&... args) {
	if constexpr (any_use_sbo_v<T, SboSize>)
		return std::construct_at(reinterpret_cast<T*>(storage), std::forward<Args>(args)...);
	else {
		auto* p = new T(std::forward<Args>(args)...);
		*reinterpret_cast<T**>(storage) = p;
		return p;
	}
}

template<typename T, size_t SboSize>
const any_vtable* get_any_vtable() noexcept {
	static constexpr any_vtable vt{
		.type_name = any_type_name<T>(),
		.type_hash = any_type_hash<T>(),
		.destroy = [](void* s) noexcept {
			if constexpr (any_use_sbo_v<T, SboSize>)
				std::destroy_at(std::launder(reinterpret_cast<T*>(s)));
			else {
				auto** p = reinterpret_cast<T**>(s);
				delete *p;
				*p = nullptr;
			}
		},
		.move = [](void* dst, void* src) noexcept {
			if constexpr (any_use_sbo_v<T, SboSize>) {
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
		},
		.copy = []() -> void (*)(void*, const void*) {
			if constexpr (std::is_copy_constructible_v<T>) {
				return [](void* dst, const void* src) {
					if constexpr (any_use_sbo_v<T, SboSize>) {
						const auto* sp = std::launder(reinterpret_cast<const T*>(src));
						std::construct_at(reinterpret_cast<T*>(dst), *sp);
					}
					else {
						const auto* const* sp = reinterpret_cast<const T* const*>(src);
						*reinterpret_cast<T**>(dst) = new T(**sp);
					}
				};
			}
			else
				return nullptr;
		}(),
		.equals = []() -> bool (*)(const void*, const void*) {
			if constexpr (std::equality_comparable<T>) {
				return [](const void* a, const void* b) {
					return *static_cast<const T*>(a) == *static_cast<const T*>(b);
				};
			}
			else
				return nullptr;
		}(),
		.ptr = [](void* s) noexcept -> void* {
			if constexpr (any_use_sbo_v<T, SboSize>)
				return std::launder(reinterpret_cast<T*>(s));
			else
				return *reinterpret_cast<T**>(s);
		},
		.encode_binary = []() -> ser::status (*)(const void*, io::writer_ref&) {
			if constexpr (AnySerializable<T>) {
				return [](const void* obj, io::writer_ref& w) {
					ser::binary_encoder enc(w);
					return ser::serialize(enc, *static_cast<const T*>(obj));
				};
			}
			else
				return nullptr;
		}(),
		.encode_json = []() -> ser::status (*)(const void*, io::writer_ref&, ser::json_options) {
			if constexpr (AnySerializable<T>) {
				return [](const void* obj, io::writer_ref& w, ser::json_options opt) {
					ser::json_encoder enc(w, opt);
					return ser::serialize(enc, *static_cast<const T*>(obj));
				};
			}
			else
				return nullptr;
		}(),
		.encode_text = []() -> ser::status (*)(const void*, io::writer_ref&, ser::text_options) {
			if constexpr (AnySerializable<T>) {
				return [](const void* obj, io::writer_ref& w, ser::text_options opt) {
					ser::text_encoder enc(w, opt);
					return ser::serialize(enc, *static_cast<const T*>(obj));
				};
			}
			else
				return nullptr;
		}(),
	};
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
				.decode_binary = [](void* storage, size_t, io::reader_ref& r, size_t max_alloc, int max_depth) -> ser::status {
					ser::binary_decoder dec(r, max_alloc, max_depth);
					T val{};
					if (auto res = ser::deserialize(dec, val); !res) return res;
					any_construct<T, SboSize>(storage, std::move(val));
					return {};
				},
				.decode_json = [](void* storage, size_t, io::reader_ref& r, ser::json_options opt) -> ser::status {
					ser::json_decoder dec(r, opt);
					T val{};
					if (auto res = ser::deserialize(dec, val); !res) return res;
					if (auto res = dec.ensure_eof(); !res) return res;
					any_construct<T, SboSize>(storage, std::move(val));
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
class basic_any {
public:
	static constexpr size_t sbo_size = SboSize;
	static constexpr bool is_copyable = Copyable;

	basic_any() noexcept = default;

	~basic_any() { reset(); }

	basic_any(const basic_any& rhs) requires Copyable {
		if (rhs.vtable_) {
			rhs.vtable_->copy(storage_, rhs.storage_);
			vtable_ = rhs.vtable_;
		}
	}

	basic_any& operator = (const basic_any& rhs) requires Copyable {
		if (this != &rhs) {
			basic_any tmp(rhs);
			*this = std::move(tmp);
		}
		return *this;
	}

	basic_any(basic_any&& rhs) noexcept {
		if (rhs.vtable_) {
			rhs.vtable_->move(storage_, rhs.storage_);
			vtable_ = std::exchange(rhs.vtable_, nullptr);
		}
	}

	basic_any& operator = (basic_any&& rhs) noexcept {
		if (this != &rhs) {
			reset();
			if (rhs.vtable_) {
				rhs.vtable_->move(storage_, rhs.storage_);
				vtable_ = std::exchange(rhs.vtable_, nullptr);
			}
		}
		return *this;
	}

	template<typename T, typename U = std::decay_t<T>>
	requires (!std::same_as<U, basic_any> && (!Copyable || std::is_copy_constructible_v<U>))
	basic_any(T&& value) {
		emplace<U>(std::forward<T>(value));
	}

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
		reset();
		U* p = detail::any_construct<U, SboSize>(storage_, std::forward<Args>(args)...);
		vtable_ = detail::get_any_vtable<U, SboSize>();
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

	[[nodiscard]] std::string_view type_name() const noexcept {
		return vtable_ ? vtable_->type_name : std::string_view{};
	}

	[[nodiscard]] uint64_t type_hash() const noexcept {
		return vtable_ ? vtable_->type_hash : 0;
	}

	template<typename T>
	[[nodiscard]] bool is() const noexcept {
		using U = std::decay_t<T>;
		(void)&detail::any_registrar<U, SboSize>::registered;
		return vtable_ == detail::get_any_vtable<U, SboSize>();
	}

	template<typename T>
	[[nodiscard]] T* try_as() noexcept {
		return is<T>() ? static_cast<T*>(vtable_->ptr(storage_)) : nullptr;
	}

	template<typename T>
	[[nodiscard]] const T* try_as() const noexcept {
		return is<T>() ? static_cast<const T*>(vtable_->ptr(const_cast<std::byte*>(storage_))) : nullptr;
	}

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
	[[nodiscard]] T take() {
		T out = std::move(as<T>());
		reset();
		return out;
	}

	[[nodiscard]] bool operator == (const basic_any& rhs) const {
		if (vtable_ != rhs.vtable_) return false;
		if (!vtable_) return true;
		if (!vtable_->equals) return false;
		return vtable_->equals(
			vtable_->ptr(const_cast<std::byte*>(storage_)),
			rhs.vtable_->ptr(const_cast<std::byte*>(rhs.storage_)));
	}

	[[nodiscard]] const detail::any_vtable* vtable() const noexcept { return vtable_; }
	[[nodiscard]] const void* raw_ptr() const noexcept {
		return vtable_ ? vtable_->ptr(const_cast<std::byte*>(storage_)) : nullptr;
	}

private:
	friend struct ser::codec<basic_any<SboSize, Copyable>>;

	[[nodiscard]] void* raw_storage() noexcept { return storage_; }
	void adopt(const detail::any_vtable* vt) noexcept { vtable_ = vt; }

	alignas(std::max_align_t) std::byte storage_[SboSize < sizeof(void*) ? sizeof(void*) : SboSize]{};
	const detail::any_vtable* vtable_ = nullptr;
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

	template<io::ByteWriter W>
	static status serialize(binary_encoder<W>& enc, const A& a) {
		if (!a.has_value())
			return enc.write_bool(false);
		const auto* vt = a.vtable();
		if (!vt->encode_binary)
			return std::unexpected(errc::unknown_type);
		if (auto r = enc.write_bool(true); !r) return r;
		if (auto r = enc.write_int(vt->type_hash); !r) return r;
		io::buffer_writer tmp(64);
		io::writer_ref ref(tmp);
		if (auto r = vt->encode_binary(a.raw_ptr(), ref); !r) return r;
		return enc.write_bytes(tmp.data());
	}

	template<io::ByteReader R>
	static status deserialize(binary_decoder<R>& dec, A& a) {
		a.reset();
		bool has = false;
		if (auto r = dec.read_bool(has); !r) return r;
		if (!has) return {};
		uint64_t hash = 0;
		if (auto r = dec.read_int(hash); !r) return r;
		std::vector<std::byte> payload;
		if (auto r = dec.read_bytes(payload); !r) return r;
		auto f = spaceless::detail::find_any_factory(hash, SboSize);
		if (!f || !f->decode_binary)
			return std::unexpected(errc::unknown_type);
		if constexpr (Copyable)
			if (!f->vtable || !f->vtable->copy)
				return std::unexpected(errc::unknown_type);
		io::span_reader sr(payload);
		io::reader_ref ref(sr);
		if (auto r = f->decode_binary(a.raw_storage(), SboSize, ref, dec.remaining_alloc(), dec.remaining_depth()); !r) return r;
		if (sr.remaining() != 0) {
			f->vtable->destroy(a.raw_storage());
			return std::unexpected(errc::invalid_format);
		}
		a.adopt(f->vtable);
		return {};
	}

	template<io::ByteWriter W>
	static status serialize(json_encoder<W>& enc, const A& a) {
		if (!a.has_value())
			return enc.write_raw("null");
		const auto* vt = a.vtable();
		if (!vt->encode_json)
			return std::unexpected(errc::unknown_type);
		if (auto r = enc.write_raw("{\"$type\":"); !r) return r;
		if (auto r = enc.write_string(vt->type_name); !r) return r;
		if (auto r = enc.write_raw(",\"$value\":"); !r) return r;
		io::string_writer tmp(64);
		io::writer_ref ref(tmp);
		if (auto r = vt->encode_json(a.raw_ptr(), ref, enc.options()); !r) return r;
		if (auto r = enc.write_raw(tmp.str()); !r) return r;
		return enc.write_char('}');
	}

	template<io::ByteReader R>
	static status deserialize(json_decoder<R>& dec, A& a) {
		a.reset();
		std::optional<std::pair<std::string, std::string>> env;
		if (auto r = dec.read_any_envelope(env); !r) return r;
		if (!env) return {};
		auto f = spaceless::detail::find_any_factory(env->first, SboSize);
		if (!f || !f->decode_json)
			return std::unexpected(errc::unknown_type);
		if constexpr (Copyable)
			if (!f->vtable || !f->vtable->copy)
				return std::unexpected(errc::unknown_type);
		io::span_reader sr(env->second);
		io::reader_ref ref(sr);
		if (auto r = f->decode_json(a.raw_storage(), SboSize, ref, dec.options()); !r) return r;
		a.adopt(f->vtable);
		return {};
	}

	template<io::ByteWriter W>
	static status serialize(text_encoder<W>& enc, const A& a) {
		if (!a.has_value())
			return enc.write_raw("<empty>");
		const auto* vt = a.vtable();
		if (!vt->encode_text) {
			if (auto r = enc.write_raw("<"); !r) return r;
			if (auto r = enc.write_raw(vt->type_name); !r) return r;
			return enc.write_raw(">");
		}
		io::string_writer tmp(64);
		io::writer_ref ref(tmp);
		if (auto r = vt->encode_text(a.raw_ptr(), ref, enc.options()); !r) return r;
		return enc.write_raw(tmp.str());
	}
};

}
}

template<size_t SboSize, bool Copyable>
struct std::formatter<spaceless::basic_any<SboSize, Copyable>> : spaceless::ser::detail::pretty_formatter_base {
	template<class FmtContext>
	auto format(const spaceless::basic_any<SboSize, Copyable>& a, FmtContext& ctx) const {
		if (!a.has_value())
			return std::format_to(ctx.out(), "<empty>");
		const auto* vt = a.vtable();
		if (!vt->encode_text)
			return std::format_to(ctx.out(), "<{}>", vt->type_name);
		spaceless::ser::text_options opt{};
		opt.pretty = pretty;
		spaceless::ser::detail::out_iter_writer w(ctx.out());
		spaceless::io::writer_ref ref(w);
		(void)vt->encode_text(a.raw_ptr(), ref, opt);
		return std::move(w).out();
	}
};
