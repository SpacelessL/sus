#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "../core/scope_guard.hpp"
#include "core.hpp"
#include "schema.hpp"

namespace spaceless::ser {

struct binary_options {
	bool embed_schema = false;
	size_t max_allocation_bytes = 256ull << 20;
	int max_depth = 128;
};

namespace detail {

inline constexpr std::array<std::byte, 4> kBinaryMagic = {
	std::byte('S'), std::byte('U'), std::byte('S'), std::byte('B')
};
inline constexpr uint8_t kBinaryVersion = 1;
inline constexpr uint8_t kBinaryFlagSchema = 1 << 0;

template<typename T>
constexpr T to_little_endian(T v) noexcept {
	if constexpr (std::endian::native == std::endian::little || sizeof(T) == 1)
		return v;
	else
		return std::byteswap(v);
}

template<typename T>
constexpr T from_little_endian(T v) noexcept {
	return to_little_endian(v);
}

}

template<io::ByteWriter W>
class binary_encoder {
public:
	explicit binary_encoder(W& writer) noexcept : writer_(writer) {}

	template<typename... Args>
	[[nodiscard]] status operator () (const Args&... args) {
		status res;
		((res = serialize(*this, args), res.has_value()) && ...);
		return res;
	}

	[[nodiscard]] status write_raw(std::span<const std::byte> bytes) {
		if (bytes.empty()) return {};
		if constexpr (io::BufferedByteWriter<W>) {
			if (bytes.size() <= 64) {
				auto dst = writer_.reserve(bytes.size());
				if (!dst) return fail(detail::from_io_errc(dst.error()), "reserve failed");
				std::memcpy(*dst, bytes.data(), bytes.size());
				writer_.advance(bytes.size());
				written_ += bytes.size();
				return {};
			}
		}
		if (auto r = writer_.write(bytes); !r)
			return fail(detail::from_io_errc(r.error()), "write failed");
		written_ += bytes.size();
		return {};
	}

	template<typename T>
	[[nodiscard]] status write_trivial(const T& v) {
		if constexpr (io::BufferedByteWriter<W>) {
			auto dst = writer_.reserve(sizeof(T));
			if (!dst) return fail(detail::from_io_errc(dst.error()), "reserve failed");
			std::memcpy(*dst, &v, sizeof(T));
			writer_.advance(sizeof(T));
			written_ += sizeof(T);
			return {};
		}
		else
			return write_raw({ reinterpret_cast<const std::byte*>(&v), sizeof(T) });
	}

	[[nodiscard]] status write_varint(uint64_t v) {
		std::byte buf[10];
		size_t n = 0;
		while (v >= 0x80) {
			buf[n++] = static_cast<std::byte>((v & 0x7F) | 0x80);
			v >>= 7;
		}
		buf[n++] = static_cast<std::byte>(v);
		return write_raw({ buf, n });
	}

	[[nodiscard]] status write_bool(bool v) {
		uint8_t b = v ? 1 : 0;
		return write_trivial(b);
	}

	template<std::integral T>
	[[nodiscard]] status write_int(T v) {
		using U = std::make_unsigned_t<T>;
		U le = detail::to_little_endian(static_cast<U>(v));
		return write_trivial(le);
	}

	template<std::floating_point T>
	[[nodiscard]] status write_float(T v) {
		if constexpr (sizeof(T) == 4)
			return write_int(std::bit_cast<uint32_t>(v));
		else if constexpr (sizeof(T) == 8)
			return write_int(std::bit_cast<uint64_t>(v));
		else
			return write_int(std::bit_cast<uint64_t>(static_cast<double>(v)));
	}

	template<Enum E>
	[[nodiscard]] status write_enum(E v) {
		if constexpr (std::is_same_v<std::underlying_type_t<E>, bool>)
			return write_bool(std::to_underlying(v));
		else
			return write_int(std::to_underlying(v));
	}

	[[nodiscard]] status write_string(std::string_view sv) {
		if (auto r = write_varint(sv.size()); !r) return r;
		return write_raw(io::as_bytes(sv));
	}

