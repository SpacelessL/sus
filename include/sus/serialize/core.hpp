#pragma once

#include <array>
#include <bit>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <limits>
#include <meta>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "../core/enum.hpp"
#include "../io/io.hpp"
#include "../core/reflect.hpp"

namespace spaceless::ser {

enum class errc : uint8_t {
	eof = 1,
	invalid_format,
	type_mismatch,
	missing_field,
	unknown_field,
	unknown_type,
	limit_exceeded,
	schema_mismatch,
	io_error,
};

struct error {
	errc code{};
	size_t offset = 0;
	std::string message;
};

using status = std::expected<void, errc>;

template<typename T = void>
using result = std::expected<T, error>;

struct skip_t {};
inline constexpr skip_t skip{};

struct omittable_t {};
inline constexpr omittable_t omittable{};

struct serializable_t {};
inline constexpr serializable_t serializable{};

struct formattable_t {};
inline constexpr formattable_t formattable{};

struct rename {
	const char* name;
	consteval rename(std::string_view s) : name(std::define_static_string(s)) {}
};

struct type_id {
	const char* name;
	consteval type_id(std::string_view s) : name(std::define_static_string(s)) {}
};

template<typename T>
struct codec;

template<>
struct codec<std::filesystem::path> {
	using wire_type = std::string;
	static wire_type to_wire(const std::filesystem::path& p) { return p.string(); }
	static std::filesystem::path from_wire(const wire_type& s) { return std::filesystem::path(s); }
};

template<typename Rep, typename Period>
struct codec<std::chrono::duration<Rep, Period>> {
	using wire_type = Rep;
	static wire_type to_wire(const std::chrono::duration<Rep, Period>& d) noexcept { return d.count(); }
	static std::chrono::duration<Rep, Period> from_wire(const wire_type& r) noexcept { return std::chrono::duration<Rep, Period>(r); }
};

template<typename T>
struct field_info {
	using type = T;
	std::string_view name;
	size_t index = 0;
	bool is_omittable = false;
};

namespace detail {

template<typename T>
struct is_optional : std::bool_constant<reflect::is_specialization_of<T, ^^std::optional>()> {};

template<typename T>
struct is_variant : std::bool_constant<reflect::is_specialization_of<T, ^^std::variant>()> {};

template<typename T>
struct is_std_array : std::bool_constant<reflect::is_specialization_of<T, ^^std::array>()> {};

template<typename T>
struct is_pair : std::bool_constant<reflect::is_specialization_of<T, ^^std::pair>()> {};

template<typename T>
struct is_tuple : std::bool_constant<reflect::is_specialization_of<T, ^^std::tuple>()> {};

template<typename T>
concept StringLike = std::same_as<std::remove_cvref_t<T>, std::string>
	|| std::same_as<std::remove_cvref_t<T>, std::string_view>;

template<typename T>
concept ByteVector = std::same_as<std::remove_cvref_t<T>, std::vector<std::byte>>;

template<typename T>
concept MapLike = std::ranges::range<T>
	&& requires { typename T::key_type; typename T::mapped_type; }
	&& !StringLike<T>;

template<typename T>
concept SetLike = std::ranges::range<T>
	&& requires { typename T::key_type; }
	&& !MapLike<T> && !StringLike<T>;

template<typename T>
concept SequenceContainer = std::ranges::range<T>
	&& !StringLike<T> && !ByteVector<T> && !MapLike<T> && !SetLike<T>
	&& !is_std_array<std::remove_cvref_t<T>>::value;

template<typename T>
concept BuiltinType = std::is_same_v<std::remove_cvref_t<T>, bool>
	|| std::is_arithmetic_v<std::remove_cvref_t<T>>
	|| std::is_enum_v<std::remove_cvref_t<T>>
	|| StringLike<T>
	|| ByteVector<T>
	|| is_optional<std::remove_cvref_t<T>>::value
	|| is_variant<std::remove_cvref_t<T>>::value
	|| is_std_array<std::remove_cvref_t<T>>::value
	|| is_pair<std::remove_cvref_t<T>>::value
	|| is_tuple<std::remove_cvref_t<T>>::value
	|| MapLike<T>
	|| SetLike<T>
	|| SequenceContainer<T>;

template<typename T, typename Ann>
consteval bool has_type_annotation() {
	return reflect::has_annotation<T, Ann>();
}

template<typename T>
consteval bool has_serializable_annotation() {
	return reflect::has_annotation<T, serializable_t>();
}

template<typename T>
concept ReflectedStruct = std::is_class_v<std::remove_cvref_t<T>>
	&& !BuiltinType<std::remove_cvref_t<T>>
	&& (std::is_aggregate_v<std::remove_cvref_t<T>> || has_serializable_annotation<std::remove_cvref_t<T>>());

template<typename T>
consteval bool has_custom_codec() {
	return requires { sizeof(codec<T>); };
}

template<typename T>
consteval bool has_member_ser_or_deser() {
	return reflect::has_member_named<T>("serialize") || reflect::has_member_named<T>("deserialize");
}

template<typename Enc, typename T>
concept HasCodecSerialize = requires(Enc& enc, const T& v) {
	{ codec<T>::serialize(enc, v) } -> std::same_as<status>;
};

template<typename Dec, typename T>
concept HasCodecDeserialize = requires(Dec& dec, T& v) {
	{ codec<T>::deserialize(dec, v) } -> std::same_as<status>;
};

template<typename T>
concept HasCodecToWire = requires(const T& v) {
	codec<T>::to_wire(v);
};

template<typename T>
struct codec_wire_type {
	using raw = std::remove_cvref_t<decltype(codec<T>::to_wire(std::declval<const T&>()))>;
	static consteval auto resolve() {
		if constexpr (requires { typename raw::value_type; raw{}.error(); })
			return std::type_identity<typename raw::value_type>{};
		else
			return std::type_identity<raw>{};
	}
	using type = typename decltype(resolve())::type;
};

template<typename T>
using codec_wire_type_t = typename codec_wire_type<T>::type;

template<typename T>
concept HasCodecFromWire = requires {
	typename codec<T>::wire_type;
} && requires(const typename codec<T>::wire_type& w) {
	codec<T>::from_wire(w);
};

template<typename Enc, typename T>
concept HasMemberSerialize = requires(Enc& enc, const T& v) {
	{ v.serialize(enc) } -> std::same_as<status>;
};

template<typename Dec, typename T>
concept HasMemberDeserialize = requires(Dec& dec, T& v) {
	{ v.deserialize(dec) } -> std::same_as<status>;
};

consteval bool is_field_skipped(std::meta::info m) {
	return reflect::has_annotation<skip_t>(m);
}

consteval bool is_field_omittable(std::meta::info m) {
	return reflect::has_annotation<omittable_t>(m);
}

consteval std::string_view field_name(std::meta::info m) {
	if (auto a = reflect::annotation<rename>(m); a)
		return a->name;
	return std::meta::identifier_of(m);
}

template<typename T>
consteval void collect_reflected_members(std::vector<std::meta::info>& out) {
	reflect::for_each_field<T>([&]<std::meta::info M>() {
		if constexpr (!is_field_skipped(M))
			out.push_back(M);
	});
}

template<typename T>
consteval auto reflected_members() {
	std::vector<std::meta::info> out;
	collect_reflected_members<T>(out);
	return out;
}

template<typename T>
consteval bool check_unique_field_names() {
	auto ms = reflected_members<T>();
	for (size_t i = 0; i < ms.size(); ++i)
		for (size_t j = i + 1; j < ms.size(); ++j)
			if (field_name(ms[i]) == field_name(ms[j]))
				return false;
	return true;
}

inline constexpr errc from_io_errc(io::errc e) noexcept {
	switch (e) {
	case io::errc::eof: return errc::eof;
	default: return errc::io_error;
	}
}

template<size_t N, typename Fn>
constexpr void dispatch_index(size_t idx, Fn&& fn) {
	[&]<size_t... Is>(std::index_sequence<Is...>) {
		((Is == idx ? (fn(std::integral_constant<size_t, Is>{}), true) : false) || ...);
	}(std::make_index_sequence<N>{});
}

template<typename Enc>
status write_indent(Enc& enc, int depth, int indent) {
	if (auto r = enc.write_char('\n'); !r) return r;
	int spaces = depth * indent;
	static constexpr std::string_view kSpaces = "                                ";
	while (spaces > 0) {
		int n = spaces > 32 ? 32 : spaces;
		if (auto r = enc.write_raw(kSpaces.substr(0, static_cast<size_t>(n))); !r) return r;
		spaces -= n;
	}
	return {};
}

template<typename T, bool RequireDeserializable>
consteval bool is_serializable();

template<typename Tuple, bool RequireDeserializable, size_t... Is>
consteval bool is_tuple_serializable(std::index_sequence<Is...>) {
	return (is_serializable<std::tuple_element_t<Is, Tuple>, RequireDeserializable>() && ...);
}

template<bool RequireDeserializable, typename... Ts>
consteval bool is_variant_serializable(std::variant<Ts...>*) {
	return (is_serializable<Ts, RequireDeserializable>() && ...);
}

template<typename T, bool RequireDeserializable>
consteval bool is_serializable() {
	using U = std::remove_cvref_t<T>;
	if constexpr (RequireDeserializable && (!std::default_initializable<U> || !std::move_constructible<U> || std::is_same_v<U, std::string_view>))
		return false;
	else if constexpr (std::is_pointer_v<U>)
		return false;
	else if constexpr (has_custom_codec<U>())
		return true;
	else if constexpr (std::is_same_v<U, bool> || std::is_arithmetic_v<U> || std::is_enum_v<U> || StringLike<U> || ByteVector<U>)
		return true;
	else if constexpr (is_optional<U>::value)
		return is_serializable<typename U::value_type, RequireDeserializable>();
	else if constexpr (is_variant<U>::value)
		return is_variant_serializable<RequireDeserializable>(static_cast<U*>(nullptr));
	else if constexpr (is_std_array<U>::value)
		return is_serializable<typename U::value_type, RequireDeserializable>();
	else if constexpr (is_pair<U>::value || is_tuple<U>::value)
		return is_tuple_serializable<U, RequireDeserializable>(std::make_index_sequence<std::tuple_size_v<U>>{});
	else if constexpr (MapLike<U>)
		return is_serializable<typename U::key_type, RequireDeserializable>() && is_serializable<typename U::mapped_type, RequireDeserializable>();
	else if constexpr (SetLike<U> || SequenceContainer<U>)
		return is_serializable<std::ranges::range_value_t<U>, RequireDeserializable>();
	else if constexpr (ReflectedStruct<U>) {
		if constexpr (reflect::has_virtual_base<U>())
			return false;
		else {
			bool ok = true;
			reflect::for_each_field<U>([&]<std::meta::info M>() {
				if constexpr (!is_field_skipped(M)) {
					using RawFT = reflect::member_type_t<M>;
					if constexpr (std::meta::is_bit_field(M) || (RequireDeserializable && (std::is_reference_v<RawFT> || std::is_const_v<RawFT>)))
						ok = false;
					else {
						using FT = std::remove_cvref_t<RawFT>;
						if constexpr (!is_serializable<FT, RequireDeserializable>())
							ok = false;
					}
				}
			});
			return ok;
		}
	}
	else
		return false;
}

}

template<typename T>
[[nodiscard]] consteval size_t field_count() {
	using U = std::remove_cvref_t<T>;
	return detail::reflected_members<U>().size();
}

template<typename T>
[[nodiscard]] consteval std::string_view type_name_of() {
	return reflect::identifier_or_empty<T>();
}

namespace detail {

template<typename T, typename Fn>
constexpr void for_each_field_impl(T&& obj, size_t& idx, Fn&& fn) {
	reflect::for_each_member(std::forward<T>(obj), [&]<std::meta::info M>(auto&& member) {
		if constexpr (!is_field_skipped(M)) {
			static_assert(!std::meta::is_bit_field(M), "Bit-field members cannot be serialized automatically");
			using RawFT = reflect::member_type_t<M>;
			static_assert(!std::is_reference_v<RawFT>, "Reference members cannot be serialized automatically");
			using FT = std::remove_cvref_t<RawFT>;
			field_info<FT> cur{
				.name = field_name(M),
				.index = idx++,
				.is_omittable = is_field_omittable(M),
			};
			fn(cur, std::forward<decltype(member)>(member));
		}
	});
}

template<typename T, typename Fn>
constexpr void for_each_field_type_impl(size_t& idx, Fn&& fn) {
	reflect::for_each_field<T>([&]<std::meta::info M>() {
		if constexpr (!is_field_skipped(M)) {
			static_assert(!std::meta::is_bit_field(M), "Bit-field members cannot be serialized automatically");
			using RawFT = reflect::member_type_t<M>;
			static_assert(!std::is_reference_v<RawFT>, "Reference members cannot be serialized automatically");
			using FT = std::remove_cvref_t<RawFT>;
			field_info<FT> info{
				.name = field_name(M),
				.index = idx++,
				.is_omittable = is_field_omittable(M),
			};
			fn(info);
		}
	});
}

}

template<typename T, typename Fn>
constexpr void for_each_field(T&& obj, Fn&& fn) {
	using U = std::remove_cvref_t<T>;
	static_assert(detail::ReflectedStruct<U>, "Type is not a reflected struct");
	static_assert(detail::check_unique_field_names<U>(), "Duplicate serialized field name");
	size_t idx = 0;
	detail::for_each_field_impl(std::forward<T>(obj), idx, fn);
}

template<typename T, typename Fn>
constexpr void for_each_field_type(Fn&& fn) {
	using U = std::remove_cvref_t<T>;
	static_assert(detail::ReflectedStruct<U>, "Type is not a reflected struct");
	static_assert(detail::check_unique_field_names<U>(), "Duplicate serialized field name");
	size_t idx = 0;
	detail::for_each_field_type_impl<U>(idx, fn);
}

template<typename T>
[[nodiscard]] consteval bool is_bitwise_serializable() {
	if constexpr (std::is_reference_v<T> || std::is_volatile_v<T>)
		return false;
	using U = std::remove_cv_t<T>;
	if constexpr (std::endian::native != std::endian::little)
		return false;
	else if constexpr (detail::has_custom_codec<U>() || detail::has_member_ser_or_deser<U>())
		return false;
	else if constexpr (std::is_same_v<U, bool>)
		return false;
	else if constexpr (std::is_integral_v<U>)
		return true;
	else if constexpr (std::is_floating_point_v<U>)
		return std::numeric_limits<U>::is_iec559 && (sizeof(U) == 4 || sizeof(U) == 8);
	else if constexpr (std::is_scoped_enum_v<U>)
		return !std::is_same_v<std::underlying_type_t<U>, bool>;
	else if constexpr (detail::is_std_array<U>::value) {
		using E = typename U::value_type;
		return std::tuple_size_v<U> > 0 && is_bitwise_serializable<E>() && sizeof(U) == sizeof(E) * std::tuple_size_v<U>;
	}
	else if constexpr (detail::ReflectedStruct<U> && std::is_trivially_copyable_v<U>) {
		constexpr auto r = std::meta::dealias(^^U);
		constexpr auto ctx = std::meta::access_context::unchecked();
		if constexpr (!std::meta::bases_of(r, ctx).empty())
			return false;
		size_t total = 0;
		bool ok = true;
		template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(r, ctx))) {
			if constexpr (detail::is_field_skipped(m) || std::meta::is_bit_field(m))
				ok = false;
			else {
				using RawFT = reflect::member_type_t<m>;
				if constexpr (std::is_reference_v<RawFT> || std::is_const_v<RawFT> || std::is_volatile_v<RawFT>)
					ok = false;
				else if constexpr (!is_bitwise_serializable<RawFT>())
					ok = false;
				else {
					if (std::meta::offset_of(m).bytes != static_cast<std::ptrdiff_t>(total))
						ok = false;
					total += sizeof(RawFT);
				}
			}
		}
		return ok && total == sizeof(U);
	}
	else
		return false;
}

