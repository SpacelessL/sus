#pragma once

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <format>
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

#include "core.hpp"
#include "json.hpp"

namespace spaceless {

template<typename T>
struct is_text_formattable : std::false_type {};

template<typename T>
struct disable_auto_formatter : std::false_type {};

namespace ser {

struct text_options {
	bool pretty = false;
	int indent = 2;
	bool show_type_names = true;
};

namespace detail {

template<typename T>
consteval bool has_formattable_annotation() {
	return has_type_annotation<T, formattable_t>();
}

template<typename T>
consteval bool is_in_std_namespace() {
	return reflect::is_std_type<T>();
}

template<typename T>
consteval bool is_text_serializable() {
	return is_serializable<T, false>();
}

struct pretty_formatter_base {
	bool pretty = false;

	template<class ParseContext>
	[[nodiscard]] constexpr auto parse(ParseContext& ctx) {
		auto it = ctx.begin();
		if (it != ctx.end() && *it == 'p') {
			pretty = true;
			++it;
		}
		if (it != ctx.end() && *it != '}')
			throw std::format_error("Invalid format specifier");
		return it;
	}
};

template<typename T>
concept AutoTextSerializable = std::is_class_v<T>
	&& !is_in_std_namespace<T>()
	&& ReflectedStruct<T>
	&& is_text_serializable<T>();

template<typename OutIt>
class out_iter_writer {
public:
	explicit out_iter_writer(OutIt out) : out_(std::move(out)) {}

	io::status write(std::span<const std::byte> bytes) {
		for (std::byte b : bytes)
			*out_++ = static_cast<char>(b);
		return {};
	}
	io::status flush() noexcept { return {}; }
	io::status finish() noexcept { return {}; }

	OutIt out() && { return std::move(out_); }

private:
	OutIt out_;
};

}

template<typename T>
#ifdef SUS_ENABLE_AUTO_FORMATTER
inline constexpr bool is_text_formattable_v = !disable_auto_formatter<T>::value
	&& (is_text_formattable<T>::value
		|| detail::has_formattable_annotation<T>()
		|| detail::AutoTextSerializable<T>);
#else
inline constexpr bool is_text_formattable_v = is_text_formattable<T>::value
	|| detail::has_formattable_annotation<T>();
#endif

template<typename T>
concept TextFormattable = std::is_class_v<T> && is_text_formattable_v<T>;

template<io::ByteWriter W>
class text_encoder {
public:
	explicit text_encoder(W& writer, text_options opt = {}) noexcept
		: writer_(writer), opt_(opt) {}

	[[nodiscard]] status write_raw(std::string_view sv) {
		if (sv.empty()) return {};
		if (auto r = writer_.write(io::as_bytes(sv)); !r)
			return std::unexpected(detail::from_io_errc(r.error()));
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
		if (ec != std::errc{}) return std::unexpected(errc::invalid_format);
		return write_raw({ buf, static_cast<size_t>(p - buf) });
	}

	template<std::floating_point T>
	[[nodiscard]] status write_float(T v) {
		char buf[64];
		auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), v);
		if (ec != std::errc{}) return std::unexpected(errc::invalid_format);
		return write_raw({ buf, static_cast<size_t>(p - buf) });
	}

	template<Enum E>
	[[nodiscard]] status write_enum(E v) {
		if constexpr (BitFlags<E>) {
			auto s = enum_flags_name(v);
			if (!s.empty()) return write_raw(s);
		}
		else {
			auto s = enum_name(v);
			if (!s.empty()) return write_raw(s);
		}
		return write_int(std::to_underlying(v));
	}

	[[nodiscard]] status write_string(std::string_view sv) {
		static constexpr char kHex[] = "0123456789abcdef";
		if (auto r = write_char('"'); !r) return r;
		for (char ch : sv) {
			unsigned char uc = static_cast<unsigned char>(ch);
			switch (ch) {
			case '"':  if (auto r = write_raw("\\\""); !r) return r; break;
			case '\\': if (auto r = write_raw("\\\\"); !r) return r; break;
			case '\n': if (auto r = write_raw("\\n"); !r) return r; break;
			case '\r': if (auto r = write_raw("\\r"); !r) return r; break;
			case '\t': if (auto r = write_raw("\\t"); !r) return r; break;
			default:
				if (uc < 0x20 || uc == 0x7F) {
					char esc[4] = { '\\', 'x', kHex[uc >> 4], kHex[uc & 0x0F] };
					if (auto r = write_raw({ esc, 4 }); !r) return r;
				}
				else
					if (auto r = write_char(ch); !r) return r;
				break;
			}
		}
		return write_char('"');
	}