	[[nodiscard]] status write_bytes(const std::vector<std::byte>& v) {
		if (auto r = write_varint(v.size()); !r) return r;
		return write_raw(v);
	}

	template<typename T>
	[[nodiscard]] status write_optional(const std::optional<T>& opt) {
		if (!opt) return write_bool(false);
		if (auto r = write_bool(true); !r) return r;
		return serialize(*this, *opt);
	}

	template<typename... Ts>
	[[nodiscard]] status write_variant(const std::variant<Ts...>& var) {
		if (var.valueless_by_exception())
			return fail(errc::invalid_format, "valueless variant");
		if (auto r = write_varint(var.index()); !r) return r;
		return std::visit([&](const auto& alt) { return serialize(*this, alt); }, var);
	}

	template<typename T, size_t N>
	[[nodiscard]] status write_fixed_array(const std::array<T, N>& arr) {
		if constexpr (N == 0)
			return {};
		else if constexpr (is_bitwise_serializable<T>())
			return write_raw({ reinterpret_cast<const std::byte*>(arr.data()), N * sizeof(T) });
		else {
			for (const auto& elem : arr)
				if (auto r = serialize(*this, elem); !r) return r;
			return {};
		}
	}

	template<typename Tuple>
	[[nodiscard]] status write_tuple(const Tuple& t) {
		status res;
		std::apply([&](const auto&... elems) {
			((res = serialize(*this, elems), res.has_value()) && ...);
		}, t);
		return res;
	}

	template<typename Map>
	[[nodiscard]] status write_map(const Map& m) {
		if (auto r = write_varint(std::ranges::size(m)); !r) return r;
		for (const auto& [k, v] : m) {
			if (auto r = serialize(*this, k); !r) return r;
			if (auto r = serialize(*this, v); !r) return r;
		}
		return {};
	}

	template<typename Seq>
	[[nodiscard]] status write_sequence(const Seq& seq) {
		using E = std::ranges::range_value_t<Seq>;
		if (auto r = write_varint(std::ranges::size(seq)); !r) return r;
		if constexpr (std::ranges::contiguous_range<Seq> && is_bitwise_serializable<E>()) {
			auto sp = std::span(seq);
			return write_raw({ reinterpret_cast<const std::byte*>(sp.data()), sp.size_bytes() });
		}
		else {
			for (const auto& elem : seq)
				if (auto r = serialize(*this, elem); !r) return r;
			return {};
		}
	}

	template<typename T>
	[[nodiscard]] status write_struct(const T& obj) {
		if constexpr (is_bitwise_serializable<T>())
			return write_trivial(obj);
		else {
			status res;
			for_each_field(obj, [&](auto, const auto& field) {
				if (res) res = serialize(*this, field);
			});
			return res;
		}
	}

	[[nodiscard]] status write_bytes_dyn(std::span<const std::byte> v) {
		if (auto r = write_varint(v.size()); !r) return r;
		return write_raw(v);
	}

	[[nodiscard]] status write_enum_dyn(std::string_view, int64_t sv, uint64_t uv, uint8_t w, bool is_signed, bool is_bool) {
		if (is_bool) return write_bool(uv != 0);
		if (is_signed) {
			switch (w) {
			case 1: return write_int(static_cast<int8_t>(sv));
			case 2: return write_int(static_cast<int16_t>(sv));
			case 4: return write_int(static_cast<int32_t>(sv));
			default: return write_int(sv);
			}
		}
		switch (w) {
		case 1: return write_int(static_cast<uint8_t>(uv));
		case 2: return write_int(static_cast<uint16_t>(uv));
		case 4: return write_int(static_cast<uint32_t>(uv));
		default: return write_int(uv);
		}
	}

	template<typename Fn>
	[[nodiscard]] status write_optional_dyn(bool has, Fn&& write_val) {
		if (auto r = write_bool(has); !r) return r;
		if (!has) return {};
		any_encoder sub(*this);
		return write_val(sub);
	}

	template<typename Fn>
	[[nodiscard]] status write_variant_dyn(size_t idx, bool valueless, Fn&& write_val) {
		if (valueless) return fail(errc::invalid_format, "valueless variant");
		if (auto r = write_varint(idx); !r) return r;
		any_encoder sub(*this);
		return write_val(sub);
	}