inline constexpr struct serialize_fn {
	template<typename Enc, typename T>
	[[nodiscard]] constexpr status operator () (Enc& enc, const T& value) const;
} serialize{};

inline constexpr struct deserialize_fn {
	template<typename Dec, typename T>
	[[nodiscard]] constexpr status operator () (Dec& dec, T& value) const;
} deserialize{};

template<typename Enc, typename T>
[[nodiscard]] constexpr status default_serialize(Enc& enc, const T& value) {
	using U = std::remove_cvref_t<T>;
	static_assert(!std::is_pointer_v<U>, "Raw pointers cannot be serialized automatically");
	if constexpr (std::is_same_v<U, bool>)
		return enc.write_bool(value);
	else if constexpr (std::is_integral_v<U>)
		return enc.write_int(value);
	else if constexpr (std::is_floating_point_v<U>)
		return enc.write_float(value);
	else if constexpr (std::is_enum_v<U>)
		return enc.write_enum(value);
	else if constexpr (detail::StringLike<U>)
		return enc.write_string(value);
	else if constexpr (detail::ByteVector<U>)
		return enc.write_bytes(value);
	else if constexpr (detail::is_optional<U>::value)
		return enc.write_optional(value);
	else if constexpr (detail::is_variant<U>::value)
		return enc.write_variant(value);
	else if constexpr (detail::is_std_array<U>::value)
		return enc.write_fixed_array(value);
	else if constexpr (detail::is_pair<U>::value || detail::is_tuple<U>::value)
		return enc.write_tuple(value);
	else if constexpr (detail::MapLike<U>)
		return enc.write_map(value);
	else if constexpr (detail::SetLike<U> || detail::SequenceContainer<U>)
		return enc.write_sequence(value);
	else if constexpr (detail::ReflectedStruct<U>)
		return enc.write_struct(value);
	else
		static_assert(false, std::meta::display_string_of(std::meta::dealias(^^U)));
}