	[[nodiscard]] status write_bytes(const std::vector<std::byte>& v) {
		if (auto r = write_raw("bytes["); !r) return r;
		static constexpr char kHex[] = "0123456789abcdef";
		for (size_t i = 0; i < v.size(); ++i) {
			if (i > 0) if (auto r = write_char(' '); !r) return r;
			uint8_t b = static_cast<uint8_t>(v[i]);
			char pair[2] = { kHex[b >> 4], kHex[b & 0x0F] };
			if (auto r = write_raw({ pair, 2 }); !r) return r;
		}
		return write_char(']');
	}

	template<typename T>
	[[nodiscard]] status write_optional(const std::optional<T>& opt) {
		if (!opt) return write_raw("nullopt");
		return serialize(*this, *opt);
	}

	template<typename... Ts>
	[[nodiscard]] status write_variant(const std::variant<Ts...>& var) {
		if (var.valueless_by_exception()) return write_raw("<valueless>");
		return std::visit([&](const auto& alt) { return serialize(*this, alt); }, var);
	}

	template<typename T, size_t N>
	[[nodiscard]] status write_fixed_array(const std::array<T, N>& arr) {
		return write_sequence(arr);
	}

	template<typename Tuple>
	[[nodiscard]] status write_tuple(const Tuple& t) {
		if (auto r = write_char('('); !r) return r;
		status res;
		bool first = true;
		std::apply([&](const auto&... elems) {
			(([&] {
				if (!res) return;
				if (!first) res = write_raw(", ");
				first = false;
				if (res) res = serialize(*this, elems);
			}()), ...);
		}, t);
		if (!res) return res;
		return write_char(')');
	}

	template<typename Map>
	[[nodiscard]] status write_map(const Map& m) {
		if (auto r = write_char('{'); !r) return r;
		if (!std::ranges::empty(m)) {
			++depth_;
			bool first = true;
			for (const auto& [k, v] : m) {
				if (!first) if (auto r = write_raw(opt_.pretty ? "," : ", "); !r) return r;
				first = false;
				if (opt_.pretty) if (auto r = write_newline_indent(); !r) return r;
				if (auto r = serialize(*this, k); !r) return r;
				if (auto r = write_raw(": "); !r) return r;
				if (auto r = serialize(*this, v); !r) return r;
			}
			--depth_;
			if (opt_.pretty) if (auto r = write_newline_indent(); !r) return r;
		}
		return write_char('}');
	}

	template<typename Seq>
	[[nodiscard]] status write_sequence(const Seq& seq) {
		if (auto r = write_char('['); !r) return r;
		if (!std::ranges::empty(seq)) {
			++depth_;
			bool first = true;
			for (const auto& elem : seq) {
				if (!first) if (auto r = write_raw(opt_.pretty ? "," : ", "); !r) return r;
				first = false;
				if (opt_.pretty) if (auto r = write_newline_indent(); !r) return r;
				if (auto r = serialize(*this, elem); !r) return r;
			}
			--depth_;
			if (opt_.pretty) if (auto r = write_newline_indent(); !r) return r;
		}
		return write_char(']');
	}

	template<typename T>
	[[nodiscard]] status write_struct(const T& obj) {
		if (opt_.show_type_names)
			if (auto name = type_name_of<T>(); !name.empty())
				if (auto r = write_raw(name); !r) return r;
		if constexpr (field_count<T>() == 0)
			return write_raw("{}");
		else {
			if (auto r = write_raw(opt_.pretty ? "{" : "{ "); !r) return r;
			++depth_;
			status res;
			bool first = true;
			for_each_field(obj, [&](auto info, const auto& field) {
				if (!res) return;
				if (!first) res = write_raw(opt_.pretty ? "," : ", ");
				first = false;
				if (res && opt_.pretty) res = write_newline_indent();
				if (res) res = write_raw(info.name);
				if (res) res = write_raw(": ");
				if (res) res = serialize(*this, field);
			});
			if (!res) return res;
			--depth_;
			if (opt_.pretty) {
				if (auto r = write_newline_indent(); !r) return r;
				return write_char('}');
			}
			return write_raw(" }");
		}
	}

