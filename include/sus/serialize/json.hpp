#pragma once

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "../core/scope_guard.hpp"
#include "core.hpp"

namespace spaceless::ser {

struct json_options {
	bool pretty = false;
	int indent = 2;
	bool ignore_unknown_fields = true;
	bool allow_missing_fields = false;
	int max_depth = 128;
};

template<io::ByteWriter W>
class json_encoder {
public:
	explicit json_encoder(W& writer, json_options opt = {}) noexcept
		: writer_(writer), opt_(opt) {}

	[[nodiscard]] status write_raw(std::string_view sv) {
		if (sv.empty()) return {};
		if (auto r = writer_.write(io::as_bytes(sv)); !r)
			return fail(detail::from_io_errc(r.error()), "write failed");
		written_ += sv.size();
		return {};
	}

	[[nodiscard]] status write_char(char c) {
		return write_raw({ &c, 1 });
	}

	[[nodiscard]] status write_bool(bool v) {
		return write_raw(v ? "true" : "false");
	}

	template<std::integral T>
	[[nodiscard]] status write_int(T v) {
		char buf[32];
		auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), v);
		if (ec != std::errc{}) return fail(errc::invalid_format, "int format failed");
		return write_raw({ buf, static_cast<size_t>(p - buf) });
	}

	template<std::floating_point T>
	[[nodiscard]] status write_float(T v) {
		if (!std::isfinite(v))
			return fail(errc::invalid_format, "non-finite float in JSON");
		char buf[64];
		auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), v);
		if (ec != std::errc{}) return fail(errc::invalid_format, "float format failed");
		return write_raw({ buf, static_cast<size_t>(p - buf) });
	}

	template<Enum E>
	[[nodiscard]] status write_enum(E v) {
		if constexpr (BitFlags<E>) {
			auto s = enum_flags_name(v);
			if (!s.empty()) return write_string(s);
		}
		else {
			auto s = enum_name(v);
			if (!s.empty()) return write_string(s);
		}
		return write_int(std::to_underlying(v));
	}

	[[nodiscard]] status write_string(std::string_view sv) {
		if (auto r = write_char('"'); !r) return r;
		size_t chunk_start = 0;
		auto flush_chunk = [&](size_t end) -> status {
			if (end > chunk_start) {
				if (auto r = write_raw(sv.substr(chunk_start, end - chunk_start)); !r) return r;
			}
			chunk_start = end + 1;
			return {};
		};
		for (size_t i = 0; i < sv.size(); ++i) {
			unsigned char c = static_cast<unsigned char>(sv[i]);
			if (c == '"' || c == '\\' || c < 0x20) {
				if (auto r = flush_chunk(i); !r) return r;
				switch (c) {
				case '"':  if (auto r = write_raw("\\\""); !r) return r; break;
				case '\\': if (auto r = write_raw("\\\\"); !r) return r; break;
				case '\b': if (auto r = write_raw("\\b"); !r) return r; break;
				case '\f': if (auto r = write_raw("\\f"); !r) return r; break;
				case '\n': if (auto r = write_raw("\\n"); !r) return r; break;
				case '\r': if (auto r = write_raw("\\r"); !r) return r; break;
				case '\t': if (auto r = write_raw("\\t"); !r) return r; break;
				default: {
					char hex[7];
					std::snprintf(hex, sizeof(hex), "\\u%04x", c);
					if (auto r = write_raw({ hex, 6 }); !r) return r;
					break;
				}
				}
			}
		}
		if (chunk_start < sv.size())
			if (auto r = write_raw(sv.substr(chunk_start)); !r) return r;
		return write_char('"');
	}

	[[nodiscard]] status write_bytes(const std::vector<std::byte>& v) {
		if (auto r = write_char('['); !r) return r;
		for (size_t i = 0; i < v.size(); ++i) {
			if (i > 0) if (auto r = write_char(','); !r) return r;
			if (auto r = write_int(static_cast<uint8_t>(v[i])); !r) return r;
		}
		return write_char(']');
	}

	template<typename T>
	[[nodiscard]] status write_optional(const std::optional<T>& opt) {
		if (!opt) return write_raw("null");
		return serialize(*this, *opt);
	}

	template<typename... Ts>
	[[nodiscard]] status write_variant(const std::variant<Ts...>& var) {
		if (var.valueless_by_exception())
			return fail(errc::invalid_format, "valueless variant");
		if (auto r = write_raw("{\"index\":"); !r) return r;
		if (opt_.pretty) if (auto r = write_char(' '); !r) return r;
		if (auto r = write_int(var.index()); !r) return r;
		if (auto r = write_raw(",\"value\":"); !r) return r;
		if (opt_.pretty) if (auto r = write_char(' '); !r) return r;
		if (auto r = std::visit([&](const auto& alt) { return serialize(*this, alt); }, var); !r) return r;
		return write_char('}');
	}

	template<typename T, size_t N>
	[[nodiscard]] status write_fixed_array(const std::array<T, N>& arr) {
		return write_sequence(arr);
	}

	template<typename Tuple>
	[[nodiscard]] status write_tuple(const Tuple& t) {
		if (auto r = write_char('['); !r) return r;
		status res;
		bool first = true;
		std::apply([&](const auto&... elems) {
			(([&] {
				if (!res) return;
				if (!first) res = write_raw(opt_.pretty ? ", " : ",");
				first = false;
				if (res) res = serialize(*this, elems);
			}()), ...);
		}, t);
		if (!res) return res;
		return write_char(']');
	}

	template<typename Map>
	[[nodiscard]] status write_map(const Map& m) {
		using K = typename Map::key_type;
		if constexpr (detail::StringLike<K>) {
			if (auto r = write_char('{'); !r) return r;
			if (!std::ranges::empty(m)) {
				++depth_;
				bool first = true;
				for (const auto& [k, v] : m) {
					if (!first) if (auto r = write_char(','); !r) return r;
					first = false;
					if (auto r = write_newline_indent(); !r) return r;
					if (auto r = write_string(k); !r) return r;
					if (auto r = write_raw(opt_.pretty ? ": " : ":"); !r) return r;
					if (auto r = serialize(*this, v); !r) return r;
				}
				--depth_;
				if (auto r = write_newline_indent(); !r) return r;
			}
			return write_char('}');
		}
		else {
			if (auto r = write_char('['); !r) return r;
			bool first = true;
			for (const auto& [k, v] : m) {
				if (!first) if (auto r = write_char(','); !r) return r;
				first = false;
				if (auto r = write_char('['); !r) return r;
				if (auto r = serialize(*this, k); !r) return r;
				if (auto r = write_char(','); !r) return r;
				if (auto r = serialize(*this, v); !r) return r;
				if (auto r = write_char(']'); !r) return r;
			}
			return write_char(']');
		}
	}

	template<typename Seq>
	[[nodiscard]] status write_sequence(const Seq& seq) {
		if (auto r = write_char('['); !r) return r;
		if (!std::ranges::empty(seq)) {
			++depth_;
			bool first = true;
			for (const auto& elem : seq) {
				if (!first) if (auto r = write_char(','); !r) return r;
				first = false;
				if (auto r = write_newline_indent(); !r) return r;
				if (auto r = serialize(*this, elem); !r) return r;
			}
			--depth_;
			if (auto r = write_newline_indent(); !r) return r;
		}
		return write_char(']');
	}

	template<typename T>
	[[nodiscard]] status write_struct(const T& obj) {
		if (auto r = write_char('{'); !r) return r;
		if constexpr (field_count<T>() > 0) {
			++depth_;
			status res;
			bool first = true;
			for_each_field(obj, [&](auto info, const auto& field) {
				if (!res) return;
				if (!first) res = write_char(',');
				first = false;
				if (res) res = write_newline_indent();
				if (res) res = write_string(info.name);
				if (res) res = write_raw(opt_.pretty ? ": " : ":");
				if (res) res = serialize(*this, field);
			});
			if (!res) return res;
			--depth_;
			if (auto r = write_newline_indent(); !r) return r;
		}
		return write_char('}');
	}

	[[nodiscard]] status write_bytes_dyn(std::span<const std::byte> v) {
		if (auto r = write_char('['); !r) return r;
		for (size_t i = 0; i < v.size(); ++i) {
			if (i > 0) if (auto r = write_char(','); !r) return r;
			if (auto r = write_int(static_cast<uint8_t>(v[i])); !r) return r;
		}
		return write_char(']');
	}

	[[nodiscard]] status write_enum_dyn(std::string_view name, int64_t sv, uint64_t uv, uint8_t, bool is_signed, bool) {
		if (!name.empty()) return write_string(name);
		return is_signed ? write_int(sv) : write_int(uv);
	}

	template<typename Fn>
	[[nodiscard]] status write_optional_dyn(bool has, Fn&& write_val) {
		if (!has) return write_raw("null");
		any_encoder sub(*this);
		return write_val(sub);
	}

	template<typename Fn>
	[[nodiscard]] status write_variant_dyn(size_t idx, bool valueless, Fn&& write_val) {
		if (valueless) return fail(errc::invalid_format, "valueless variant");
		if (auto r = write_raw("{\"index\":"); !r) return r;
		if (opt_.pretty) if (auto r = write_char(' '); !r) return r;
		if (auto r = write_int(idx); !r) return r;
		if (auto r = write_raw(",\"value\":"); !r) return r;
		if (opt_.pretty) if (auto r = write_char(' '); !r) return r;
		any_encoder sub(*this);
		if (auto r = write_val(sub); !r) return r;
		return write_char('}');
	}

	template<typename Fn>
	[[nodiscard]] status write_fixed_array_dyn(size_t count, Fn&& write_elem) {
		if (auto r = write_char('['); !r) return r;
		if (count > 0) {
			++depth_;
			any_encoder sub(*this);
			for (size_t i = 0; i < count; ++i) {
				if (i > 0) if (auto r = write_char(','); !r) return r;
				if (auto r = write_newline_indent(); !r) return r;
				if (auto r = write_elem(i, sub); !r) return r;
			}
			--depth_;
			if (auto r = write_newline_indent(); !r) return r;
		}
		return write_char(']');
	}

	template<typename Fn>
	[[nodiscard]] status write_tuple_dyn(size_t count, Fn&& write_elem) {
		if (auto r = write_char('['); !r) return r;
		any_encoder sub(*this);
		for (size_t i = 0; i < count; ++i) {
			if (i > 0) if (auto r = write_raw(opt_.pretty ? ", " : ","); !r) return r;
			if (auto r = write_elem(i, sub); !r) return r;
		}
		return write_char(']');
	}

	template<typename Fn>
	[[nodiscard]] status write_sequence_dyn(size_t count, Fn&& write_next) {
		if (auto r = write_char('['); !r) return r;
		if (count > 0) {
			++depth_;
			any_encoder sub(*this);
			for (size_t i = 0; i < count; ++i) {
				if (i > 0) if (auto r = write_char(','); !r) return r;
				if (auto r = write_newline_indent(); !r) return r;
				if (auto r = write_next(sub); !r) return r;
			}
			--depth_;
			if (auto r = write_newline_indent(); !r) return r;
		}
		return write_char(']');
	}

	template<typename KFn, typename VFn>
	[[nodiscard]] status write_map_dyn(size_t count, bool string_keys, KFn&& write_key, VFn&& write_val) {
		any_encoder sub(*this);
		if (string_keys) {
			if (auto r = write_char('{'); !r) return r;
			if (count > 0) {
				++depth_;
				for (size_t i = 0; i < count; ++i) {
					if (i > 0) if (auto r = write_char(','); !r) return r;
					if (auto r = write_newline_indent(); !r) return r;
					if (auto r = write_key(sub); !r) return r;
					if (auto r = write_raw(opt_.pretty ? ": " : ":"); !r) return r;
					if (auto r = write_val(sub); !r) return r;
				}
				--depth_;
				if (auto r = write_newline_indent(); !r) return r;
			}
			return write_char('}');
		}
		if (auto r = write_char('['); !r) return r;
		for (size_t i = 0; i < count; ++i) {
			if (i > 0) if (auto r = write_char(','); !r) return r;
			if (auto r = write_char('['); !r) return r;
			if (auto r = write_key(sub); !r) return r;
			if (auto r = write_char(','); !r) return r;
			if (auto r = write_val(sub); !r) return r;
			if (auto r = write_char(']'); !r) return r;
		}
		return write_char(']');
	}

	template<typename Fn>
	[[nodiscard]] status write_struct_dyn(std::string_view, std::span<const std::string_view> names, Fn&& write_field) {
		if (auto r = write_char('{'); !r) return r;
		if (!names.empty()) {
			++depth_;
			any_encoder sub(*this);
			for (size_t i = 0; i < names.size(); ++i) {
				if (i > 0) if (auto r = write_char(','); !r) return r;
				if (auto r = write_newline_indent(); !r) return r;
				if (auto r = write_string(names[i]); !r) return r;
				if (auto r = write_raw(opt_.pretty ? ": " : ":"); !r) return r;
				if (auto r = write_field(i, sub); !r) return r;
			}
			--depth_;
			if (auto r = write_newline_indent(); !r) return r;
		}
		return write_char('}');
	}

	template<typename Fn>
	[[nodiscard]] status write_any(bool has, std::string_view type_name, uint64_t, bool can_encode, Fn&& write_val) {
		if (!has) return write_raw("null");
		if (!can_encode) return fail(errc::unknown_type, "type inside any is not serializable");
		if (auto r = write_raw("{\"$type\":"); !r) return r;
		if (auto r = write_string(type_name); !r) return r;
		if (auto r = write_raw(",\"$value\":"); !r) return r;
		any_encoder sub(*this);
		if (auto r = write_val(sub); !r) return r;
		return write_char('}');
	}

	[[nodiscard]] const json_options& options() const noexcept { return opt_; }

	[[nodiscard]] error last_error(errc code) const {
		return { code, static_cast<size_t>(written_), error_msg_ };
	}