template<typename Dec, typename T>
[[nodiscard]] constexpr status default_deserialize(Dec& dec, T& value) {
	using U = std::remove_cvref_t<T>;
	static_assert(!std::is_pointer_v<U>, "Raw pointers cannot be deserialized automatically");
	static_assert(!std::is_same_v<U, std::string_view>, "Cannot deserialize into non-owning std::string_view");
	if constexpr (std::is_same_v<U, bool>)
		return dec.read_bool(value);
	else if constexpr (std::is_integral_v<U>)
		return dec.read_int(value);
	else if constexpr (std::is_floating_point_v<U>)
		return dec.read_float(value);
	else if constexpr (std::is_enum_v<U>)
		return dec.read_enum(value);
	else if constexpr (std::is_same_v<U, std::string>)
		return dec.read_string(value);
	else if constexpr (detail::ByteVector<U>)
		return dec.read_bytes(value);
	else if constexpr (detail::is_optional<U>::value)
		return dec.read_optional(value);
	else if constexpr (detail::is_variant<U>::value)
		return dec.read_variant(value);
	else if constexpr (detail::is_std_array<U>::value)
		return dec.read_fixed_array(value);
	else if constexpr (detail::is_pair<U>::value || detail::is_tuple<U>::value)
		return dec.read_tuple(value);
	else if constexpr (detail::MapLike<U>)
		return dec.read_map(value);
	else if constexpr (detail::SetLike<U>)
		return dec.read_set(value);
	else if constexpr (detail::SequenceContainer<U>)
		return dec.read_sequence(value);
	else if constexpr (detail::ReflectedStruct<U>)
		return dec.read_struct(value);
	else
		static_assert(false, std::meta::display_string_of(std::meta::dealias(^^U)));
}