	[[nodiscard]] status write_bytes_dyn(std::span<const std::byte> v) {
		if (auto r = write_raw("bytes["); !r) return r;
		static constexpr char kHex[] = "0123456789abcdef";
		for (size_t i = 0; i < v.size(); ++i) {
			if (i > 0) if (auto r = write_char(' '); !r) return r;
			uint8_t b = static_cast<uint8_t>(v[i]);
			char pair[2] = { kHex[b >> 4], kHex[b & 0x0F] };
			if (auto r = write_raw({ pair, 2 }); !r) return r;
		}
		return write_char(']');
	}

	[[nodiscard]] status write_enum_dyn(std::string_view name, int64_t sv, uint64_t uv, uint8_t, bool is_signed, bool) {
		if (!name.empty()) return write_raw(name);
		return is_signed ? write_int(sv) : write_int(uv);
	}

	template<typename Fn>
	[[nodiscard]] status write_optional_dyn(bool has, Fn&& write_val) {
		if (!has) return write_raw("nullopt");
		any_encoder sub(*this);
		return write_val(sub);
	}

	template<typename Fn>
	[[nodiscard]] status write_variant_dyn(size_t, bool valueless, Fn&& write_val) {
		if (valueless) return write_raw("<valueless>");
		any_encoder sub(*this);
		return write_val(sub);
	}

	template<typename Fn>
	[[nodiscard]] status write_fixed_array_dyn(size_t count, Fn&& write_elem) {
		if (auto r = write_char('['); !r) return r;
		if (count > 0) {
			++depth_;
			any_encoder sub(*this);
			for (size_t i = 0; i < count; ++i) {
				if (i > 0) if (auto r = write_raw(opt_.pretty ? "," : ", "); !r) return r;
				if (opt_.pretty) if (auto r = write_newline_indent(); !r) return r;
				if (auto r = write_elem(i, sub); !r) return r;
			}
			--depth_;
			if (opt_.pretty) if (auto r = write_newline_indent(); !r) return r;
		}
		return write_char(']');
	}

	template<typename Fn>
	[[nodiscard]] status write_tuple_dyn(size_t count, Fn&& write_elem) {
		if (auto r = write_char('('); !r) return r;
		any_encoder sub(*this);
		for (size_t i = 0; i < count; ++i) {
			if (i > 0) if (auto r = write_raw(", "); !r) return r;
			if (auto r = write_elem(i, sub); !r) return r;
		}
		return write_char(')');
	}

	template<typename Fn>
	[[nodiscard]] status write_sequence_dyn(size_t count, Fn&& write_next) {
		if (auto r = write_char('['); !r) return r;
		if (count > 0) {
			++depth_;
			any_encoder sub(*this);
			for (size_t i = 0; i < count; ++i) {
				if (i > 0) if (auto r = write_raw(opt_.pretty ? "," : ", "); !r) return r;
				if (opt_.pretty) if (auto r = write_newline_indent(); !r) return r;
				if (auto r = write_next(sub); !r) return r;
			}
			--depth_;
			if (opt_.pretty) if (auto r = write_newline_indent(); !r) return r;
		}
		return write_char(']');
	}

	template<typename KFn, typename VFn>
	[[nodiscard]] status write_map_dyn(size_t count, bool, KFn&& write_key, VFn&& write_val) {
		if (auto r = write_char('{'); !r) return r;
		if (count > 0) {
			++depth_;
			any_encoder sub(*this);
			for (size_t i = 0; i < count; ++i) {
				if (i > 0) if (auto r = write_raw(opt_.pretty ? "," : ", "); !r) return r;
				if (opt_.pretty) if (auto r = write_newline_indent(); !r) return r;
				if (auto r = write_key(sub); !r) return r;
				if (auto r = write_raw(": "); !r) return r;
				if (auto r = write_val(sub); !r) return r;
			}
			--depth_;
			if (opt_.pretty) if (auto r = write_newline_indent(); !r) return r;
		}
		return write_char('}');
	}

