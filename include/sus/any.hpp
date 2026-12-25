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

class byte_writer_ref {
public:
	template<io::ByteWriter W>
	explicit byte_writer_ref(W& w) noexcept
		: obj_(&w)
		, write_fn_([](void* p, std::span<const std::byte> d) { return static_cast<W*>(p)->write(d); })
		, flush_fn_([](void* p) { return static_cast<W*>(p)->flush(); })
		, finish_fn_([](void* p) { return static_cast<W*>(p)->finish(); }) {}

	io::status write(std::span<const std::byte> data) { return write_fn_(obj_, data); }
	io::status flush() { return flush_fn_(obj_); }
	io::status finish() { return finish_fn_(obj_); }

private:
	void* obj_;
	io::status (*write_fn_)(void*, std::span<const std::byte>);
	io::status (*flush_fn_)(void*);
	io::status (*finish_fn_)(void*);
};

class byte_reader_ref {
public:
	template<io::ByteReader R>
	explicit byte_reader_ref(R& r) noexcept
		: obj_(&r)
		, read_fn_([](void* p, std::span<std::byte> b) { return static_cast<R*>(p)->read_exact(b); }) {}

	io::status read_exact(std::span<std::byte> buf) { return read_fn_(obj_, buf); }

private:
	void* obj_;
	io::status (*read_fn_)(void*, std::span<std::byte>);
};

template<typename T>
consteval std::string_view any_type_name() {
	using U = std::remove_cvref_t<T>;
	constexpr auto r = std::meta::dealias(^^U);
	if constexpr (std::meta::has_identifier(r))
		return std::meta::identifier_of(r);
	else
		return std::meta::display_string_of(r);
}

template<typename T>
consteval uint64_t any_type_hash() {
	return ser::detail::fnv1a_sv(14695981039346656037ull, any_type_name<T>());
}

template<typename T>
consteval bool is_any_serializable();

template<typename Tuple, size_t... Is>
consteval bool is_tuple_any_serializable(std::index_sequence<Is...>) {
	return (is_any_serializable<std::tuple_element_t<Is, Tuple>>() && ...);
}

template<typename... Ts>
consteval bool is_variant_any_serializable(std::variant<Ts...>*) {
	return (is_any_serializable<Ts>() && ...);
}

template<typename T>
consteval bool is_any_serializable() {
	using U = std::remove_cvref_t<T>;
	if constexpr (!std::default_initializable<U> || !std::move_constructible<U>)
		return false;
	else if constexpr (std::is_same_v<U, std::string_view> || std::is_pointer_v<U>)
		return false;
	else if constexpr (ser::detail::has_custom_codec<U>())
		return true;
	else if constexpr (std::is_same_v<U, bool> || std::is_arithmetic_v<U> || std::is_enum_v<U> || std::is_same_v<U, std::string> || ser::detail::ByteVector<U>)
		return true;
	else if constexpr (ser::detail::is_optional<U>::value)
		return is_any_serializable<typename U::value_type>();
	else if constexpr (ser::detail::is_variant<U>::value)
		return is_variant_any_serializable(static_cast<U*>(nullptr));
	else if constexpr (ser::detail::is_std_array<U>::value)
		return is_any_serializable<typename U::value_type>();
	else if constexpr (ser::detail::is_pair<U>::value || ser::detail::is_tuple<U>::value)
		return is_tuple_any_serializable<U>(std::make_index_sequence<std::tuple_size_v<U>>{});
	else if constexpr (ser::detail::MapLike<U>)
		return is_any_serializable<typename U::key_type>() && is_any_serializable<typename U::mapped_type>();
	else if constexpr (ser::detail::SetLike<U> || ser::detail::SequenceContainer<U>)
		return is_any_serializable<std::ranges::range_value_t<U>>();
	else if constexpr (ser::detail::ReflectedStruct<U>) {
		constexpr auto ctx = std::meta::access_context::unchecked();
		bool ok = true;
		template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^U, ctx))) {
			if constexpr (!ser::detail::is_field_skipped(m)) {
				using FT = std::remove_cvref_t<typename [:std::meta::type_of(m):]>;
				if constexpr (!is_any_serializable<FT>())
					ok = false;
			}
		}
		return ok;
	}
	else
		return false;
}

template<typename T>
concept AnySerializable = is_any_serializable<T>();

struct any_vtable {
	std::string_view type_name;
	uint64_t type_hash = 0;
	void (*destroy)(void* storage) noexcept = nullptr;
	void (*move)(void* dst, void* src) noexcept = nullptr;
	void (*copy)(void* dst, const void* src) = nullptr;
	bool (*equals)(const void* a, const void* b) = nullptr;
	void* (*ptr)(void* storage) noexcept = nullptr;
	ser::status (*encode_binary)(const void* obj, byte_writer_ref& w) = nullptr;
	ser::status (*encode_json)(const void* obj, byte_writer_ref& w, ser::json_options opt) = nullptr;
	ser::status (*encode_text)(const void* obj, byte_writer_ref& w, ser::text_options opt) = nullptr;
};

struct any_factory {
	std::string_view type_name;
	uint64_t type_hash = 0;
	size_t sbo_size = 0;
	const any_vtable* vtable = nullptr;
	ser::status (*decode_binary)(void* storage, size_t sbo_size, byte_reader_ref& r) = nullptr;
	ser::status (*decode_json)(void* storage, size_t sbo_size, byte_reader_ref& r, ser::json_options opt) = nullptr;
};