	template<typename Fn>
	[[nodiscard]] status write_fixed_array_dyn(size_t count, Fn&& write_elem) {
		any_encoder sub(*this);
		for (size_t i = 0; i < count; ++i)
			if (auto r = write_elem(i, sub); !r) return r;
		return {};
	}

	template<typename Fn>
	[[nodiscard]] status write_tuple_dyn(size_t count, Fn&& write_elem) {
		return write_fixed_array_dyn(count, std::forward<Fn>(write_elem));
	}

	template<typename Fn>
	[[nodiscard]] status write_sequence_dyn(size_t count, Fn&& write_next) {
		if (auto r = write_varint(count); !r) return r;
		any_encoder sub(*this);
		for (size_t i = 0; i < count; ++i)
			if (auto r = write_next(sub); !r) return r;
		return {};
	}

	template<typename KFn, typename VFn>
	[[nodiscard]] status write_map_dyn(size_t count, bool, KFn&& write_key, VFn&& write_val) {
		if (auto r = write_varint(count); !r) return r;
		any_encoder sub(*this);
		for (size_t i = 0; i < count; ++i) {
			if (auto r = write_key(sub); !r) return r;
			if (auto r = write_val(sub); !r) return r;
		}
		return {};
	}

	template<typename Fn>
	[[nodiscard]] status write_struct_dyn(std::string_view, std::span<const std::string_view> names, Fn&& write_field) {
		any_encoder sub(*this);
		for (size_t i = 0; i < names.size(); ++i)
			if (auto r = write_field(i, sub); !r) return r;
		return {};
	}

	template<typename Fn>
	[[nodiscard]] status write_any(bool has, std::string_view, uint64_t type_hash, bool can_encode, Fn&& write_val) {
		if (!has) return write_bool(false);
		if (!can_encode) return fail(errc::unknown_type, "type inside any is not serializable");
		if (auto r = write_bool(true); !r) return r;
		if (auto r = write_int(type_hash); !r) return r;
		io::buffer_writer tmp(64);
		binary_encoder<io::buffer_writer> inner(tmp);
		any_encoder sub(inner);
		if (auto r = write_val(sub); !r) return r;
		return write_bytes_dyn(tmp.data());
	}

	[[nodiscard]] uint64_t bytes_written() const noexcept { return written_; }
	[[nodiscard]] error last_error(errc code) const {
		return { code, static_cast<size_t>(written_), error_msg_ };
	}

private:
	status fail(errc code, std::string msg) {
		error_msg_ = std::move(msg);
		return std::unexpected(code);
	}

	W& writer_;
	uint64_t written_ = 0;
	std::string error_msg_;
};

template<io::ByteReader R>
class binary_decoder {
public:
	explicit binary_decoder(R& reader, size_t max_alloc = 256ull << 20, int max_depth = 128) noexcept
		: reader_(reader), remaining_alloc_(max_alloc), max_depth_(max_depth) {}

	template<typename... Args>
	[[nodiscard]] status operator () (Args&... args) {
		status res;
		((res = deserialize(*this, args), res.has_value()) && ...);
		return res;
	}

	[[nodiscard]] status read_raw(std::span<std::byte> buf) {
		if (buf.empty()) return {};
		if constexpr (io::ContiguousByteReader<R>) {
			if (buf.size() <= 64) {
				auto src = reader_.peek(buf.size());
				if (!src) return fail(detail::from_io_errc(src.error()), "unexpected eof");
				std::memcpy(buf.data(), *src, buf.size());
				reader_.consume(buf.size());
				read_ += buf.size();
				return {};
			}
		}
		if (auto r = reader_.read_exact(buf); !r)
			return fail(detail::from_io_errc(r.error()), "read failed");
		read_ += buf.size();
		return {};
	}

	template<typename T>
	[[nodiscard]] status read_trivial(T& v) {
		if constexpr (io::ContiguousByteReader<R>) {
			auto src = reader_.peek(sizeof(T));
			if (!src) return fail(detail::from_io_errc(src.error()), "unexpected eof");
			std::memcpy(&v, *src, sizeof(T));
			reader_.consume(sizeof(T));
			read_ += sizeof(T);
			return {};
		}
		else
			return read_raw({ reinterpret_cast<std::byte*>(&v), sizeof(T) });
	}