template<typename Enc, typename T>
constexpr status serialize_fn::operator () (Enc& enc, const T& value) const {
	using U = std::remove_cvref_t<T>;
	if constexpr (detail::HasCodecToWire<U>) {
		auto wire = codec<U>::to_wire(value);
		if constexpr (requires { wire.has_value(); wire.error(); }) {
			if (!wire) return std::unexpected(wire.error());
			return (*this)(enc, *wire);
		}
		else
			return (*this)(enc, wire);
	}
	else if constexpr (detail::HasCodecSerialize<Enc, U>)
		return codec<U>::serialize(enc, value);
	else if constexpr (detail::HasMemberSerialize<Enc, U>)
		return value.serialize(enc);
	else
		return default_serialize(enc, value);
}

template<typename Dec, typename T>
constexpr status deserialize_fn::operator () (Dec& dec, T& value) const {
	using U = std::remove_cvref_t<T>;
	if constexpr (detail::HasCodecFromWire<U>) {
		typename codec<U>::wire_type wire{};
		if (auto r = (*this)(dec, wire); !r) return r;
		auto res = codec<U>::from_wire(wire);
		if constexpr (requires { res.has_value(); res.error(); }) {
			if (!res) return std::unexpected(res.error());
			value = std::move(*res);
		}
		else
			value = std::move(res);
		return {};
	}
	else if constexpr (detail::HasCodecDeserialize<Dec, U>)
		return codec<U>::deserialize(dec, value);
	else if constexpr (detail::HasMemberDeserialize<Dec, U>)
		return value.deserialize(dec);
	else
		return default_deserialize(dec, value);
}

class any_encoder;
class any_decoder;

namespace detail {

using any_enc_cb_t = status (*)(void*, any_encoder&);
using any_enc_idx_cb_t = status (*)(void*, size_t, any_encoder&);
using any_dec_cb_t = status (*)(void*, any_decoder&);
using any_dec_idx_cb_t = status (*)(void*, size_t, any_decoder&);
using any_dec_str_cb_t = status (*)(void*, std::string_view, any_decoder&);
using any_dec_factory_cb_t = status (*)(void*, std::string_view, uint64_t, any_decoder&);

struct any_encoder_vtable {
	status (*write_bool)(void*, bool);
	status (*write_signed)(void*, int64_t, uint8_t);
	status (*write_unsigned)(void*, uint64_t, uint8_t);
	status (*write_f32)(void*, float);
	status (*write_f64)(void*, double);
	status (*write_enum)(void*, std::string_view, int64_t, uint64_t, uint8_t, bool, bool);
	status (*write_string)(void*, std::string_view);
	status (*write_bytes)(void*, std::span<const std::byte>);
	status (*write_optional)(void*, bool, void*, any_enc_cb_t);
	status (*write_variant)(void*, size_t, bool, void*, any_enc_cb_t);
	status (*write_fixed_array)(void*, size_t, void*, any_enc_idx_cb_t);
	status (*write_tuple)(void*, size_t, void*, any_enc_idx_cb_t);
	status (*write_sequence)(void*, size_t, void*, any_enc_cb_t);
	status (*write_map)(void*, size_t, bool, void*, any_enc_cb_t, any_enc_cb_t);
	status (*write_struct)(void*, std::string_view, std::span<const std::string_view>, void*, any_enc_idx_cb_t);
	status (*write_any)(void*, bool, std::string_view, uint64_t, bool, void*, any_enc_cb_t);
};

struct any_decoder_vtable {
	status (*read_bool)(void*, bool&);
	status (*read_signed)(void*, int64_t&, uint8_t);
	status (*read_unsigned)(void*, uint64_t&, uint8_t);
	status (*read_f32)(void*, float&);
	status (*read_f64)(void*, double&);
	status (*read_enum)(void*, std::string&, bool&, int64_t&, uint64_t&, uint8_t, bool, bool);
	status (*read_string)(void*, std::string&);
	status (*read_bytes)(void*, std::vector<std::byte>&);
	status (*read_optional)(void*, bool&, void*, any_dec_cb_t);
	status (*read_variant)(void*, size_t, void*, any_dec_idx_cb_t);
	status (*read_fixed_array)(void*, size_t, void*, any_dec_idx_cb_t);
	status (*read_tuple)(void*, size_t, void*, any_dec_idx_cb_t);
	status (*read_sequence)(void*, size_t, void*, any_dec_cb_t);
	status (*read_map)(void*, bool, size_t, void*, any_dec_str_cb_t, any_dec_cb_t, any_dec_cb_t);
	status (*read_struct)(void*, std::span<const std::string_view>, std::span<const bool>, void*, any_dec_idx_cb_t);
	status (*read_any)(void*, void*, any_dec_factory_cb_t);
};

template<typename T>
consteval auto struct_field_names() {
	constexpr size_t N = field_count<T>();
	std::array<std::string_view, N> out{};
	for_each_field_type<T>([&](auto info) {
		out[info.index] = info.name;
	});
	return out;
}

template<typename T>
consteval auto struct_field_optional_flags() {
	constexpr size_t N = field_count<T>();
	std::array<bool, N> out{};
	for_each_field_type<T>([&](auto info) {
		using FT = typename decltype(info)::type;
		out[info.index] = info.is_omittable || is_optional<FT>::value;
	});
	return out;
}

}