bool register_any_factory(const any_factory& factory);
std::optional<any_factory> find_any_factory(uint64_t type_hash, size_t sbo_size) noexcept;
std::optional<any_factory> find_any_factory(std::string_view type_name, size_t sbo_size) noexcept;

template<typename T, size_t SboSize>
inline constexpr bool any_use_sbo_v = sizeof(T) <= SboSize
	&& alignof(T) <= alignof(std::max_align_t)
	&& std::is_nothrow_move_constructible_v<T>;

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
		.encode_binary = []() -> ser::status (*)(const void*, byte_writer_ref&) {
			if constexpr (AnySerializable<T>) {
				return [](const void* obj, byte_writer_ref& w) {
					ser::binary_encoder enc(w);
					return ser::serialize(enc, *static_cast<const T*>(obj));
				};
			}
			else
				return nullptr;
		}(),
		.encode_json = []() -> ser::status (*)(const void*, byte_writer_ref&, ser::json_options) {
			if constexpr (AnySerializable<T>) {
				return [](const void* obj, byte_writer_ref& w, ser::json_options opt) {
					ser::json_encoder enc(w, opt);
					return ser::serialize(enc, *static_cast<const T*>(obj));
				};
			}
			else
				return nullptr;
		}(),
		.encode_text = []() -> ser::status (*)(const void*, byte_writer_ref&, ser::text_options) {
			if constexpr (AnySerializable<T>) {
				return [](const void* obj, byte_writer_ref& w, ser::text_options opt) {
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
				.decode_binary = [](void* storage, size_t, byte_reader_ref& r) -> ser::status {
					ser::binary_decoder dec(r);
					T val{};
					if (auto res = ser::deserialize(dec, val); !res) return res;
					if constexpr (any_use_sbo_v<T, SboSize>)
						std::construct_at(reinterpret_cast<T*>(storage), std::move(val));
					else
						*reinterpret_cast<T**>(storage) = new T(std::move(val));
					return {};
				},
				.decode_json = [](void* storage, size_t, byte_reader_ref& r, ser::json_options opt) -> ser::status {
					ser::json_decoder dec(r, opt);
					T val{};
					if (auto res = ser::deserialize(dec, val); !res) return res;
					if constexpr (any_use_sbo_v<T, SboSize>)
						std::construct_at(reinterpret_cast<T*>(storage), std::move(val));
					else
						*reinterpret_cast<T**>(storage) = new T(std::move(val));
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
		emplace<U>(std::forward<T>(value));
		return *this;
	}

	template<typename T, typename... Args>
	requires (!Copyable || std::is_copy_constructible_v<std::decay_t<T>>)
	std::decay_t<T>& emplace(Args&&... args) {
		using U = std::decay_t<T>;
		(void)&detail::any_registrar<U, SboSize>::registered;
		reset();
		if constexpr (detail::any_use_sbo_v<U, SboSize>) {
			U* p = std::construct_at(reinterpret_cast<U*>(storage_), std::forward<Args>(args)...);
			vtable_ = detail::get_any_vtable<U, SboSize>();
			return *p;
		}
		else {
			auto* p = new U(std::forward<Args>(args)...);
			*reinterpret_cast<U**>(storage_) = p;
			vtable_ = detail::get_any_vtable<U, SboSize>();
			return *p;
		}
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
	[[nodiscard]] void* raw_storage() noexcept { return storage_; }
	[[nodiscard]] const void* raw_ptr() const noexcept {
		return vtable_ ? vtable_->ptr(const_cast<std::byte*>(storage_)) : nullptr;
	}
	void adopt(const detail::any_vtable* vt) noexcept { vtable_ = vt; }

private:
	alignas(std::max_align_t) std::byte storage_[SboSize < sizeof(void*) ? sizeof(void*) : SboSize]{};
	const detail::any_vtable* vtable_ = nullptr;
};

using any = basic_any<32, true>;
using unique_any = basic_any<32, false>;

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
		spaceless::detail::byte_writer_ref ref(tmp);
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
		spaceless::detail::byte_reader_ref ref(sr);
		if (auto r = f->decode_binary(a.raw_storage(), SboSize, ref); !r) return r;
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
		spaceless::detail::byte_writer_ref ref(tmp);
		if (auto r = vt->encode_json(a.raw_ptr(), ref, {}); !r) return r;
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
		spaceless::detail::byte_reader_ref ref(sr);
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
		spaceless::detail::byte_writer_ref ref(tmp);
		if (auto r = vt->encode_text(a.raw_ptr(), ref, {}); !r) return r;
		return enc.write_raw(tmp.str());
	}
};

}
}

template<size_t SboSize, bool Copyable>
struct std::formatter<spaceless::basic_any<SboSize, Copyable>> {
	bool pretty = false;

	template<class ParseContext>
	[[nodiscard]] constexpr auto parse(ParseContext& ctx) {
		auto it = ctx.begin();
		if (it != ctx.end() && *it == 'p') {
			pretty = true;
			++it;
		}
		if (it != ctx.end() && *it != '}')
			throw std::format_error("Invalid format specifier for spaceless::any");
		return it;
	}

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
		spaceless::detail::byte_writer_ref ref(w);
		(void)vt->encode_text(a.raw_ptr(), ref, opt);
		return std::move(w).out();
	}
};