	[[nodiscard]] status read_varint(uint64_t& out) {
		out = 0;
		for (int shift = 0; shift < 64; shift += 7) {
			uint8_t b = 0;
			if (auto r = read_trivial(b); !r) return r;
			if (shift == 63 && b > 1)
				return fail(errc::invalid_format, "varint overflow");
			out |= static_cast<uint64_t>(b & 0x7F) << shift;
			if ((b & 0x80) == 0) return {};
		}
		return fail(errc::invalid_format, "varint too long");
	}

	[[nodiscard]] status read_bool(bool& v) {
		uint8_t b = 0;
		if (auto r = read_trivial(b); !r) return r;
		if (b > 1) return fail(errc::invalid_format, "invalid bool byte");
		v = b != 0;
		return {};
	}

	template<std::integral T>
	[[nodiscard]] status read_int(T& v) {
		using U = std::make_unsigned_t<T>;
		U le = 0;
		if (auto r = read_trivial(le); !r) return r;
		v = static_cast<T>(detail::from_little_endian(le));
		return {};
	}

	template<std::floating_point T>
	[[nodiscard]] status read_float(T& v) {
		if constexpr (sizeof(T) == 4) {
			uint32_t bits = 0;
			if (auto r = read_int(bits); !r) return r;
			v = std::bit_cast<T>(bits);
			return {};
		}
		else if constexpr (sizeof(T) == 8) {
			uint64_t bits = 0;
			if (auto r = read_int(bits); !r) return r;
			v = std::bit_cast<T>(bits);
			return {};
		}
		else {
			uint64_t bits = 0;
			if (auto r = read_int(bits); !r) return r;
			v = static_cast<T>(std::bit_cast<double>(bits));
			return {};
		}
	}

	template<Enum E>
	[[nodiscard]] status read_enum(E& v) {
		std::underlying_type_t<E> raw{};
		if constexpr (std::is_same_v<std::underlying_type_t<E>, bool>) {
			if (auto r = read_bool(raw); !r) return r;
		}
		else {
			if (auto r = read_int(raw); !r) return r;
		}
		if constexpr (!std::is_scoped_enum_v<E>) {
			auto e = enum_cast<E>(raw);
			if (!e) return fail(errc::invalid_format, "unknown enum value");
			v = *e;
			return {};
		}
		v = static_cast<E>(raw);
		return {};
	}

	[[nodiscard]] status read_string(std::string& s) {
		uint64_t len = 0;
		if (auto r = read_varint(len); !r) return r;
		if (auto r = consume_alloc(len); !r) return r;
		return read_chunked(s, static_cast<size_t>(len));
	}

	[[nodiscard]] status read_bytes(std::vector<std::byte>& v) {
		uint64_t len = 0;
		if (auto r = read_varint(len); !r) return r;
		if (auto r = consume_alloc(len); !r) return r;
		return read_chunked(v, static_cast<size_t>(len));
	}

	template<typename T>
	[[nodiscard]] status read_optional(std::optional<T>& opt) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		bool has = false;
		if (auto r = read_bool(has); !r) return r;
		if (!has) {
			opt.reset();
			return {};
		}
		T val{};
		if (auto r = deserialize(*this, val); !r) return r;
		opt.emplace(std::move(val));
		return {};
	}