class any_encoder {
public:
	template<typename Enc>
	requires (!std::same_as<std::remove_cvref_t<Enc>, any_encoder>)
	explicit any_encoder(Enc& enc) noexcept : ctx_(&enc), vt_(vtable_for<Enc>()) {}

	[[nodiscard]] status write_bool(bool v) { return vt_->write_bool(ctx_, v); }

	template<std::integral T>
	[[nodiscard]] status write_int(T v) {
		if constexpr (std::is_signed_v<T>)
			return vt_->write_signed(ctx_, static_cast<int64_t>(v), static_cast<uint8_t>(sizeof(T)));
		else
			return vt_->write_unsigned(ctx_, static_cast<uint64_t>(v), static_cast<uint8_t>(sizeof(T)));
	}

	template<std::floating_point T>
	[[nodiscard]] status write_float(T v) {
		if constexpr (sizeof(T) == 4)
			return vt_->write_f32(ctx_, static_cast<float>(v));
		else
			return vt_->write_f64(ctx_, static_cast<double>(v));
	}

	template<Enum E>
	[[nodiscard]] status write_enum(E v) {
		using U = std::underlying_type_t<E>;
		std::string name;
		if constexpr (BitFlags<E>)
			name = enum_flags_name(v);
		else
			name = std::string(enum_name(v));
		constexpr bool is_bool = std::is_same_v<U, bool>;
		constexpr bool is_signed = !is_bool && std::is_signed_v<U>;
		int64_t sv = is_signed ? static_cast<int64_t>(std::to_underlying(v)) : 0;
		uint64_t uv = is_signed ? 0 : static_cast<uint64_t>(std::to_underlying(v));
		return vt_->write_enum(ctx_, name, sv, uv, static_cast<uint8_t>(sizeof(U)), is_signed, is_bool);
	}

	[[nodiscard]] status write_string(std::string_view sv) { return vt_->write_string(ctx_, sv); }

	[[nodiscard]] status write_bytes(const std::vector<std::byte>& v) { return vt_->write_bytes(ctx_, v); }
	[[nodiscard]] status write_bytes(std::span<const std::byte> v) { return vt_->write_bytes(ctx_, v); }

	template<typename T>
	[[nodiscard]] status write_optional(const std::optional<T>& opt) {
		return vt_->write_optional(ctx_, opt.has_value(), const_cast<std::optional<T>*>(&opt),
			[](void* p, any_encoder& e) -> status {
				return serialize(e, **static_cast<const std::optional<T>*>(p));
			});
	}

	template<typename... Ts>
	[[nodiscard]] status write_variant(const std::variant<Ts...>& var) {
		return vt_->write_variant(ctx_, var.index(), var.valueless_by_exception(), const_cast<std::variant<Ts...>*>(&var),
			[](void* p, any_encoder& e) -> status {
				return std::visit([&](const auto& alt) { return serialize(e, alt); }, *static_cast<const std::variant<Ts...>*>(p));
			});
	}

	template<typename T, size_t N>
	[[nodiscard]] status write_fixed_array(const std::array<T, N>& arr) {
		return vt_->write_fixed_array(ctx_, N, const_cast<std::array<T, N>*>(&arr),
			[](void* p, size_t i, any_encoder& e) -> status {
				return serialize(e, (*static_cast<const std::array<T, N>*>(p))[i]);
			});
	}

	template<typename Tuple>
	[[nodiscard]] status write_tuple(const Tuple& t) {
		return vt_->write_tuple(ctx_, std::tuple_size_v<Tuple>, const_cast<Tuple*>(&t),
			[](void* p, size_t i, any_encoder& e) -> status {
				status res;
				detail::dispatch_index<std::tuple_size_v<Tuple>>(i, [&](auto I) {
					res = serialize(e, std::get<I.value>(*static_cast<const Tuple*>(p)));
				});
				return res;
			});
	}

	template<typename Seq>
	[[nodiscard]] status write_sequence(const Seq& seq) {
		auto it = std::ranges::begin(seq);
		auto cb = [&](any_encoder& e) -> status {
			status r = serialize(e, *it);
			++it;
			return r;
		};
		return vt_->write_sequence(ctx_, std::ranges::size(seq), &cb,
			[](void* p, any_encoder& e) -> status { return (*static_cast<decltype(cb)*>(p))(e); });
	}

	template<typename Map>
	[[nodiscard]] status write_map(const Map& m) {
		using K = typename Map::key_type;
		auto it = std::ranges::begin(m);
		struct map_iter {
			decltype(it) cur;
		} st{ it };
		return vt_->write_map(ctx_, std::ranges::size(m), detail::StringLike<K>, &st,
			[](void* p, any_encoder& e) -> status {
				auto& s = *static_cast<map_iter*>(p);
				return serialize(e, s.cur->first);
			},
			[](void* p, any_encoder& e) -> status {
				auto& s = *static_cast<map_iter*>(p);
				status r = serialize(e, s.cur->second);
				++s.cur;
				return r;
			});
	}

