#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <typeindex>
#include <unordered_map>
#include <variant>
#include <vector>

#include "core.hpp"

namespace spaceless::ser {

enum class type_kind : uint8_t {
	bool_ = 1,
	i8,
	u8,
	i16,
	u16,
	i32,
	u32,
	i64,
	u64,
	f32,
	f64,
	str,
	bytes,
	optional,
	list,
	fixed_array,
	map,
	tuple,
	variant,
	enum_,
	struct_,
	any_,
};

struct field_schema {
	std::string name;
	uint32_t type_id = 0;
	bool is_omittable = false;
};

struct enum_entry_schema {
	std::string name;
	int64_t value = 0;
};

struct type_schema {
	type_kind kind{};
	std::string name;
	uint64_t fixed_size = 0;
	std::vector<uint32_t> children;
	std::vector<field_schema> fields;
	std::vector<enum_entry_schema> enum_entries;
};

struct schema {
	uint32_t root_type_id = 0;
	std::vector<type_schema> types;
};

namespace detail {

constexpr uint64_t fnv1a_step(uint64_t h, uint8_t b) noexcept {
	h ^= b;
	h *= 1099511628211ull;
	return h;
}

constexpr uint64_t fnv1a_u64(uint64_t h, uint64_t v) noexcept {
	for (int i = 0; i < 8; ++i)
		h = fnv1a_step(h, static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
	return h;
}

constexpr uint64_t fnv1a_sv(uint64_t h, std::string_view sv) noexcept {
	h = fnv1a_u64(h, sv.size());
	for (char c : sv)
		h = fnv1a_step(h, static_cast<uint8_t>(c));
	return h;
}

template<typename T>
consteval type_kind scalar_kind() {
	using U = std::remove_cvref_t<T>;
	if constexpr (std::is_same_v<U, bool>) return type_kind::bool_;
	else if constexpr (std::is_integral_v<U>) {
		if constexpr (sizeof(U) == 1) return std::is_signed_v<U> ? type_kind::i8 : type_kind::u8;
		else if constexpr (sizeof(U) == 2) return std::is_signed_v<U> ? type_kind::i16 : type_kind::u16;
		else if constexpr (sizeof(U) == 4) return std::is_signed_v<U> ? type_kind::i32 : type_kind::u32;
		else return std::is_signed_v<U> ? type_kind::i64 : type_kind::u64;
	}
	else if constexpr (std::is_floating_point_v<U>) {
		return sizeof(U) == 4 ? type_kind::f32 : type_kind::f64;
	}
}

template<typename T>
consteval uint64_t hash_type(uint64_t h);

template<typename Tuple, size_t... Is>
consteval uint64_t hash_tuple_elems(uint64_t h, std::index_sequence<Is...>) {
	((h = hash_type<std::tuple_element_t<Is, Tuple>>(h)), ...);
	return h;
}

template<typename... Ts>
consteval uint64_t hash_variant_elems(uint64_t h, std::variant<Ts...>*) {
	((h = hash_type<Ts>(h)), ...);
	return h;
}

template<typename T>
consteval uint64_t hash_type(uint64_t h) {
	using U = std::remove_cvref_t<T>;
	if constexpr (HasCodecToWire<U>) {
		using W = std::remove_cvref_t<decltype(codec<U>::to_wire(std::declval<const U&>()))>;
		if constexpr (requires { typename W::value_type; W{}.error(); })
			return hash_type<typename W::value_type>(h);
		else
			return hash_type<W>(h);
	}
	else if constexpr (requires { { codec<U>::schema_kind } -> std::convertible_to<type_kind>; })
		return fnv1a_step(h, static_cast<uint8_t>(codec<U>::schema_kind));
	else if constexpr (has_custom_codec<U>())
		static_assert(false, "Custom codec<T> must define to_wire/from_wire to generate a schema");
	else if constexpr (std::is_same_v<U, bool> || std::is_arithmetic_v<U>)
		return fnv1a_step(h, static_cast<uint8_t>(scalar_kind<U>()));
	else if constexpr (std::is_enum_v<U>) {
		h = fnv1a_step(h, static_cast<uint8_t>(type_kind::enum_));
		h = fnv1a_step(h, static_cast<uint8_t>(scalar_kind<std::underlying_type_t<U>>()));
		h = fnv1a_sv(h, enum_type_name<U>());
		for (const auto& [v, n] : enum_entries<U>()) {
			h = fnv1a_sv(h, n);
			h = fnv1a_u64(h, static_cast<uint64_t>(static_cast<int64_t>(std::to_underlying(v))));
		}
		return h;
	}
	else if constexpr (StringLike<U>)
		return fnv1a_step(h, static_cast<uint8_t>(type_kind::str));
	else if constexpr (ByteVector<U>)
		return fnv1a_step(h, static_cast<uint8_t>(type_kind::bytes));
	else if constexpr (is_optional<U>::value) {
		h = fnv1a_step(h, static_cast<uint8_t>(type_kind::optional));
		return hash_type<typename U::value_type>(h);
	}
	else if constexpr (is_variant<U>::value) {
		h = fnv1a_step(h, static_cast<uint8_t>(type_kind::variant));
		h = fnv1a_u64(h, std::variant_size_v<U>);
		return hash_variant_elems(h, static_cast<U*>(nullptr));
	}
	else if constexpr (is_std_array<U>::value) {
		h = fnv1a_step(h, static_cast<uint8_t>(type_kind::fixed_array));
		h = fnv1a_u64(h, std::tuple_size_v<U>);
		return hash_type<typename U::value_type>(h);
	}
	else if constexpr (is_pair<U>::value || is_tuple<U>::value) {
		h = fnv1a_step(h, static_cast<uint8_t>(type_kind::tuple));
		h = fnv1a_u64(h, std::tuple_size_v<U>);
		return hash_tuple_elems<U>(h, std::make_index_sequence<std::tuple_size_v<U>>{});
	}
	else if constexpr (MapLike<U>) {
		h = fnv1a_step(h, static_cast<uint8_t>(type_kind::map));
		h = hash_type<typename U::key_type>(h);
		return hash_type<typename U::mapped_type>(h);
	}
	else if constexpr (SetLike<U> || SequenceContainer<U>) {
		h = fnv1a_step(h, static_cast<uint8_t>(type_kind::list));
		return hash_type<std::ranges::range_value_t<U>>(h);
	}
	else if constexpr (ReflectedStruct<U>) {
		h = fnv1a_step(h, static_cast<uint8_t>(type_kind::struct_));
		h = fnv1a_sv(h, type_name_of<U>());
		for_each_field_type<U>([&](auto info) {
			h = fnv1a_sv(h, info.name);
			h = fnv1a_step(h, info.is_omittable ? 1 : 0);
			h = hash_type<typename decltype(info)::type>(h);
		});
		return h;
	}
	else
		static_assert(false, "Cannot generate schema for this type");
}

struct schema_builder {
	schema out;
	std::unordered_map<std::type_index, uint32_t> cache;

	template<typename T>
	uint32_t add() {
		using U = std::remove_cvref_t<T>;
		if constexpr (HasCodecToWire<U>) {
			using W = std::remove_cvref_t<decltype(codec<U>::to_wire(std::declval<const U&>()))>;
			if constexpr (requires { typename W::value_type; W{}.error(); })
				return add<typename W::value_type>();
			else
				return add<W>();
		}
		else if constexpr (requires { { codec<U>::schema_kind } -> std::convertible_to<type_kind>; }) {
			auto key = std::type_index(typeid(U));
			if (auto it = cache.find(key); it != cache.end())
				return it->second;
			uint32_t id = static_cast<uint32_t>(out.types.size());
			cache.emplace(key, id);
			out.types.emplace_back();
			out.types[id].kind = codec<U>::schema_kind;
			return id;
		}
		else if constexpr (has_custom_codec<U>())
			static_assert(false, "Custom codec<T> must define to_wire/from_wire to generate a schema");
		else {
			auto key = std::type_index(typeid(U));
			if (auto it = cache.find(key); it != cache.end())
				return it->second;
			uint32_t id = static_cast<uint32_t>(out.types.size());
			cache.emplace(key, id);
			out.types.emplace_back();
			if constexpr (std::is_same_v<U, bool> || std::is_arithmetic_v<U>)
				out.types[id].kind = scalar_kind<U>();
			else if constexpr (std::is_enum_v<U>) {
				out.types[id].kind = type_kind::enum_;
				out.types[id].name = std::string(enum_type_name<U>());
				uint32_t under_id = add<std::underlying_type_t<U>>();
				out.types[id].children.push_back(under_id);
				for (const auto& [v, n] : enum_entries<U>())
					out.types[id].enum_entries.push_back({ std::string(n), static_cast<int64_t>(std::to_underlying(v)) });
			}
			else if constexpr (StringLike<U>)
				out.types[id].kind = type_kind::str;
			else if constexpr (ByteVector<U>)
				out.types[id].kind = type_kind::bytes;
			else if constexpr (is_optional<U>::value) {
				out.types[id].kind = type_kind::optional;
				uint32_t child = add<typename U::value_type>();
				out.types[id].children.push_back(child);
			}
			else if constexpr (is_variant<U>::value) {
				out.types[id].kind = type_kind::variant;
				add_variant_children(id, static_cast<U*>(nullptr));
			}
			else if constexpr (is_std_array<U>::value) {
				out.types[id].kind = type_kind::fixed_array;
				out.types[id].fixed_size = std::tuple_size_v<U>;
				uint32_t child = add<typename U::value_type>();
				out.types[id].children.push_back(child);
			}
			else if constexpr (is_pair<U>::value || is_tuple<U>::value) {
				out.types[id].kind = type_kind::tuple;
				add_tuple_children<U>(id, std::make_index_sequence<std::tuple_size_v<U>>{});
			}
			else if constexpr (MapLike<U>) {
				out.types[id].kind = type_kind::map;
				uint32_t k = add<typename U::key_type>();
				uint32_t v = add<typename U::mapped_type>();
				out.types[id].children.push_back(k);
				out.types[id].children.push_back(v);
			}
			else if constexpr (SetLike<U> || SequenceContainer<U>) {
				out.types[id].kind = type_kind::list;
				uint32_t elem = add<std::ranges::range_value_t<U>>();
				out.types[id].children.push_back(elem);
			}
			else if constexpr (ReflectedStruct<U>) {
				out.types[id].kind = type_kind::struct_;
				out.types[id].name = std::string(type_name_of<U>());
				for_each_field_type<U>([&](auto info) {
					uint32_t fid = add<typename decltype(info)::type>();
					out.types[id].fields.push_back({ std::string(info.name), fid, info.is_omittable });
				});
			}
			else
				static_assert(false, "Cannot generate schema for this type");
			return id;
		}
	}

	template<typename Tuple, size_t... Is>
	void add_tuple_children(uint32_t id, std::index_sequence<Is...>) {
		(([&] {
			uint32_t cid = add<std::tuple_element_t<Is, Tuple>>();
			out.types[id].children.push_back(cid);
		}()), ...);
	}

	template<typename... Ts>
	void add_variant_children(uint32_t id, std::variant<Ts...>*) {
		(([&] {
			uint32_t cid = add<Ts>();
			out.types[id].children.push_back(cid);
		}()), ...);
	}
};

}

template<typename T>
[[nodiscard]] consteval uint64_t schema_hash_of() {
	return detail::hash_type<T>(14695981039346656037ull);
}

template<typename T>
[[nodiscard]] schema schema_of() {
	detail::schema_builder b;
	b.out.root_type_id = b.add<T>();
	return std::move(b.out);
}

}