	template<typename... Ts>
	[[nodiscard]] status read_variant(std::variant<Ts...>& var) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		uint64_t idx = 0;
		if (auto r = read_varint(idx); !r) return r;
		if (idx >= sizeof...(Ts))
			return fail(errc::invalid_format, "variant index out of range");
		status res;
		detail::dispatch_index<sizeof...(Ts)>(static_cast<size_t>(idx), [&](auto I) {
			res = read_variant_alt<I.value>(var);
		});
		return res;
	}

	template<typename T, size_t N>
	[[nodiscard]] status read_fixed_array(std::array<T, N>& arr) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		if constexpr (N == 0)
			return {};
		else if constexpr (is_bitwise_serializable<T>())
			return read_raw({ reinterpret_cast<std::byte*>(arr.data()), N * sizeof(T) });
		else {
			for (auto& elem : arr)
				if (auto r = deserialize(*this, elem); !r) return r;
			return {};
		}
	}

	template<typename Tuple>
	[[nodiscard]] status read_tuple(Tuple& t) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		status res;
		std::apply([&](auto&... elems) {
			((res = deserialize(*this, elems), res.has_value()) && ...);
		}, t);
		return res;
	}

	template<typename Map>
	[[nodiscard]] status read_map(Map& m) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		uint64_t len = 0;
		if (auto r = read_varint(len); !r) return r;
		using K = typename Map::key_type;
		using V = typename Map::mapped_type;
		if (auto r = consume_alloc_elements(len, sizeof(K) + sizeof(V) + sizeof(void*) * 2); !r) return r;
		m.clear();
		for (uint64_t i = 0; i < len; ++i) {
			K k{};
			V v{};
			if (auto r = deserialize(*this, k); !r) return r;
			if (auto r = deserialize(*this, v); !r) return r;
			m.emplace(std::move(k), std::move(v));
		}
		return {};
	}

	template<typename Set>
	[[nodiscard]] status read_set(Set& s) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		uint64_t len = 0;
		if (auto r = read_varint(len); !r) return r;
		using K = typename Set::key_type;
		if (auto r = consume_alloc_elements(len, sizeof(K) + sizeof(void*) * 2); !r) return r;
		s.clear();
		for (uint64_t i = 0; i < len; ++i) {
			K k{};
			if (auto r = deserialize(*this, k); !r) return r;
			s.emplace(std::move(k));
		}
		return {};
	}

	template<typename Seq>
	[[nodiscard]] status read_sequence(Seq& seq) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		uint64_t len = 0;
		if (auto r = read_varint(len); !r) return r;
		using E = std::ranges::range_value_t<Seq>;
		if (auto r = consume_alloc_elements(len, sizeof(E) > 0 ? sizeof(E) : 1); !r) return r;
		if constexpr (std::ranges::contiguous_range<Seq> && is_bitwise_serializable<E>() && requires(Seq& s, size_t n) { s.resize(n); }) {
			seq.clear();
			size_t total = static_cast<size_t>(len);
			constexpr size_t kChunkElems = (64ull << 10) / (sizeof(E) > 0 ? sizeof(E) : 1);
			size_t chunk_elems = kChunkElems > 0 ? kChunkElems : 1;
			while (seq.size() < total) {
				size_t prev = seq.size();
				size_t step = (total - prev) < chunk_elems ? (total - prev) : chunk_elems;
				seq.resize(prev + step);
				if (auto r = read_raw({ reinterpret_cast<std::byte*>(seq.data() + prev), step * sizeof(E) }); !r)
					return r;
			}
			return {};
		}
		else {
			seq.clear();
			if constexpr (requires(Seq& s, size_t n) { s.reserve(n); })
				seq.reserve(len < 1024 ? static_cast<size_t>(len) : size_t(1024));
			for (uint64_t i = 0; i < len; ++i) {
				E elem{};
				if (auto r = deserialize(*this, elem); !r) return r;
				seq.push_back(std::move(elem));
			}
			return {};
		}
	}

	template<typename T>
	[[nodiscard]] status read_struct(T& obj) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		if constexpr (is_bitwise_serializable<T>())
			return read_trivial(obj);
		else {
			status res;
			for_each_field(obj, [&](auto, auto& field) {
				if (res) res = deserialize(*this, field);
			});
			return res;
		}
	}

	[[nodiscard]] uint64_t bytes_read() const noexcept { return read_; }
	[[nodiscard]] size_t remaining_alloc() const noexcept { return remaining_alloc_; }
	[[nodiscard]] int remaining_depth() const noexcept { return max_depth_ > depth_ ? max_depth_ - depth_ : 0; }
	[[nodiscard]] error last_error(errc code) const {
		return { code, static_cast<size_t>(read_), error_msg_ };
	}

	[[nodiscard]] status read_enum_dyn(std::string&, bool& got_name, int64_t& sv, uint64_t& uv, uint8_t w, bool is_signed, bool is_bool) {
		got_name = false;
		if (is_bool) {
			bool b = false;
			if (auto r = read_bool(b); !r) return r;
			uv = b ? 1 : 0;
			return {};
		}
		if (is_signed) {
			switch (w) {
			case 1: { int8_t t = 0; auto r = read_int(t); sv = t; return r; }
			case 2: { int16_t t = 0; auto r = read_int(t); sv = t; return r; }
			case 4: { int32_t t = 0; auto r = read_int(t); sv = t; return r; }
			default: return read_int(sv);
			}
		}
		switch (w) {
		case 1: { uint8_t t = 0; auto r = read_int(t); uv = t; return r; }
		case 2: { uint16_t t = 0; auto r = read_int(t); uv = t; return r; }
		case 4: { uint32_t t = 0; auto r = read_int(t); uv = t; return r; }
		default: return read_int(uv);
		}
	}

	template<typename Fn>
	[[nodiscard]] status read_optional_dyn(bool& has, Fn&& read_val) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		if (auto r = read_bool(has); !r) return r;
		if (!has) return {};
		any_decoder sub(*this);
		return read_val(sub);
	}

	template<typename Fn>
	[[nodiscard]] status read_variant_dyn(size_t count, Fn&& read_alt) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		uint64_t idx = 0;
		if (auto r = read_varint(idx); !r) return r;
		if (idx >= count) return fail(errc::invalid_format, "variant index out of range");
		any_decoder sub(*this);
		return read_alt(static_cast<size_t>(idx), sub);
	}

	template<typename Fn>
	[[nodiscard]] status read_fixed_array_dyn(size_t count, Fn&& read_elem) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		any_decoder sub(*this);
		for (size_t i = 0; i < count; ++i)
			if (auto r = read_elem(i, sub); !r) return r;
		return {};
	}

	template<typename Fn>
	[[nodiscard]] status read_tuple_dyn(size_t count, Fn&& read_elem) {
		return read_fixed_array_dyn(count, std::forward<Fn>(read_elem));
	}

	template<typename Fn>
	[[nodiscard]] status read_sequence_dyn(size_t elem_size, Fn&& push_elem) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		uint64_t len = 0;
		if (auto r = read_varint(len); !r) return r;
		if (auto r = consume_alloc_elements(len, elem_size); !r) return r;
		any_decoder sub(*this);
		for (uint64_t i = 0; i < len; ++i)
			if (auto r = push_elem(sub); !r) return r;
		return {};
	}

	template<typename SFn, typename KFn, typename VFn>
	[[nodiscard]] status read_map_dyn(bool, size_t entry_size, SFn&&, KFn&& read_key, VFn&& read_val) {
		return read_sequence_dyn(entry_size, [&](any_decoder& sub) -> status {
			if (auto r = read_key(sub); !r) return r;
			return read_val(sub);
		});
	}

	template<typename Fn>
	[[nodiscard]] status read_struct_dyn(std::span<const std::string_view> names, std::span<const bool>, Fn&& read_field) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		any_decoder sub(*this);
		for (size_t i = 0; i < names.size(); ++i)
			if (auto r = read_field(i, sub); !r) return r;
		return {};
	}

	template<typename Fn>
	[[nodiscard]] status read_any(Fn&& on_any) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		bool has = false;
		if (auto r = read_bool(has); !r) return r;
		if (!has) return {};
		uint64_t hash = 0;
		if (auto r = read_int(hash); !r) return r;
		std::vector<std::byte> payload;
		if (auto r = read_bytes(payload); !r) return r;
		io::span_reader sr(payload);
		binary_decoder<io::span_reader> inner(sr, remaining_alloc_, max_depth_ > depth_ ? max_depth_ - depth_ : 0);
		any_decoder sub(inner);
		if (auto r = on_any(std::string_view{}, hash, sub); !r)
			return fail(r.error(), inner.last_error(r.error()).message);
		if (sr.remaining() != 0)
			return fail(errc::invalid_format, "trailing data in any payload");
		return {};
	}