	template<typename T>
	[[nodiscard]] status write_struct(const T& obj) {
		static constexpr auto names = detail::struct_field_names<T>();
		return vt_->write_struct(ctx_, type_name_of<T>(), names, const_cast<T*>(&obj),
			[](void* p, size_t idx, any_encoder& e) -> status {
				status res;
				for_each_field(*static_cast<const T*>(p), [&](auto info, const auto& field) {
					if (info.index == idx) res = serialize(e, field);
				});
				return res;
			});
	}

	template<typename Fn>
	[[nodiscard]] status write_any(bool has, std::string_view type_name, uint64_t type_hash, bool can_encode, Fn&& fn) {
		return vt_->write_any(ctx_, has, type_name, type_hash, can_encode, &fn,
			[](void* p, any_encoder& e) -> status { return (*static_cast<std::remove_reference_t<Fn>*>(p))(e); });
	}

private:
	template<typename Enc>
	static const detail::any_encoder_vtable* vtable_for() noexcept {
		static constexpr detail::any_encoder_vtable vt{
			.write_bool = [](void* c, bool v) { return static_cast<Enc*>(c)->write_bool(v); },
			.write_signed = [](void* c, int64_t v, uint8_t w) -> status {
				auto& e = *static_cast<Enc*>(c);
				switch (w) {
				case 1: return e.write_int(static_cast<int8_t>(v));
				case 2: return e.write_int(static_cast<int16_t>(v));
				case 4: return e.write_int(static_cast<int32_t>(v));
				default: return e.write_int(v);
				}
			},
			.write_unsigned = [](void* c, uint64_t v, uint8_t w) -> status {
				auto& e = *static_cast<Enc*>(c);
				switch (w) {
				case 1: return e.write_int(static_cast<uint8_t>(v));
				case 2: return e.write_int(static_cast<uint16_t>(v));
				case 4: return e.write_int(static_cast<uint32_t>(v));
				default: return e.write_int(v);
				}
			},
			.write_f32 = [](void* c, float v) { return static_cast<Enc*>(c)->write_float(v); },
			.write_f64 = [](void* c, double v) { return static_cast<Enc*>(c)->write_float(v); },
			.write_enum = [](void* c, std::string_view name, int64_t sv, uint64_t uv, uint8_t w, bool is_signed, bool is_bool) {
				return static_cast<Enc*>(c)->write_enum_dyn(name, sv, uv, w, is_signed, is_bool);
			},
			.write_string = [](void* c, std::string_view sv) { return static_cast<Enc*>(c)->write_string(sv); },
			.write_bytes = [](void* c, std::span<const std::byte> v) { return static_cast<Enc*>(c)->write_bytes_dyn(v); },
			.write_optional = [](void* c, bool has, void* p, detail::any_enc_cb_t cb) {
				return static_cast<Enc*>(c)->write_optional_dyn(has, [&](any_encoder& sub) { return cb(p, sub); });
			},
			.write_variant = [](void* c, size_t idx, bool valueless, void* p, detail::any_enc_cb_t cb) {
				return static_cast<Enc*>(c)->write_variant_dyn(idx, valueless, [&](any_encoder& sub) { return cb(p, sub); });
			},
			.write_fixed_array = [](void* c, size_t n, void* p, detail::any_enc_idx_cb_t cb) {
				return static_cast<Enc*>(c)->write_fixed_array_dyn(n, [&](size_t i, any_encoder& sub) { return cb(p, i, sub); });
			},
			.write_tuple = [](void* c, size_t n, void* p, detail::any_enc_idx_cb_t cb) {
				return static_cast<Enc*>(c)->write_tuple_dyn(n, [&](size_t i, any_encoder& sub) { return cb(p, i, sub); });
			},
			.write_sequence = [](void* c, size_t n, void* p, detail::any_enc_cb_t cb) {
				return static_cast<Enc*>(c)->write_sequence_dyn(n, [&](any_encoder& sub) { return cb(p, sub); });
			},
			.write_map = [](void* c, size_t n, bool sk, void* p, detail::any_enc_cb_t kcb, detail::any_enc_cb_t vcb) {
				return static_cast<Enc*>(c)->write_map_dyn(n, sk,
					[&](any_encoder& sub) { return kcb(p, sub); },
					[&](any_encoder& sub) { return vcb(p, sub); });
			},
			.write_struct = [](void* c, std::string_view tname, std::span<const std::string_view> names, void* p, detail::any_enc_idx_cb_t cb) {
				return static_cast<Enc*>(c)->write_struct_dyn(tname, names, [&](size_t i, any_encoder& sub) { return cb(p, i, sub); });
			},
			.write_any = [](void* c, bool has, std::string_view tname, uint64_t thash, bool can_enc, void* p, detail::any_enc_cb_t cb) {
				return static_cast<Enc*>(c)->write_any(has, tname, thash, can_enc, [&](any_encoder& sub) { return cb(p, sub); });
			},
		};
		return &vt;
	}

	void* ctx_ = nullptr;
	const detail::any_encoder_vtable* vt_ = nullptr;
};

class any_decoder {
public:
	template<typename Dec>
	requires (!std::same_as<std::remove_cvref_t<Dec>, any_decoder>)
	explicit any_decoder(Dec& dec) noexcept : ctx_(&dec), vt_(vtable_for<Dec>()) {}

	[[nodiscard]] status read_bool(bool& v) { return vt_->read_bool(ctx_, v); }

	template<std::integral T>
	[[nodiscard]] status read_int(T& v) {
		if constexpr (std::is_signed_v<T>) {
			int64_t tmp = 0;
			if (auto r = vt_->read_signed(ctx_, tmp, static_cast<uint8_t>(sizeof(T))); !r) return r;
			if (tmp < static_cast<int64_t>(std::numeric_limits<T>::min())
				|| tmp > static_cast<int64_t>(std::numeric_limits<T>::max()))
				return std::unexpected(errc::type_mismatch);
			v = static_cast<T>(tmp);
			return {};
		}
		else {
			uint64_t tmp = 0;
			if (auto r = vt_->read_unsigned(ctx_, tmp, static_cast<uint8_t>(sizeof(T))); !r) return r;
			if (tmp > static_cast<uint64_t>(std::numeric_limits<T>::max()))
				return std::unexpected(errc::type_mismatch);
			v = static_cast<T>(tmp);
			return {};
		}
	}