private:
	status write_newline_indent() {
		if (!opt_.pretty) return {};
		return detail::write_indent(*this, depth_, opt_.indent);
	}

	status fail(errc code, std::string msg) {
		error_msg_ = std::move(msg);
		return std::unexpected(code);
	}

	W& writer_;
	json_options opt_;
	int depth_ = 0;
	uint64_t written_ = 0;
	std::string error_msg_;
};

template<io::ByteReader R>
class json_decoder {
public:
	explicit json_decoder(R& reader, json_options opt = {}) noexcept
		: reader_(reader), opt_(opt) {}

	[[nodiscard]] status read_bool(bool& v) {
		if (auto r = skip_ws(); !r) return r;
		auto c = peek_char();
		if (!c) return std::unexpected(c.error());
		if (*c == 't') {
			if (auto r = expect_literal("true"); !r) return r;
			v = true;
			return {};
		}
		if (*c == 'f') {
			if (auto r = expect_literal("false"); !r) return r;
			v = false;
			return {};
		}
		return fail(errc::type_mismatch, "expected boolean");
	}

	template<std::integral T>
	[[nodiscard]] status read_int(T& v) {
		std::string tok;
		if (auto r = read_number_token(tok); !r) return r;
		auto [p, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), v);
		if (ec != std::errc{} || p != tok.data() + tok.size())
			return fail(errc::type_mismatch, "invalid integer");
		return {};
	}

	template<std::floating_point T>
	[[nodiscard]] status read_float(T& v) {
		std::string tok;
		if (auto r = read_number_token(tok); !r) return r;
		auto [p, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), v);
		if (ec != std::errc{} || p != tok.data() + tok.size())
			return fail(errc::type_mismatch, "invalid float");
		return {};
	}

	template<Enum E>
	[[nodiscard]] status read_enum(E& v) {
		if (auto r = skip_ws(); !r) return r;
		auto c = peek_char();
		if (!c) return std::unexpected(c.error());
		if (*c == '"') {
			std::string s;
			if (auto r = read_string(s); !r) return r;
			if constexpr (BitFlags<E>) {
				auto e = enum_flags_cast<E>(s);
				if (!e) return fail(errc::invalid_format, "unknown enum flags");
				v = *e;
				return {};
			}
			else {
				auto e = enum_cast<E>(s);
				if (!e) return fail(errc::invalid_format, "unknown enum value");
				v = *e;
				return {};
			}
		}
		std::underlying_type_t<E> raw{};
		if (auto r = read_int(raw); !r) return r;
		if constexpr (!std::is_scoped_enum_v<E>) {
			auto e = enum_cast<E>(raw);
			if (!e) return fail(errc::invalid_format, "unknown enum value");
			v = *e;
			return {};
		}
		v = static_cast<E>(raw);
		return {};
	}

	[[nodiscard]] status read_string(std::string& out) {
		if (auto r = skip_ws(); !r) return r;
		if (auto r = expect_char('"'); !r) return r;
		out.clear();
		while (true) {
			auto c = next_char();
			if (!c) return std::unexpected(c.error());
			if (*c == '"') return {};
			if (*c == '\\') {
				auto esc = next_char();
				if (!esc) return std::unexpected(esc.error());
				switch (*esc) {
				case '"':  out.push_back('"'); break;
				case '\\': out.push_back('\\'); break;
				case '/':  out.push_back('/'); break;
				case 'b':  out.push_back('\b'); break;
				case 'f':  out.push_back('\f'); break;
				case 'n':  out.push_back('\n'); break;
				case 'r':  out.push_back('\r'); break;
				case 't':  out.push_back('\t'); break;
				case 'u': {
					uint32_t cp = 0;
					if (auto r = read_hex4(cp); !r) return r;
					if (cp >= 0xD800 && cp <= 0xDBFF) {
						if (auto r = expect_literal("\\u"); !r) return r;
						uint32_t low = 0;
						if (auto r = read_hex4(low); !r) return r;
						if (low < 0xDC00 || low > 0xDFFF)
							return fail(errc::invalid_format, "invalid UTF-16 surrogate pair");
						cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
					}
					else if (cp >= 0xDC00 && cp <= 0xDFFF)
						return fail(errc::invalid_format, "unexpected lone UTF-16 low surrogate");
					append_utf8(out, cp);
					break;
				}
				default: return fail(errc::invalid_format, "invalid escape sequence");
				}
			}
			else if (static_cast<unsigned char>(*c) < 0x20)
				return fail(errc::invalid_format, "unescaped control character");
			else
				out.push_back(*c);
		}
	}

	[[nodiscard]] status read_bytes(std::vector<std::byte>& v) {
		v.clear();
		return read_array([&] -> status {
			uint8_t b = 0;
			if (auto r = read_int(b); !r) return r;
			v.push_back(static_cast<std::byte>(b));
			return {};
		});
	}

	template<typename T>
	[[nodiscard]] status read_optional(std::optional<T>& opt) {
		if (auto r = skip_ws(); !r) return r;
		auto c = peek_char();
		if (!c) return std::unexpected(c.error());
		if (*c == 'n') {
			if (auto r = expect_literal("null"); !r) return r;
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
		std::optional<size_t> idx;
		bool got_value = false;
		std::optional<std::string> deferred_value;
		auto r = read_object_members([&](const std::string& key) -> status {
			if (key == "index") {
				if (idx) return fail(errc::invalid_format, "duplicate variant index");
				size_t i = 0;
				if (auto r2 = read_int(i); !r2) return r2;
				if (i >= sizeof...(Ts)) return fail(errc::invalid_format, "variant index out of range");
				idx = i;
				return {};
			}
			if (key == "value") {
				if (got_value || deferred_value)
					return fail(errc::invalid_format, "duplicate variant value");
				if (idx) {
					status res;
					detail::dispatch_index<sizeof...(Ts)>(*idx, [&](auto I) {
						res = read_variant_alt<I.value>(var);
					});
					if (!res) return res;
					got_value = true;
				}
				else {
					std::string raw;
					if (auto r2 = capture_value(raw); !r2) return r2;
					deferred_value = std::move(raw);
				}
				return {};
			}
			return skip_value();
		});
		if (!r) return r;
		if (!idx)
			return fail(errc::missing_field, "incomplete variant object");
		if (!got_value && deferred_value) {
			io::span_reader sr(*deferred_value);
			json_options sub_opt = opt_;
			sub_opt.max_depth = opt_.max_depth > depth_ ? opt_.max_depth - depth_ : 0;
			json_decoder<io::span_reader> sub(sr, sub_opt);
			status res;
			detail::dispatch_index<sizeof...(Ts)>(*idx, [&](auto I) {
				res = sub.template read_variant_alt<I.value>(var);
			});
			if (!res) return fail(res.error(), sub.last_error(res.error()).message);
			if (auto e = sub.ensure_eof(); !e) return fail(e.error(), "trailing data in variant value");
			got_value = true;
		}
		if (!got_value)
			return fail(errc::missing_field, "incomplete variant object");
		return {};
	}

	template<typename T, size_t N>
	[[nodiscard]] status read_fixed_array(std::array<T, N>& arr) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		if (auto r = skip_ws(); !r) return r;
		if (auto r = expect_char('['); !r) return r;
		for (size_t i = 0; i < N; ++i) {
			if (i > 0) {
				if (auto r = skip_ws(); !r) return r;
				if (auto r = expect_char(','); !r) return r;
			}
			if (auto r = deserialize(*this, arr[i]); !r) return r;
		}
		if (auto r = skip_ws(); !r) return r;
		return expect_char(']');
	}

	template<typename Tuple>
	[[nodiscard]] status read_tuple(Tuple& t) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		if (auto r = skip_ws(); !r) return r;
		if (auto r = expect_char('['); !r) return r;
		status res;
		bool first = true;
		std::apply([&](auto&... elems) {
			(([&] {
				if (!res) return;
				if (!first) {
					res = skip_ws();
					if (res) res = expect_char(',');
				}
				first = false;
				if (res) res = deserialize(*this, elems);
			}()), ...);
		}, t);
		if (!res) return res;
		if (auto r = skip_ws(); !r) return r;
		return expect_char(']');
	}

	template<typename Map>
	[[nodiscard]] status read_map(Map& m) {
		using K = typename Map::key_type;
		using V = typename Map::mapped_type;
		static_assert(!std::is_same_v<K, std::string_view>, "Cannot deserialize map with non-owning std::string_view key");
		m.clear();
		if constexpr (detail::StringLike<K>) {
			return read_object_members([&](std::string& key) -> status {
				V v{};
				if (auto r = deserialize(*this, v); !r) return r;
				m.emplace(std::move(key), std::move(v));
				return {};
			});
		}
		else {
			return read_array([&] -> status {
				if (auto r = skip_ws(); !r) return r;
				if (auto r = expect_char('['); !r) return r;
				K k{};
				V v{};
				if (auto r = deserialize(*this, k); !r) return r;
				if (auto r = skip_ws(); !r) return r;
				if (auto r = expect_char(','); !r) return r;
				if (auto r = deserialize(*this, v); !r) return r;
				if (auto r = skip_ws(); !r) return r;
				if (auto r = expect_char(']'); !r) return r;
				m.emplace(std::move(k), std::move(v));
				return {};
			});
		}
	}

	template<typename Set>
	[[nodiscard]] status read_set(Set& s) {
		using K = typename Set::key_type;
		static_assert(!std::is_same_v<K, std::string_view>, "Cannot deserialize set with non-owning std::string_view key");
		s.clear();
		return read_array([&] -> status {
			K elem{};
			if (auto r = deserialize(*this, elem); !r) return r;
			s.emplace(std::move(elem));
			return {};
		});
	}

	template<typename Seq>
	[[nodiscard]] status read_sequence(Seq& seq) {
		using E = std::ranges::range_value_t<Seq>;
		seq.clear();
		return read_array([&] -> status {
			E elem{};
			if (auto r = deserialize(*this, elem); !r) return r;
			seq.push_back(std::move(elem));
			return {};
		});
	}

	template<typename T>
	[[nodiscard]] status read_struct(T& obj) {
		constexpr size_t N = field_count<T>();
		std::array<bool, N> seen{};
		auto r = read_object_members([&](const std::string& key) -> status {
			bool matched = false;
			status res;
			for_each_field(obj, [&](auto info, auto& field) {
				if (!matched && info.name == key) {
					matched = true;
					seen[info.index] = true;
					res = deserialize(*this, field);
				}
			});
			if (!res) return res;
			if (!matched) {
				if (!opt_.ignore_unknown_fields)
					return fail(errc::unknown_field, "unknown field: " + key);
				return skip_value();
			}
			return {};
		});
		if (!r) return r;
		if (!opt_.allow_missing_fields) {
			status res;
			for_each_field_type<T>([&](auto info) {
				using FT = typename decltype(info)::type;
				if (res && !seen[info.index] && !info.is_omittable && !detail::is_optional<FT>::value)
					res = fail(errc::missing_field, "missing field: " + std::string(info.name));
			});
			if (!res) return res;
		}
		return {};
	}

	[[nodiscard]] status read_enum_dyn(std::string& name, bool& got_name, int64_t& sv, uint64_t& uv, uint8_t, bool is_signed, bool) {
		if (auto r = skip_ws(); !r) return r;
		auto c = peek_char();
		if (!c) return std::unexpected(c.error());
		if (*c == '"') {
			got_name = true;
			return read_string(name);
		}
		got_name = false;
		return is_signed ? read_int(sv) : read_int(uv);
	}

	template<typename Fn>
	[[nodiscard]] status read_optional_dyn(bool& has, Fn&& read_val) {
		if (auto r = skip_ws(); !r) return r;
		auto c = peek_char();
		if (!c) return std::unexpected(c.error());
		if (*c == 'n') {
			if (auto r = expect_literal("null"); !r) return r;
			has = false;
			return {};
		}
		has = true;
		any_decoder sub(*this);
		return read_val(sub);
	}

	template<typename Fn>
	[[nodiscard]] status read_variant_dyn(size_t count, Fn&& read_alt) {
		std::optional<size_t> idx;
		bool got_value = false;
		std::optional<std::string> deferred_value;
		auto r = read_object_members([&](const std::string& key) -> status {
			if (key == "index") {
				if (idx) return fail(errc::invalid_format, "duplicate variant index");
				size_t i = 0;
				if (auto r2 = read_int(i); !r2) return r2;
				if (i >= count) return fail(errc::invalid_format, "variant index out of range");
				idx = i;
				return {};
			}
			if (key == "value") {
				if (got_value || deferred_value)
					return fail(errc::invalid_format, "duplicate variant value");
				if (idx) {
					any_decoder sub(*this);
					if (auto r2 = read_alt(*idx, sub); !r2) return r2;
					got_value = true;
				}
				else {
					std::string raw;
					if (auto r2 = capture_value(raw); !r2) return r2;
					deferred_value = std::move(raw);
				}
				return {};
			}
			return skip_value();
		});
		if (!r) return r;
		if (!idx) return fail(errc::missing_field, "incomplete variant object");
		if (!got_value && deferred_value) {
			io::span_reader sr(*deferred_value);
			json_options sub_opt = opt_;
			sub_opt.max_depth = opt_.max_depth > depth_ ? opt_.max_depth - depth_ : 0;
			json_decoder<io::span_reader> inner(sr, sub_opt);
			any_decoder sub(inner);
			if (auto r2 = read_alt(*idx, sub); !r2)
				return fail(r2.error(), inner.last_error(r2.error()).message);
			if (auto e = inner.ensure_eof(); !e) return fail(e.error(), "trailing data in variant value");
			got_value = true;
		}
		if (!got_value) return fail(errc::missing_field, "incomplete variant object");
		return {};
	}

	template<typename Fn>
	[[nodiscard]] status read_fixed_array_dyn(size_t count, Fn&& read_elem) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		if (auto r = skip_ws(); !r) return r;
		if (auto r = expect_char('['); !r) return r;
		any_decoder sub(*this);
		for (size_t i = 0; i < count; ++i) {
			if (i > 0) {
				if (auto r = skip_ws(); !r) return r;
				if (auto r = expect_char(','); !r) return r;
			}
			if (auto r = read_elem(i, sub); !r) return r;
		}
		if (auto r = skip_ws(); !r) return r;
		return expect_char(']');
	}

	template<typename Fn>
	[[nodiscard]] status read_tuple_dyn(size_t count, Fn&& read_elem) {
		return read_fixed_array_dyn(count, std::forward<Fn>(read_elem));
	}

	template<typename Fn>
	[[nodiscard]] status read_sequence_dyn(size_t, Fn&& push_elem) {
		any_decoder sub(*this);
		return read_array([&] -> status { return push_elem(sub); });
	}

	template<typename SFn, typename KFn, typename VFn>
	[[nodiscard]] status read_map_dyn(bool string_keys, size_t, SFn&& read_str_entry, KFn&& read_key, VFn&& read_val) {
		any_decoder sub(*this);
		if (string_keys)
			return read_object_members([&](const std::string& key) -> status { return read_str_entry(key, sub); });
		return read_array([&] -> status {
			if (auto r = enter_depth(); !r) return r;
			SCOPE_EXIT([&] { --depth_; });
			if (auto r = skip_ws(); !r) return r;
			if (auto r = expect_char('['); !r) return r;
			if (auto r = read_key(sub); !r) return r;
			if (auto r = skip_ws(); !r) return r;
			if (auto r = expect_char(','); !r) return r;
			if (auto r = read_val(sub); !r) return r;
			if (auto r = skip_ws(); !r) return r;
			return expect_char(']');
		});
	}

	template<typename Fn>
	[[nodiscard]] status read_struct_dyn(std::span<const std::string_view> names, std::span<const bool> opt_flags, Fn&& read_field) {
		std::vector<bool> seen(names.size(), false);
		any_decoder sub(*this);
		auto r = read_object_members([&](const std::string& key) -> status {
			for (size_t i = 0; i < names.size(); ++i) {
				if (names[i] == key) {
					seen[i] = true;
					return read_field(i, sub);
				}
			}
			if (!opt_.ignore_unknown_fields)
				return fail(errc::unknown_field, "unknown field: " + key);
			return skip_value();
		});
		if (!r) return r;
		if (!opt_.allow_missing_fields) {
			for (size_t i = 0; i < names.size(); ++i)
				if (!seen[i] && !opt_flags[i])
					return fail(errc::missing_field, "missing field: " + std::string(names[i]));
		}
		return {};
	}

	template<typename Fn>
	[[nodiscard]] status read_any(Fn&& on_any) {
		std::optional<std::pair<std::string, std::string>> env;
		if (auto r = read_any_envelope(env); !r) return r;
		if (!env) return {};
		io::span_reader sr(env->second);
		json_options sub_opt = opt_;
		sub_opt.max_depth = opt_.max_depth > depth_ ? opt_.max_depth - depth_ : 0;
		json_decoder<io::span_reader> inner(sr, sub_opt);
		any_decoder sub(inner);
		if (auto r = on_any(env->first, 0, sub); !r)
			return fail(r.error(), inner.last_error(r.error()).message);
		if (auto e = inner.ensure_eof(); !e)
			return fail(e.error(), "trailing data in any value");
		return {};
	}

	[[nodiscard]] status ensure_eof() {
		if (auto r = skip_ws(); !r) return r;
		auto c = peek_char();
		if (!c) {
			if (c.error() == errc::eof) return {};
			return std::unexpected(c.error());
		}
		return fail(errc::invalid_format, "trailing characters after JSON value");
	}

	[[nodiscard]] const json_options& options() const noexcept { return opt_; }

	[[nodiscard]] error last_error(errc code) const {
		return { code, static_cast<size_t>(pos_), error_msg_ };
	}

	template<size_t I, typename... Ts>
	status read_variant_alt(std::variant<Ts...>& var) {
		using Alt = std::variant_alternative_t<I, std::variant<Ts...>>;
		Alt val{};
		if (auto r = deserialize(*this, val); !r) return r;
		var.template emplace<I>(std::move(val));
		return {};
	}