	template<typename Fn>
	[[nodiscard]] status write_struct_dyn(std::string_view type_name, std::span<const std::string_view> names, Fn&& write_field) {
		if (opt_.show_type_names && !type_name.empty())
			if (auto r = write_raw(type_name); !r) return r;
		if (names.empty()) return write_raw("{}");
		if (auto r = write_raw(opt_.pretty ? "{" : "{ "); !r) return r;
		++depth_;
		any_encoder sub(*this);
		for (size_t i = 0; i < names.size(); ++i) {
			if (i > 0) if (auto r = write_raw(opt_.pretty ? "," : ", "); !r) return r;
			if (opt_.pretty) if (auto r = write_newline_indent(); !r) return r;
			if (auto r = write_raw(names[i]); !r) return r;
			if (auto r = write_raw(": "); !r) return r;
			if (auto r = write_field(i, sub); !r) return r;
		}
		--depth_;
		if (opt_.pretty) {
			if (auto r = write_newline_indent(); !r) return r;
			return write_char('}');
		}
		return write_raw(" }");
	}

	template<typename Fn>
	[[nodiscard]] status write_any(bool has, std::string_view type_name, uint64_t, bool can_encode, Fn&& write_val) {
		if (!has) return write_raw("<empty>");
		if (!can_encode) {
			if (auto r = write_char('<'); !r) return r;
			if (auto r = write_raw(type_name); !r) return r;
			return write_char('>');
		}
		any_encoder sub(*this);
		return write_val(sub);
	}

	[[nodiscard]] const text_options& options() const noexcept { return opt_; }

private:
	status write_newline_indent() {
		return detail::write_indent(*this, depth_, opt_.indent);
	}

	W& writer_;
	text_options opt_;
	int depth_ = 0;
};

template<typename T>
[[nodiscard]] std::string to_text(const T& value, text_options opt = {}) {
	io::string_writer sw(128);
	text_encoder enc(sw, opt);
	(void)serialize(enc, value);
	return sw.take();
}

template<typename T>
struct text_wrapper {
	T value;
	text_options opt{};
};

template<typename T>
struct json_wrapper {
	T value;
	json_options opt{};
};

template<typename T>
[[nodiscard]] auto as_text(T&& value, text_options opt = {}) {
	using Stored = std::conditional_t<std::is_lvalue_reference_v<T>, const std::remove_reference_t<T>&, std::remove_cvref_t<T>>;
	return text_wrapper<Stored>{ std::forward<T>(value), opt };
}

template<typename T>
[[nodiscard]] auto as_json(T&& value, json_options opt = {}) {
	using Stored = std::conditional_t<std::is_lvalue_reference_v<T>, const std::remove_reference_t<T>&, std::remove_cvref_t<T>>;
	return json_wrapper<Stored>{ std::forward<T>(value), opt };
}

}
}

template<typename T>
struct std::formatter<spaceless::ser::text_wrapper<T>> : spaceless::ser::detail::pretty_formatter_base {
	template<class FmtContext>
	auto format(const spaceless::ser::text_wrapper<T>& w, FmtContext& ctx) const {
		auto opt = w.opt;
		if (pretty) opt.pretty = true;
		spaceless::ser::detail::out_iter_writer writer(ctx.out());
		spaceless::ser::text_encoder enc(writer, opt);
		if (auto r = spaceless::ser::serialize(enc, w.value); !r)
			throw std::format_error("ser::as_text serialization failed");
		return std::move(writer).out();
	}
};

template<typename T>
struct std::formatter<spaceless::ser::json_wrapper<T>> : spaceless::ser::detail::pretty_formatter_base {
	template<class FmtContext>
	auto format(const spaceless::ser::json_wrapper<T>& w, FmtContext& ctx) const {
		auto opt = w.opt;
		if (pretty) opt.pretty = true;
		spaceless::ser::detail::out_iter_writer writer(ctx.out());
		spaceless::ser::json_encoder enc(writer, opt);
		if (auto r = spaceless::ser::serialize(enc, w.value); !r)
			throw std::format_error("ser::as_json serialization failed");
		return std::move(writer).out();
	}
};

template<spaceless::ser::TextFormattable T, typename CharT>
requires std::same_as<CharT, char>
struct std::formatter<T, CharT> : spaceless::ser::detail::pretty_formatter_base {
	template<class FmtContext>
	auto format(const T& value, FmtContext& ctx) const {
		spaceless::ser::text_options opt{};
		opt.pretty = pretty;
		spaceless::ser::detail::out_iter_writer writer(ctx.out());
		spaceless::ser::text_encoder enc(writer, opt);
		if (auto r = spaceless::ser::serialize(enc, value); !r)
			throw std::format_error("formattable serialization failed");
		return std::move(writer).out();
	}
};