	template<std::floating_point T>
	[[nodiscard]] status read_float(T& v) {
		if constexpr (sizeof(T) == 4) {
			float f = 0;
			if (auto r = vt_->read_f32(ctx_, f); !r) return r;
			v = static_cast<T>(f);
			return {};
		}
		else {
			double d = 0;
			if (auto r = vt_->read_f64(ctx_, d); !r) return r;
			v = static_cast<T>(d);
			return {};
		}
	}

	template<Enum E>
	[[nodiscard]] status read_enum(E& v) {
		using U = std::underlying_type_t<E>;
		constexpr bool is_bool = std::is_same_v<U, bool>;
		constexpr bool is_signed = !is_bool && std::is_signed_v<U>;
		std::string name;
		bool got_name = false;
		int64_t sv = 0;
		uint64_t uv = 0;
		if (auto r = vt_->read_enum(ctx_, name, got_name, sv, uv, static_cast<uint8_t>(sizeof(U)), is_signed, is_bool); !r)
			return r;
		if (got_name) {
			if constexpr (BitFlags<E>) {
				auto e = enum_flags_cast<E>(name);
				if (!e) return std::unexpected(errc::invalid_format);
				v = *e;
				return {};
			}
			else {
				auto e = enum_cast<E>(name);
				if (!e) return std::unexpected(errc::invalid_format);
				v = *e;
				return {};
			}
		}
		U raw = is_signed ? static_cast<U>(sv) : static_cast<U>(uv);
		if constexpr (!std::is_scoped_enum_v<E>) {
			auto e = enum_cast<E>(raw);
			if (!e) return std::unexpected(errc::invalid_format);
			v = *e;
			return {};
		}
		v = static_cast<E>(raw);
		return {};
	}

	[[nodiscard]] status read_string(std::string& s) { return vt_->read_string(ctx_, s); }
	[[nodiscard]] status read_bytes(std::vector<std::byte>& v) { return vt_->read_bytes(ctx_, v); }

	template<typename T>
	[[nodiscard]] status read_optional(std::optional<T>& opt) {
		bool has = false;
		auto cb = [&](any_decoder& sub) -> status {
			T val{};
			if (auto r = deserialize(sub, val); !r) return r;
			opt.emplace(std::move(val));
			return {};
		};
		auto r = vt_->read_optional(ctx_, has, &cb,
			[](void* p, any_decoder& d) -> status { return (*static_cast<decltype(cb)*>(p))(d); });
		if (!r) return r;
		if (!has) opt.reset();
		return {};
	}

	template<typename... Ts>
	[[nodiscard]] status read_variant(std::variant<Ts...>& var) {
		auto cb = [&](size_t idx, any_decoder& sub) -> status {
			status res;
			detail::dispatch_index<sizeof...(Ts)>(idx, [&](auto I) {
				using Alt = std::variant_alternative_t<I.value, std::variant<Ts...>>;
				Alt val{};
				res = deserialize(sub, val);
				if (res) var.template emplace<I.value>(std::move(val));
			});
			return res;
		};
		return vt_->read_variant(ctx_, sizeof...(Ts), &cb,
			[](void* p, size_t i, any_decoder& d) -> status { return (*static_cast<decltype(cb)*>(p))(i, d); });
	}

	template<typename T, size_t N>
	[[nodiscard]] status read_fixed_array(std::array<T, N>& arr) {
		return vt_->read_fixed_array(ctx_, N, &arr,
			[](void* p, size_t i, any_decoder& d) -> status {
				return deserialize(d, (*static_cast<std::array<T, N>*>(p))[i]);
			});
	}

	template<typename Tuple>
	[[nodiscard]] status read_tuple(Tuple& t) {
		return vt_->read_tuple(ctx_, std::tuple_size_v<Tuple>, &t,
			[](void* p, size_t i, any_decoder& d) -> status {
				status res;
				detail::dispatch_index<std::tuple_size_v<Tuple>>(i, [&](auto I) {
					res = deserialize(d, std::get<I.value>(*static_cast<Tuple*>(p)));
				});
				return res;
			});
	}

	template<typename Seq>
	[[nodiscard]] status read_sequence(Seq& seq) {
		using E = std::ranges::range_value_t<Seq>;
		seq.clear();
		auto cb = [&](any_decoder& sub) -> status {
			E elem{};
			if (auto r = deserialize(sub, elem); !r) return r;
			seq.push_back(std::move(elem));
			return {};
		};
		return vt_->read_sequence(ctx_, sizeof(E) > 0 ? sizeof(E) : 1, &cb,
			[](void* p, any_decoder& d) -> status { return (*static_cast<decltype(cb)*>(p))(d); });
	}

	template<typename Set>
	[[nodiscard]] status read_set(Set& s) {
		using K = typename Set::key_type;
		s.clear();
		auto cb = [&](any_decoder& sub) -> status {
			K elem{};
			if (auto r = deserialize(sub, elem); !r) return r;
			s.emplace(std::move(elem));
			return {};
		};
		return vt_->read_sequence(ctx_, sizeof(K) + sizeof(void*) * 2, &cb,
			[](void* p, any_decoder& d) -> status { return (*static_cast<decltype(cb)*>(p))(d); });
	}