private:
	status enter_depth() {
		if (++depth_ > max_depth_) {
			--depth_;
			return fail(errc::limit_exceeded, "maximum binary nesting depth exceeded");
		}
		return {};
	}

	status consume_alloc(uint64_t bytes) {
		if (bytes > remaining_alloc_)
			return fail(errc::limit_exceeded, "allocation budget exceeded");
		remaining_alloc_ -= static_cast<size_t>(bytes);
		return {};
	}

	status consume_alloc_elements(uint64_t count, size_t elem_bytes) {
		if (elem_bytes == 0) elem_bytes = 1;
		if (count > remaining_alloc_ / elem_bytes)
			return fail(errc::limit_exceeded, "allocation budget exceeded");
		remaining_alloc_ -= static_cast<size_t>(count) * elem_bytes;
		return {};
	}

	template<typename Container>
	status read_chunked(Container& out, size_t total) {
		out.clear();
		constexpr size_t kChunk = 64ull << 10;
		while (out.size() < total) {
			size_t prev = out.size();
			size_t step = (total - prev) < kChunk ? (total - prev) : kChunk;
			out.resize(prev + step);
			if (auto r = read_raw({ reinterpret_cast<std::byte*>(out.data() + prev), step }); !r)
				return r;
		}
		return {};
	}

	template<size_t I, typename... Ts>
	status read_variant_alt(std::variant<Ts...>& var) {
		using Alt = std::variant_alternative_t<I, std::variant<Ts...>>;
		Alt val{};
		if (auto r = deserialize(*this, val); !r) return r;
		var.template emplace<I>(std::move(val));
		return {};
	}

	status fail(errc code, std::string msg) {
		error_msg_ = std::move(msg);
		return std::unexpected(code);
	}

	R& reader_;
	size_t remaining_alloc_;
	int max_depth_;
	int depth_ = 0;
	uint64_t read_ = 0;
	std::string error_msg_;
};