private:
	status read_any_envelope(std::optional<std::pair<std::string, std::string>>& out) {
		if (auto r = skip_ws(); !r) return r;
		auto c = peek_char();
		if (!c) return std::unexpected(c.error());
		if (*c == 'n') {
			if (auto r = expect_literal("null"); !r) return r;
			out.reset();
			return {};
		}
		std::string type_name;
		std::string raw_value;
		bool got_type = false, got_value = false;
		auto r = read_object_members([&](const std::string& key) -> status {
			if (key == "$type") {
				if (got_type) return fail(errc::invalid_format, "duplicate $type");
				if (auto r2 = read_string(type_name); !r2) return r2;
				got_type = true;
				return {};
			}
			if (key == "$value") {
				if (got_value) return fail(errc::invalid_format, "duplicate $value");
				if (auto r2 = capture_value(raw_value); !r2) return r2;
				got_value = true;
				return {};
			}
			return skip_value();
		});
		if (!r) return r;
		if (!got_type || !got_value)
			return fail(errc::missing_field, "incomplete any object");
		out.emplace(std::move(type_name), std::move(raw_value));
		return {};
	}

	status enter_depth() {
		if (++depth_ > opt_.max_depth) {
			--depth_;
			return fail(errc::limit_exceeded, "maximum JSON nesting depth exceeded");
		}
		return {};
	}

	template<typename Fn>
	status read_array(Fn&& on_elem) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		if (auto r = skip_ws(); !r) return r;
		if (auto r = expect_char('['); !r) return r;
		if (auto r = skip_ws(); !r) return r;
		auto c = peek_char();
		if (!c) return std::unexpected(c.error());
		if (*c == ']') {
			(void)next_char();
			return {};
		}
		while (true) {
			if (auto r = on_elem(); !r) return r;
			if (auto r = skip_ws(); !r) return r;
			auto sep = next_char();
			if (!sep) return std::unexpected(sep.error());
			if (*sep == ']') return {};
			if (*sep != ',') return fail(errc::invalid_format, "expected ',' or ']'");
		}
	}

	template<typename Fn>
	status read_object_members(Fn&& on_field) {
		if (auto r = enter_depth(); !r) return r;
		SCOPE_EXIT([&] { --depth_; });
		if (auto r = skip_ws(); !r) return r;
		if (auto r = expect_char('{'); !r) return r;
		if (auto r = skip_ws(); !r) return r;
		auto c = peek_char();
		if (!c) return std::unexpected(c.error());
		if (*c == '}') {
			(void)next_char();
			return {};
		}
		while (true) {
			std::string key;
			if (auto r = read_string(key); !r) return r;
			if (auto r = skip_ws(); !r) return r;
			if (auto r = expect_char(':'); !r) return r;
			if (auto r = on_field(key); !r) return r;
			if (auto r = skip_ws(); !r) return r;
			auto sep = next_char();
			if (!sep) return std::unexpected(sep.error());
			if (*sep == '}') return {};
			if (*sep != ',') return fail(errc::invalid_format, "expected ',' or '}'");
		}
	}

	std::expected<char, errc> peek_char() {
		if (has_peek_) return peek_;
		std::byte b{};
		if (auto r = reader_.read_exact({ &b, 1 }); !r) {
			errc code = detail::from_io_errc(r.error());
			if (code == errc::eof)
				error_msg_ = "unexpected end of input";
			else
				error_msg_ = "read error";
			return std::unexpected(code);
		}
		peek_ = static_cast<char>(b);
		has_peek_ = true;
		return peek_;
	}

	std::expected<char, errc> next_char() {
		auto c = peek_char();
		if (c) {
			has_peek_ = false;
			++pos_;
		}
		return c;
	}

	status skip_ws() {
		while (true) {
			auto c = peek_char();
			if (!c) {
				if (c.error() == errc::eof) return {};
				return std::unexpected(c.error());
			}
			if (*c == ' ' || *c == '\t' || *c == '\n' || *c == '\r')
				(void)next_char();
			else
				return {};
		}
	}

	status expect_char(char expected) {
		auto c = next_char();
		if (!c) return std::unexpected(c.error());
		if (*c != expected)
			return fail(errc::invalid_format, std::string("expected '") + expected + "'");
		return {};
	}

	status expect_literal(std::string_view lit) {
		for (char ch : lit) {
			auto c = next_char();
			if (!c) return std::unexpected(c.error());
			if (*c != ch) return fail(errc::invalid_format, "unexpected token");
		}
		return {};
	}

	status read_number_token(std::string& tok) {
		if (auto r = skip_ws(); !r) return r;
		tok.clear();
		auto take = [&](char ch) {
			tok.push_back(ch);
			(void)next_char();
		};
		auto c = peek_char();
		if (!c) return std::unexpected(c.error());
		if (*c == '-') {
			take(*c);
			c = peek_char();
			if (!c) return std::unexpected(c.error());
		}
		if (*c == '0') {
			take(*c);
			if (auto nxt = peek_char(); nxt && *nxt >= '0' && *nxt <= '9')
				return fail(errc::invalid_format, "leading zero in JSON number");
		}
		else if (*c >= '1' && *c <= '9') {
			while (auto d = peek_char()) {
				if (*d >= '0' && *d <= '9') take(*d);
				else break;
			}
		}
		else
			return fail(errc::type_mismatch, "expected number");

		if (auto dot = peek_char(); dot && *dot == '.') {
			take(*dot);
			size_t frac_digits = 0;
			while (auto d = peek_char()) {
				if (*d >= '0' && *d <= '9') { take(*d); ++frac_digits; }
				else break;
			}
			if (frac_digits == 0)
				return fail(errc::invalid_format, "expected digit after decimal point");
		}
		if (auto exp = peek_char(); exp && (*exp == 'e' || *exp == 'E')) {
			take(*exp);
			if (auto sgn = peek_char(); sgn && (*sgn == '+' || *sgn == '-'))
				take(*sgn);
			size_t exp_digits = 0;
			while (auto d = peek_char()) {
				if (*d >= '0' && *d <= '9') { take(*d); ++exp_digits; }
				else break;
			}
			if (exp_digits == 0)
				return fail(errc::invalid_format, "expected digit in exponent");
		}
		return {};
	}

	status read_hex4(uint32_t& out) {
		out = 0;
		for (int i = 0; i < 4; ++i) {
			auto c = next_char();
			if (!c) return std::unexpected(c.error());
			out <<= 4;
			if (*c >= '0' && *c <= '9') out |= static_cast<uint32_t>(*c - '0');
			else if (*c >= 'a' && *c <= 'f') out |= static_cast<uint32_t>(*c - 'a' + 10);
			else if (*c >= 'A' && *c <= 'F') out |= static_cast<uint32_t>(*c - 'A' + 10);
			else return fail(errc::invalid_format, "invalid unicode escape");
		}
		return {};
	}

	static void append_utf8(std::string& out, uint32_t cp) {
		if (cp < 0x80)
			out.push_back(static_cast<char>(cp));
		else if (cp < 0x800) {
			out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
			out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
		}
		else if (cp < 0x10000) {
			out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
			out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
		}
		else {
			out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
			out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
		}
	}

	status capture_value(std::string& out) {
		if (auto r = skip_ws(); !r) return r;
		auto c = peek_char();
		if (!c) return std::unexpected(c.error());
		out.clear();
		if (*c == '"') {
			auto ch = next_char();
			if (!ch) return std::unexpected(ch.error());
			out.push_back(*ch);
			while (true) {
				auto nc = next_char();
				if (!nc) return std::unexpected(nc.error());
				out.push_back(*nc);
				if (*nc == '\\') {
					auto esc = next_char();
					if (!esc) return std::unexpected(esc.error());
					out.push_back(*esc);
				}
				else if (*nc == '"')
					return {};
			}
		}
		if (*c == '{' || *c == '[') {
			int local_depth = 0;
			bool in_str = false;
			while (true) {
				auto nc = next_char();
				if (!nc) return std::unexpected(nc.error());
				out.push_back(*nc);
				if (in_str) {
					if (*nc == '\\') {
						auto esc = next_char();
						if (!esc) return std::unexpected(esc.error());
						out.push_back(*esc);
					}
					else if (*nc == '"')
						in_str = false;
				}
				else {
					if (*nc == '"') in_str = true;
					else if (*nc == '{' || *nc == '[') {
						if (depth_ + ++local_depth > opt_.max_depth)
							return fail(errc::limit_exceeded, "maximum JSON nesting depth exceeded");
					}
					else if (*nc == '}' || *nc == ']') {
						if (--local_depth == 0) return {};
					}
				}
			}
		}
		while (true) {
			auto p = peek_char();
			if (!p) {
				if (p.error() == errc::eof) break;
				return std::unexpected(p.error());
			}
			if (*p == ',' || *p == '}' || *p == ']' || *p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
				break;
			out.push_back(*p);
			(void)next_char();
		}
		if (out.empty()) return fail(errc::invalid_format, "expected JSON value");
		return {};
	}

	status skip_value() {
		if (auto r = skip_ws(); !r) return r;
		auto c = peek_char();
		if (!c) return std::unexpected(c.error());
		switch (*c) {
		case '"': {
			std::string dummy;
			return read_string(dummy);
		}
		case '{':
			return read_object_members([&](const std::string&) { return skip_value(); });
		case '[':
			return read_array([&] { return skip_value(); });
		case 't': return expect_literal("true");
		case 'f': return expect_literal("false");
		case 'n': return expect_literal("null");
		default: {
			std::string tok;
			return read_number_token(tok);
		}
		}
	}

	status fail(errc code, std::string msg) {
		error_msg_ = std::move(msg);
		return std::unexpected(code);
	}

	R& reader_;
	json_options opt_;
	int depth_ = 0;
	bool has_peek_ = false;
	char peek_ = 0;
	uint64_t pos_ = 0;
	std::string error_msg_;
};

template<typename T>
[[nodiscard]] result<> write_json(io::ByteWriter auto& writer, const T& value, json_options opt = {}) {
	json_encoder enc(writer, opt);
	if (auto r = serialize(enc, value); !r)
		return std::unexpected(enc.last_error(r.error()));
	return {};
}

template<typename T>
[[nodiscard]] result<T> read_json(io::ByteReader auto& reader, json_options opt = {}) {
	json_decoder dec(reader, opt);
	T value{};
	if (auto r = deserialize(dec, value); !r)
		return std::unexpected(dec.last_error(r.error()));
	if (auto r = dec.ensure_eof(); !r)
		return std::unexpected(dec.last_error(r.error()));
	return value;
}

template<typename T>
[[nodiscard]] result<std::string> to_json(const T& value, json_options opt = {}) {
	io::string_writer sw(128);
	if (auto r = write_json(sw, value, opt); !r)
		return std::unexpected(std::move(r.error()));
	return sw.take();
}

template<typename T>
[[nodiscard]] result<T> from_json(std::string_view text, json_options opt = {}) {
	io::span_reader sr(text);
	return read_json<T>(sr, opt);
}

}