	template<typename Map>
	[[nodiscard]] status read_map(Map& m) {
		using K = typename Map::key_type;
		using V = typename Map::mapped_type;
		m.clear();
		struct map_state {
			Map& map;
			K pending_key{};
		} st{ m };
		return vt_->read_map(ctx_, detail::StringLike<K>, sizeof(K) + sizeof(V) + sizeof(void*) * 2, &st,
			[](void* p, std::string_view key, any_decoder& d) -> status {
				if constexpr (detail::StringLike<K>) {
					V val{};
					if (auto r = deserialize(d, val); !r) return r;
					static_cast<map_state*>(p)->map.emplace(K(key), std::move(val));
					return {};
				}
				else
					return std::unexpected(errc::type_mismatch);
			},
			[](void* p, any_decoder& d) -> status {
				auto& s = *static_cast<map_state*>(p);
				s.pending_key = K{};
				return deserialize(d, s.pending_key);
			},
			[](void* p, any_decoder& d) -> status {
				auto& s = *static_cast<map_state*>(p);
				V val{};
				if (auto r = deserialize(d, val); !r) return r;
				s.map.emplace(std::move(s.pending_key), std::move(val));
				return {};
			});
	}

	template<typename T>
	[[nodiscard]] status read_struct(T& obj) {
		static constexpr auto names = detail::struct_field_names<T>();
		static constexpr auto opt_flags = detail::struct_field_optional_flags<T>();
		return vt_->read_struct(ctx_, names, opt_flags, &obj,
			[](void* p, size_t idx, any_decoder& d) -> status {
				status res;
				for_each_field(*static_cast<T*>(p), [&](auto info, auto& field) {
					if (info.index == idx) res = deserialize(d, field);
				});
				return res;
			});
	}

	template<typename Fn>
	[[nodiscard]] status read_any(Fn&& fn) {
		return vt_->read_any(ctx_, &fn,
			[](void* p, std::string_view tname, uint64_t thash, any_decoder& d) -> status {
				return (*static_cast<std::remove_reference_t<Fn>*>(p))(tname, thash, d);
			});
	}

private:
	template<typename Dec>
	static const detail::any_decoder_vtable* vtable_for() noexcept {
		static constexpr detail::any_decoder_vtable vt{
			.read_bool = [](void* c, bool& v) { return static_cast<Dec*>(c)->read_bool(v); },
			.read_signed = [](void* c, int64_t& v, uint8_t w) -> status {
				auto& d = *static_cast<Dec*>(c);
				switch (w) {
				case 1: { int8_t t = 0; auto r = d.read_int(t); v = t; return r; }
				case 2: { int16_t t = 0; auto r = d.read_int(t); v = t; return r; }
				case 4: { int32_t t = 0; auto r = d.read_int(t); v = t; return r; }
				default: return d.read_int(v);
				}
			},
			.read_unsigned = [](void* c, uint64_t& v, uint8_t w) -> status {
				auto& d = *static_cast<Dec*>(c);
				switch (w) {
				case 1: { uint8_t t = 0; auto r = d.read_int(t); v = t; return r; }
				case 2: { uint16_t t = 0; auto r = d.read_int(t); v = t; return r; }
				case 4: { uint32_t t = 0; auto r = d.read_int(t); v = t; return r; }
				default: return d.read_int(v);
				}
			},
			.read_f32 = [](void* c, float& v) { return static_cast<Dec*>(c)->read_float(v); },
			.read_f64 = [](void* c, double& v) { return static_cast<Dec*>(c)->read_float(v); },
			.read_enum = [](void* c, std::string& name, bool& got_name, int64_t& sv, uint64_t& uv, uint8_t w, bool is_signed, bool is_bool) {
				return static_cast<Dec*>(c)->read_enum_dyn(name, got_name, sv, uv, w, is_signed, is_bool);
			},
			.read_string = [](void* c, std::string& s) { return static_cast<Dec*>(c)->read_string(s); },
			.read_bytes = [](void* c, std::vector<std::byte>& v) { return static_cast<Dec*>(c)->read_bytes(v); },
			.read_optional = [](void* c, bool& has, void* p, detail::any_dec_cb_t cb) {
				return static_cast<Dec*>(c)->read_optional_dyn(has, [&](any_decoder& sub) { return cb(p, sub); });
			},
			.read_variant = [](void* c, size_t n, void* p, detail::any_dec_idx_cb_t cb) {
				return static_cast<Dec*>(c)->read_variant_dyn(n, [&](size_t i, any_decoder& sub) { return cb(p, i, sub); });
			},
			.read_fixed_array = [](void* c, size_t n, void* p, detail::any_dec_idx_cb_t cb) {
				return static_cast<Dec*>(c)->read_fixed_array_dyn(n, [&](size_t i, any_decoder& sub) { return cb(p, i, sub); });
			},
			.read_tuple = [](void* c, size_t n, void* p, detail::any_dec_idx_cb_t cb) {
				return static_cast<Dec*>(c)->read_tuple_dyn(n, [&](size_t i, any_decoder& sub) { return cb(p, i, sub); });
			},
			.read_sequence = [](void* c, size_t esz, void* p, detail::any_dec_cb_t cb) {
				return static_cast<Dec*>(c)->read_sequence_dyn(esz, [&](any_decoder& sub) { return cb(p, sub); });
			},
			.read_map = [](void* c, bool sk, size_t esz, void* p, detail::any_dec_str_cb_t scb, detail::any_dec_cb_t kcb, detail::any_dec_cb_t vcb) {
				return static_cast<Dec*>(c)->read_map_dyn(sk, esz,
					[&](std::string_view k, any_decoder& sub) { return scb(p, k, sub); },
					[&](any_decoder& sub) { return kcb(p, sub); },
					[&](any_decoder& sub) { return vcb(p, sub); });
			},
			.read_struct = [](void* c, std::span<const std::string_view> names, std::span<const bool> opt_flags, void* p, detail::any_dec_idx_cb_t cb) {
				return static_cast<Dec*>(c)->read_struct_dyn(names, opt_flags, [&](size_t i, any_decoder& sub) { return cb(p, i, sub); });
			},
			.read_any = [](void* c, void* p, detail::any_dec_factory_cb_t cb) {
				return static_cast<Dec*>(c)->read_any([&](std::string_view tn, uint64_t th, any_decoder& sub) { return cb(p, tn, th, sub); });
			},
		};
		return &vt;
	}

	void* ctx_ = nullptr;
	const detail::any_decoder_vtable* vt_ = nullptr;
};

}