template<typename T>
[[nodiscard]] result<> write_binary(io::ByteWriter auto& writer, const T& value, binary_options opt = {}) {
	binary_encoder enc(writer);
	uint8_t flags = opt.embed_schema ? detail::kBinaryFlagSchema : 0;
	if (auto r = enc.write_raw(detail::kBinaryMagic); !r) return std::unexpected(enc.last_error(r.error()));
	if (auto r = enc.write_int(detail::kBinaryVersion); !r) return std::unexpected(enc.last_error(r.error()));
	if (auto r = enc.write_int(flags); !r) return std::unexpected(enc.last_error(r.error()));

	if (auto r = serialize(enc, value); !r)
		return std::unexpected(enc.last_error(r.error()));

	if (opt.embed_schema) {
		uint64_t schema_offset = enc.bytes_written();
		auto sc = schema_of<T>();
		if (auto r = serialize(enc, sc); !r)
			return std::unexpected(enc.last_error(r.error()));
		if (auto r = enc.write_int(schema_offset); !r)
			return std::unexpected(enc.last_error(r.error()));
		if (auto r = enc.write_int(schema_hash_of<T>()); !r)
			return std::unexpected(enc.last_error(r.error()));
		if (auto r = enc.write_raw(detail::kBinaryMagic); !r)
			return std::unexpected(enc.last_error(r.error()));
	}
	return {};
}

