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

#include "../enum.hpp"
#include "../io.hpp"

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

template<typename T> struct is_optional : std::false_type {};
template<typename T> struct is_optional<std::optional<T>> : std::true_type {};

template<typename T> struct is_variant : std::false_type {};
template<typename... Ts> struct is_variant<std::variant<Ts...>> : std::true_type {};

template<typename T> struct is_std_array : std::false_type {};
template<typename T, size_t N> struct is_std_array<std::array<T, N>> : std::true_type {};

template<typename T> struct is_pair : std::false_type {};
template<typename A, typename B> struct is_pair<std::pair<A, B>> : std::true_type {};

template<typename T> struct is_tuple : std::false_type {};
template<typename... Ts> struct is_tuple<std::tuple<Ts...>> : std::true_type {};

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
	using U = std::remove_cvref_t<T>;
	if constexpr (std::is_class_v<U> || std::is_enum_v<U>)
		return !std::meta::annotations_of_with_type(std::meta::dealias(^^U), ^^Ann).empty();
	else
		return false;
}

template<typename T>
consteval bool has_serializable_annotation() {
	return has_type_annotation<T, serializable_t>();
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
	if constexpr (std::is_class_v<T>) {
		constexpr auto ctx = std::meta::access_context::unchecked();
		for (auto m : std::meta::members_of(^^T, ctx)) {
			if (std::meta::has_identifier(m)) {
				auto name = std::meta::identifier_of(m);
				if (name == "serialize" || name == "deserialize")
					return true;
			}
		}
	}
	return false;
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
	return !std::meta::annotations_of_with_type(m, ^^skip_t).empty();
}

consteval bool is_field_omittable(std::meta::info m) {
	return !std::meta::annotations_of_with_type(m, ^^omittable_t).empty();
}

consteval std::string_view field_name(std::meta::info m) {
	if (auto a = std::meta::annotations_of_with_type(m, ^^rename); !a.empty())
		return std::meta::extract<rename>(a[0]).name;
	return std::meta::identifier_of(m);
}

template<typename T>
consteval void collect_reflected_members(std::vector<std::meta::info>& out) {
	constexpr auto r = std::meta::dealias(^^T);
	constexpr auto ctx = std::meta::access_context::unchecked();
	for (auto b : std::meta::bases_of(r, ctx)) {
		if (std::meta::is_virtual(b))
			continue;
	}
	template for (constexpr auto b : std::define_static_array(std::meta::bases_of(r, ctx))) {
		static_assert(!std::meta::is_virtual(b), "Virtual base classes cannot be serialized");
		using BaseT = std::remove_cvref_t<typename [:std::meta::type_of(b):]>;
		collect_reflected_members<BaseT>(out);
	}
	for (auto m : std::meta::nonstatic_data_members_of(r, ctx))
		if (!is_field_skipped(m))
			out.push_back(m);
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
		constexpr auto r = std::meta::dealias(^^U);
		constexpr auto ctx = std::meta::access_context::unchecked();
		bool ok = true;
		template for (constexpr auto b : std::define_static_array(std::meta::bases_of(r, ctx))) {
			if constexpr (std::meta::is_virtual(b))
				ok = false;
			else {
				using BaseT = std::remove_cvref_t<typename [:std::meta::type_of(b):]>;
				if constexpr (!is_serializable<BaseT, RequireDeserializable>())
					ok = false;
			}
		}
		template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(r, ctx))) {
			if constexpr (!is_field_skipped(m)) {
				using RawFT = typename [:std::meta::type_of(m):];
				if constexpr (std::meta::is_bit_field(m) || (RequireDeserializable && (std::is_reference_v<RawFT> || std::is_const_v<RawFT>)))
					ok = false;
				else {
					using FT = std::remove_cvref_t<RawFT>;
					if constexpr (!is_serializable<FT, RequireDeserializable>())
						ok = false;
				}
			}
		}
		return ok;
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
	using U = std::remove_cvref_t<T>;
	constexpr auto r = std::meta::dealias(^^U);
	if constexpr (std::meta::has_identifier(r))
		return std::meta::identifier_of(r);
	else
		return {};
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

template<typename T, typename Fn>
constexpr void for_each_field_impl(T&& obj, size_t& idx, Fn&& fn) {
	using U = std::remove_cvref_t<T>;
	constexpr auto r = std::meta::dealias(^^U);
	constexpr auto ctx = std::meta::access_context::unchecked();
	template for (constexpr auto b : std::define_static_array(std::meta::bases_of(r, ctx))) {
		static_assert(!std::meta::is_virtual(b), "Virtual base classes cannot be serialized");
		using BaseT = std::remove_cvref_t<typename [:std::meta::type_of(b):]>;
		for_each_field_impl(cast_to_base<BaseT>(std::forward<T>(obj)), idx, fn);
	}
	template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(r, ctx))) {
		if constexpr (!is_field_skipped(m)) {
			static_assert(!std::meta::is_bit_field(m), "Bit-field members cannot be serialized automatically");
			using RawFT = typename [:std::meta::type_of(m):];
			static_assert(!std::is_reference_v<RawFT>, "Reference members cannot be serialized automatically");
			using FT = std::remove_cvref_t<RawFT>;
			field_info<FT> cur{
				.name = field_name(m),
				.index = idx++,
				.is_omittable = is_field_omittable(m),
			};
			fn(cur, std::forward<T>(obj).[:m:]);
		}
	}
}

template<typename T, typename Fn>
constexpr void for_each_field_type_impl(size_t& idx, Fn&& fn) {
	using U = std::remove_cvref_t<T>;
	constexpr auto r = std::meta::dealias(^^U);
	constexpr auto ctx = std::meta::access_context::unchecked();
	template for (constexpr auto b : std::define_static_array(std::meta::bases_of(r, ctx))) {
		static_assert(!std::meta::is_virtual(b), "Virtual base classes cannot be serialized");
		using BaseT = std::remove_cvref_t<typename [:std::meta::type_of(b):]>;
		for_each_field_type_impl<BaseT>(idx, fn);
	}
	template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(r, ctx))) {
		if constexpr (!is_field_skipped(m)) {
			static_assert(!std::meta::is_bit_field(m), "Bit-field members cannot be serialized automatically");
			using RawFT = typename [:std::meta::type_of(m):];
			static_assert(!std::is_reference_v<RawFT>, "Reference members cannot be serialized automatically");
			using FT = std::remove_cvref_t<RawFT>;
			field_info<FT> info{
				.name = field_name(m),
				.index = idx++,
				.is_omittable = is_field_omittable(m),
			};
			fn(info);
		}
	}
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
				using RawFT = typename [:std::meta::type_of(m):];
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

}