template<typename T>
[[nodiscard]] result<T> read_binary(io::ByteReader auto& reader, binary_options opt = {}) {
	binary_decoder dec(reader, opt.max_allocation_bytes, opt.max_depth);
	std::array<std::byte, 4> magic{};
	uint8_t version = 0;
	uint8_t flags = 0;
	if (auto r = dec.read_raw(magic); !r) return std::unexpected(dec.last_error(r.error()));
	if (magic != detail::kBinaryMagic)
		return std::unexpected(error{ errc::invalid_format, 0, "invalid binary magic" });
	if (auto r = dec.read_int(version); !r) return std::unexpected(dec.last_error(r.error()));
	if (version != detail::kBinaryVersion)
		return std::unexpected(error{ errc::invalid_format, 4, "unsupported binary version" });
	if (auto r = dec.read_int(flags); !r) return std::unexpected(dec.last_error(r.error()));

	T value{};
	if (auto r = deserialize(dec, value); !r)
		return std::unexpected(dec.last_error(r.error()));

	if ((flags & detail::kBinaryFlagSchema) != 0) {
		uint64_t actual_schema_offset = dec.bytes_read();
		schema sc{};
		if (auto r = deserialize(dec, sc); !r)
			return std::unexpected(dec.last_error(r.error()));
		uint64_t schema_offset = 0;
		uint64_t schema_hash = 0;
		std::array<std::byte, 4> tail_magic{};
		if (auto r = dec.read_int(schema_offset); !r) return std::unexpected(dec.last_error(r.error()));
		if (auto r = dec.read_int(schema_hash); !r) return std::unexpected(dec.last_error(r.error()));
		if (auto r = dec.read_raw(tail_magic); !r) return std::unexpected(dec.last_error(r.error()));
		if (tail_magic != detail::kBinaryMagic)
			return std::unexpected(error{ errc::invalid_format, static_cast<size_t>(dec.bytes_read()), "invalid trailer magic" });
		if (schema_offset != actual_schema_offset)
			return std::unexpected(error{ errc::invalid_format, static_cast<size_t>(dec.bytes_read()), "schema offset mismatch" });
		if (schema_hash != schema_hash_of<T>())
			return std::unexpected(error{ errc::schema_mismatch, static_cast<size_t>(dec.bytes_read()), "schema hash mismatch" });
	}
	return value;
}

template<typename T>
[[nodiscard]] result<std::vector<std::byte>> to_binary(const T& value, binary_options opt = {}) {
	io::buffer_writer bw(256);
	if (auto r = write_binary(bw, value, opt); !r)
		return std::unexpected(std::move(r.error()));
	return bw.take();
}

template<typename T>
[[nodiscard]] result<T> from_binary(std::span<const std::byte> data, binary_options opt = {}) {
	io::span_reader sr(data);
	return read_binary<T>(sr, opt);
}

[[nodiscard]] inline result<schema> read_binary_schema(std::span<const std::byte> data, binary_options opt = {}) {
	if (data.size() < 26)
		return std::unexpected(error{ errc::eof, 0, "binary document too small" });
	if (std::memcmp(data.data(), detail::kBinaryMagic.data(), 4) != 0)
		return std::unexpected(error{ errc::invalid_format, 0, "invalid binary magic" });
	if (static_cast<uint8_t>(data[4]) != detail::kBinaryVersion)
		return std::unexpected(error{ errc::invalid_format, 4, "unsupported binary version" });
	if ((static_cast<uint8_t>(data[5]) & detail::kBinaryFlagSchema) == 0)
		return std::unexpected(error{ errc::schema_mismatch, 5, "binary document has no embedded schema" });
	if (std::memcmp(data.data() + data.size() - 4, detail::kBinaryMagic.data(), 4) != 0)
		return std::unexpected(error{ errc::invalid_format, data.size() - 4, "invalid trailer magic" });

	uint64_t schema_offset = 0;
	std::memcpy(&schema_offset, data.data() + data.size() - 20, sizeof(uint64_t));
	schema_offset = detail::from_little_endian(schema_offset);
	if (schema_offset < 6 || schema_offset >= data.size() - 20)
		return std::unexpected(error{ errc::invalid_format, data.size() - 20, "invalid schema offset" });

	io::span_reader sr(data.subspan(static_cast<size_t>(schema_offset), data.size() - 20 - static_cast<size_t>(schema_offset)));
	binary_decoder dec(sr, opt.max_allocation_bytes, opt.max_depth);
	schema sc{};
	if (auto r = deserialize(dec, sc); !r)
		return std::unexpected(dec.last_error(r.error()));
	if (sr.remaining() != 0)
		return std::unexpected(error{ errc::invalid_format, static_cast<size_t>(schema_offset + dec.bytes_read()), "trailing bytes in schema region" });
	if (sc.root_type_id >= sc.types.size())
		return std::unexpected(error{ errc::invalid_format, static_cast<size_t>(schema_offset), "invalid schema root type id" });
	return sc;
}

}
