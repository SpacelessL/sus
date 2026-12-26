#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <meta>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "core.hpp"

namespace spaceless {

namespace arg {

struct short_name {
	char value;
	consteval short_name(char c) noexcept : value(c) {}
};

struct desc {
	const char* text;
	consteval desc(std::string_view s) : text(std::define_static_string(s)) {}
};

struct env {
	const char* name;
	consteval env(std::string_view s) : name(std::define_static_string(s)) {}
};

struct about {
	const char* text;
	consteval about(std::string_view s) : text(std::define_static_string(s)) {}
};

struct version {
	const char* text;
	consteval version(std::string_view s) : text(std::define_static_string(s)) {}
};

struct positional_t {};
inline constexpr positional_t positional{};

struct required_t {};
inline constexpr required_t required{};

enum class errc : uint8_t {
	help_requested = 1,
	version_requested,
	unknown_option,
	missing_value,
	invalid_value,
	missing_required,
	unexpected_positional,
	unknown_subcommand,
};

struct error {
	errc code{};
	std::string message;
};

template<typename T = void>
using result = std::expected<T, error>;

namespace detail {

template<typename T> struct is_duration : std::false_type {};
template<typename Rep, typename Period> struct is_duration<std::chrono::duration<Rep, Period>> : std::true_type {};

template<typename T> struct is_vector : std::false_type {};
template<typename T, typename A> struct is_vector<std::vector<T, A>> : std::true_type {};

consteval char field_short_name(std::meta::info m) {
	if (auto a = std::meta::annotations_of_with_type(m, ^^short_name); !a.empty())
		return std::meta::extract<short_name>(a[0]).value;
	return 0;
}

consteval std::string_view field_desc(std::meta::info m) {
	if (auto a = std::meta::annotations_of_with_type(m, ^^desc); !a.empty())
		return std::meta::extract<desc>(a[0]).text;
	return {};
}

consteval std::string_view field_env(std::meta::info m) {
	if (auto a = std::meta::annotations_of_with_type(m, ^^env); !a.empty())
		return std::meta::extract<env>(a[0]).name;
	return {};
}

consteval bool field_is_positional(std::meta::info m) {
	return !std::meta::annotations_of_with_type(m, ^^positional_t).empty();
}

consteval bool field_is_required(std::meta::info m) {
	return !std::meta::annotations_of_with_type(m, ^^required_t).empty();
}

template<typename T>
consteval std::string_view type_about() {
	using U = std::remove_cvref_t<T>;
	if constexpr (std::is_class_v<U>) {
		constexpr auto r = std::meta::dealias(^^U);
		if (auto a = std::meta::annotations_of_with_type(r, ^^about); !a.empty())
			return std::meta::extract<about>(a[0]).text;
		if (auto a = std::meta::annotations_of_with_type(r, ^^desc); !a.empty())
			return std::meta::extract<desc>(a[0]).text;
	}
	return {};
}

template<typename T>
consteval std::string_view type_version() {
	using U = std::remove_cvref_t<T>;
	if constexpr (std::is_class_v<U>) {
		constexpr auto r = std::meta::dealias(^^U);
		if (auto a = std::meta::annotations_of_with_type(r, ^^version); !a.empty())
			return std::meta::extract<version>(a[0]).text;
	}
	return {};
}

template<typename T>
consteval std::string_view subcommand_name() {
	using U = std::remove_cvref_t<T>;
	if constexpr (std::is_class_v<U>) {
		constexpr auto r = std::meta::dealias(^^U);
		if (auto a = std::meta::annotations_of_with_type(r, ^^ser::rename); !a.empty())
			return std::meta::extract<ser::rename>(a[0]).name;
	}
	return ser::type_name_of<U>();
}

inline std::string to_kebab(std::string_view sv) {
	std::string out(sv);
	for (char& c : out)
		if (c == '_') c = '-';
	return out;
}

inline std::string join_flag_name(std::string_view prefix, std::string_view name) {
	auto kebab = to_kebab(name);
	if (prefix.empty()) return kebab;
	std::string out;
	out.reserve(prefix.size() + 1 + kebab.size());
	out += prefix;
	out += '.';
	out += kebab;
	return out;
}

inline void pad_column(std::string& left, size_t width = 30) {
	if (left.size() < width) left.append(width - left.size(), ' ');
	else left += "  ";
}

inline std::pair<std::string_view, std::vector<std::string_view>> argv_to_args(int argc, const char* const* argv) {
	std::string_view prog = argc > 0 && argv && argv[0] ? argv[0] : "app";
	std::vector<std::string_view> args;
	if (argc > 1) {
		args.reserve(static_cast<size_t>(argc - 1));
		for (int i = 1; i < argc; ++i)
			args.emplace_back(argv[i]);
	}
	return { prog, std::move(args) };
}

inline bool flag_name_eq(std::string_view a, std::string_view b) noexcept {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); ++i) {
		char ca = a[i] == '_' ? '-' : a[i];
		char cb = b[i] == '_' ? '-' : b[i];
		if (ca != cb) return false;
	}
	return true;
}

inline size_t edit_distance(std::string_view a, std::string_view b) {
	std::vector<size_t> dp(b.size() + 1);
	for (size_t j = 0; j <= b.size(); ++j) dp[j] = j;
	for (size_t i = 1; i <= a.size(); ++i) {
		size_t prev = dp[0];
		dp[0] = i;
		for (size_t j = 1; j <= b.size(); ++j) {
			size_t cur = dp[j];
			size_t cost = a[i - 1] == b[j - 1] ? 0 : 1;
			dp[j] = std::min({ dp[j] + 1, dp[j - 1] + 1, prev + cost });
			prev = cur;
		}
	}
	return dp[b.size()];
}

inline std::string suggest_option(std::string_view bad, const std::vector<std::string>& known) {
	std::string best;
	size_t best_dist = 3;
	std::string kb = to_kebab(bad);
	for (const auto& k : known) {
		size_t d = edit_distance(kb, k);
		if (d < best_dist) {
			best_dist = d;
			best = k;
		}
	}
	return best;
}

template<typename T>
std::expected<T, std::string> parse_scalar(std::string_view sv) {
	using U = std::remove_cvref_t<T>;
	if constexpr (std::is_same_v<U, bool>) {
		if (sv == "true" || sv == "1" || sv == "yes" || sv == "on") return true;
		if (sv == "false" || sv == "0" || sv == "no" || sv == "off") return false;
		return std::unexpected(std::format("invalid bool '{}'", sv));
	}
	else if constexpr (std::is_integral_v<U>) {
		U v{};
		auto [p, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), v);
		if (ec != std::errc{} || p != sv.data() + sv.size())
			return std::unexpected(std::format("invalid integer '{}'", sv));
		return v;
	}
	else if constexpr (std::is_floating_point_v<U>) {
		U v{};
		auto [p, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), v);
		if (ec != std::errc{} || p != sv.data() + sv.size())
			return std::unexpected(std::format("invalid number '{}'", sv));
		return v;
	}
	else if constexpr (std::is_enum_v<U>) {
		if constexpr (BitFlags<U>) {
			if (auto e = enum_flags_cast<U>(sv, case_insensitive)) return *e;
		}
		else {
			if (auto e = enum_cast<U>(sv, case_insensitive)) return *e;
		}
		return std::unexpected(std::format("invalid {} value '{}'", enum_type_name<U>(), sv));
	}
	else if constexpr (std::is_same_v<U, std::string>) {
		return std::string(sv);
	}
	else if constexpr (std::is_same_v<U, std::filesystem::path>) {
		return std::filesystem::path(sv);
	}
	else if constexpr (is_duration<U>::value) {
		size_t num_end = 0;
		if (num_end < sv.size() && (sv[num_end] == '-' || sv[num_end] == '+')) ++num_end;
		while (num_end < sv.size() && ((sv[num_end] >= '0' && sv[num_end] <= '9') || sv[num_end] == '.'))
			++num_end;
		if (num_end < sv.size() && (sv[num_end] == 'e' || sv[num_end] == 'E')) {
			size_t exp_pos = num_end + 1;
			if (exp_pos < sv.size() && (sv[exp_pos] == '+' || sv[exp_pos] == '-')) ++exp_pos;
			size_t digits = 0;
			while (exp_pos < sv.size() && sv[exp_pos] >= '0' && sv[exp_pos] <= '9') { ++exp_pos; ++digits; }
			if (digits > 0) num_end = exp_pos;
		}
		if (num_end == 0) return std::unexpected(std::format("invalid duration '{}'", sv));
		double val = 0;
		auto [p, ec] = std::from_chars(sv.data(), sv.data() + num_end, val);
		if (ec != std::errc{} || p != sv.data() + num_end || !std::isfinite(val))
			return std::unexpected(std::format("invalid duration '{}'", sv));
		auto unit = sv.substr(num_end);
		double seconds = 0;
		if (unit.empty() || unit == "s") seconds = val;
		else if (unit == "ms") seconds = val * 1e-3;
		else if (unit == "us") seconds = val * 1e-6;
		else if (unit == "ns") seconds = val * 1e-9;
		else if (unit == "m") seconds = val * 60.0;
		else if (unit == "h") seconds = val * 3600.0;
		else return std::unexpected(std::format("unknown duration unit '{}'", unit));
		if (!std::isfinite(seconds))
			return std::unexpected(std::format("duration out of range '{}'", sv));
		using Rep = typename U::rep;
		using Period = typename U::period;
		double ticks = seconds * (static_cast<double>(Period::den) / static_cast<double>(Period::num));
		if (!std::isfinite(ticks))
			return std::unexpected(std::format("duration out of range '{}'", sv));
		if constexpr (std::is_integral_v<Rep>) {
			double lo = static_cast<double>(std::numeric_limits<Rep>::min());
			double hi = static_cast<double>(std::numeric_limits<Rep>::max());
			if (ticks < lo || ticks >= hi)
				return std::unexpected(std::format("duration out of range '{}'", sv));
			return U(static_cast<Rep>(std::llround(ticks)));
		}
		else
			return U(static_cast<Rep>(ticks));
	}
	else if constexpr (ser::detail::HasCodecFromWire<U>) {
		auto w = parse_scalar<typename ser::codec<U>::wire_type>(sv);
		if (!w) return std::unexpected(std::move(w.error()));
		auto res = ser::codec<U>::from_wire(*w);
		if constexpr (requires { res.has_value(); res.error(); }) {
			if (!res) return std::unexpected("codec conversion failed");
			return std::move(*res);
		}
		else
			return res;
	}
	else
		static_assert(false, "Unsupported CLI argument type");
}

template<typename T>
std::string format_scalar(const T& v) {
	using U = std::remove_cvref_t<T>;
	if constexpr (std::is_same_v<U, bool>)
		return v ? "true" : "false";
	else if constexpr (std::is_integral_v<U> || std::is_floating_point_v<U>)
		return std::format("{}", v);
	else if constexpr (std::is_enum_v<U>)
		return std::format("{}", v);
	else if constexpr (std::is_same_v<U, std::string>)
		return v;
	else if constexpr (std::is_same_v<U, std::filesystem::path>)
		return v.string();
	else if constexpr (is_duration<U>::value)
		return std::format("{}s", std::chrono::duration_cast<std::chrono::duration<double>>(v).count());
	else if constexpr (ser::detail::HasCodecToWire<U>) {
		auto w = ser::codec<U>::to_wire(v);
		if constexpr (requires { w.has_value(); w.error(); })
			return w ? format_scalar(*w) : std::string{};
		else
			return format_scalar(w);
	}
	else
		return {};
}

template<typename T>
std::string scalar_type_hint() {
	using U = std::remove_cvref_t<T>;
	if constexpr (ser::detail::is_optional<U>::value)
		return scalar_type_hint<typename U::value_type>();
	else if constexpr (is_vector<U>::value)
		return scalar_type_hint<typename U::value_type>() + "...";
	else if constexpr (std::is_same_v<U, bool>)
		return "";
	else if constexpr (std::is_integral_v<U>)
		return "INT";
	else if constexpr (std::is_floating_point_v<U>)
		return "NUM";
	else if constexpr (std::is_enum_v<U>) {
		std::string s;
		for (auto name : enum_names<U>()) {
			if (!s.empty()) s += '|';
			s += name;
		}
		return s;
	}
	else if constexpr (std::is_same_v<U, std::filesystem::path>)
		return "PATH";
	else if constexpr (is_duration<U>::value)
		return "DUR";
	else
		return "STR";
}

template<typename T>
consteval bool is_bool_field() {
	using U = std::remove_cvref_t<T>;
	if constexpr (std::is_same_v<U, bool>) return true;
	else if constexpr (ser::detail::is_optional<U>::value) return std::is_same_v<typename U::value_type, bool>;
	else return false;
}

template<typename T>
consteval bool is_nested_option_struct() {
	using U = std::remove_cvref_t<T>;
	return ser::detail::ReflectedStruct<U>
		&& !std::is_same_v<U, std::filesystem::path>
		&& !is_duration<U>::value
		&& !ser::detail::has_custom_codec<U>();
}

template<typename T>
void collect_option_names(std::string_view prefix, std::vector<std::string>& out) {
	constexpr auto ctx = std::meta::access_context::unchecked();
	template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^T, ctx))) {
		if constexpr (!ser::detail::is_field_skipped(m) && !field_is_positional(m)) {
			using FT = std::remove_cvref_t<typename [:std::meta::type_of(m):]>;
			if constexpr (ser::detail::is_variant<FT>::value) {
			}
			else if constexpr (is_nested_option_struct<FT>()) {
				collect_option_names<FT>(join_flag_name(prefix, ser::detail::field_name(m)), out);
			}
			else {
				out.push_back(join_flag_name(prefix, ser::detail::field_name(m)));
			}
		}
	}
}

template<typename T>
void format_help_options(const T& defaults, std::string_view prefix, std::string& out) {
	constexpr auto ctx = std::meta::access_context::unchecked();
	template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^T, ctx))) {
		if constexpr (!ser::detail::is_field_skipped(m) && !field_is_positional(m)) {
			using FT = std::remove_cvref_t<typename [:std::meta::type_of(m):]>;
			if constexpr (ser::detail::is_variant<FT>::value) {
			}
			else if constexpr (is_nested_option_struct<FT>()) {
				format_help_options(defaults.[:m:], join_flag_name(prefix, ser::detail::field_name(m)), out);
			}
			else {
				constexpr char sh = field_short_name(m);
				constexpr auto d = field_desc(m);
				constexpr auto ev = field_env(m);
				constexpr bool req = field_is_required(m);
				std::string full = join_flag_name(prefix, ser::detail::field_name(m));
				std::string left = "  ";
				if (sh && prefix.empty()) left += std::format("-{}, ", sh);
				else left += "    ";
				left += "--" + full;
				auto hint = scalar_type_hint<FT>();
				if (!hint.empty()) left += " <" + hint + ">";
				pad_column(left);
				out += left;
				if (!d.empty()) out += d;
				if (req) out += " [required]";
				else if constexpr (!ser::detail::is_optional<FT>::value && !is_vector<FT>::value) {
					auto def_str = format_scalar(defaults.[:m:]);
					if (!def_str.empty())
						out += std::format(" [default: {}]", def_str);
				}
				if (!ev.empty())
					out += std::format(" [env: {}]", ev);
				out += '\n';
			}
		}
	}
}

template<typename... Ts>
void format_subcommands(std::variant<Ts...>*, std::string& out) {
	out += "\nCommands:\n";
	([&] {
		auto name = to_kebab(subcommand_name<Ts>());
		auto d = type_about<Ts>();
		std::string left = "  " + name;
		pad_column(left);
		out += left;
		out += d;
		out += '\n';
	}(), ...);
}

template<typename T>
std::string build_help(std::string_view program) {
	T defaults{};
	std::string out;
	if constexpr (!type_about<T>().empty()) {
		out += type_about<T>();
		out += "\n\n";
	}
	out += "Usage: ";
	out += program;
	out += " [OPTIONS]";

	bool has_subcmd = false;
	std::string pos_lines;
	constexpr auto ctx = std::meta::access_context::unchecked();
	template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^T, ctx))) {
		if constexpr (!ser::detail::is_field_skipped(m)) {
			using FT = std::remove_cvref_t<typename [:std::meta::type_of(m):]>;
			if constexpr (ser::detail::is_variant<FT>::value) {
				has_subcmd = true;
			}
			else if constexpr (field_is_positional(m)) {
				auto name = to_kebab(ser::detail::field_name(m));
				if constexpr (is_vector<FT>::value)
					out += std::format(" [{}...]", name);
				else if constexpr (field_is_required(m))
					out += std::format(" <{}>", name);
				else
					out += std::format(" [{}]", name);

				std::string left = "  <" + name + ">";
				pad_column(left);
				pos_lines += left;
				pos_lines += field_desc(m);
				pos_lines += '\n';
			}
		}
	}
	if (has_subcmd) out += " <COMMAND> [ARGS...]";
	out += "\n";

	if (!pos_lines.empty()) {
		out += "\nArguments:\n";
		out += pos_lines;
	}

	out += "\nOptions:\n";
	format_help_options(defaults, {}, out);
	out += "  -h, --help                  Show this help message\n";
	if constexpr (!type_version<T>().empty())
		out += "      --version               Show version\n";

	template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^T, ctx))) {
		if constexpr (!ser::detail::is_field_skipped(m)) {
			using FT = std::remove_cvref_t<typename [:std::meta::type_of(m):]>;
			if constexpr (ser::detail::is_variant<FT>::value)
				format_subcommands(static_cast<FT*>(nullptr), out);
		}
	}
	return out;
}

template<typename T>
result<> assign_field_value(T& field, std::string_view raw, std::string_view display_name) {
	using U = std::remove_cvref_t<T>;
	if constexpr (ser::detail::is_optional<U>::value) {
		auto v = parse_scalar<typename U::value_type>(raw);
		if (!v) return std::unexpected(error{ errc::invalid_value, std::format("option '{}': {}", display_name, v.error()) });
		field.emplace(std::move(*v));
		return {};
	}
	else if constexpr (is_vector<U>::value) {
		auto v = parse_scalar<typename U::value_type>(raw);
		if (!v) return std::unexpected(error{ errc::invalid_value, std::format("option '{}': {}", display_name, v.error()) });
		field.push_back(std::move(*v));
		return {};
	}
	else {
		auto v = parse_scalar<U>(raw);
		if (!v) return std::unexpected(error{ errc::invalid_value, std::format("option '{}': {}", display_name, v.error()) });
		field = std::move(*v);
		return {};
	}
}

template<typename Obj>
bool try_apply_long(Obj& obj, std::string_view prefix, std::string_view key, std::optional<std::string_view> eq_val,
	std::span<const std::string_view> args, size_t& i, bool negated,
	std::vector<std::string>& seen_flags, result<>& out_res) {
	constexpr auto ctx = std::meta::access_context::unchecked();
	bool matched = false;
	template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^Obj, ctx))) {
		if constexpr (!ser::detail::is_field_skipped(m) && !field_is_positional(m)) {
			using FT = std::remove_cvref_t<typename [:std::meta::type_of(m):]>;
			if constexpr (ser::detail::is_variant<FT>::value) {
			}
			else if constexpr (is_nested_option_struct<FT>()) {
				if (!matched)
					matched = try_apply_long(obj.[:m:], join_flag_name(prefix, ser::detail::field_name(m)), key, eq_val, args, i, negated, seen_flags, out_res);
			}
			else {
				if (!matched) {
					std::string full = join_flag_name(prefix, ser::detail::field_name(m));
					if (flag_name_eq(full, key)) {
						matched = true;
						if constexpr (is_bool_field<FT>()) {
							if (negated) {
								if (eq_val)
									out_res = std::unexpected(error{ errc::invalid_value, std::format("'--no-{}' does not take a value", full) });
								else
									obj.[:m:] = false;
							}
							else if (eq_val)
								out_res = assign_field_value(obj.[:m:], *eq_val, "--" + full);
							else
								obj.[:m:] = true;
						}
						else {
							if (negated)
								out_res = std::unexpected(error{ errc::unknown_option, std::format("unknown option '--no-{}'", key) });
							else if (eq_val)
								out_res = assign_field_value(obj.[:m:], *eq_val, "--" + full);
							else if (i + 1 < args.size())
								out_res = assign_field_value(obj.[:m:], args[++i], "--" + full);
							else
								out_res = std::unexpected(error{ errc::missing_value, std::format("option '--{}' requires a value", full) });
						}
						if (out_res) seen_flags.push_back(full);
					}
				}
			}
		}
	}
	return matched;
}

template<typename Obj>
bool try_apply_short(Obj& obj, char ch, std::optional<std::string_view> attached,
	std::span<const std::string_view> args, size_t& i,
	std::vector<std::string>& seen_flags, bool& was_bool, result<>& out_res) {
	constexpr auto ctx = std::meta::access_context::unchecked();
	bool matched = false;
	template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^Obj, ctx))) {
		if constexpr (!ser::detail::is_field_skipped(m) && !field_is_positional(m)) {
			using FT = std::remove_cvref_t<typename [:std::meta::type_of(m):]>;
			if constexpr (!ser::detail::is_variant<FT>::value && !is_nested_option_struct<FT>()) {
				if (!matched && field_short_name(m) == ch) {
					matched = true;
					std::string full = to_kebab(ser::detail::field_name(m));
					if constexpr (is_bool_field<FT>()) {
						was_bool = true;
						obj.[:m:] = true;
					}
					else {
						was_bool = false;
						if (attached && !attached->empty()) {
							std::string_view val = *attached;
							if (val.starts_with('=')) val.remove_prefix(1);
							out_res = assign_field_value(obj.[:m:], val, std::string("-") + ch);
						}
						else if (i + 1 < args.size())
							out_res = assign_field_value(obj.[:m:], args[++i], std::string("-") + ch);
						else
							out_res = std::unexpected(error{ errc::missing_value, std::format("option '-{}' requires a value", ch) });
					}
					if (out_res) seen_flags.push_back(full);
				}
			}
		}
	}
	return matched;
}

template<typename T>
result<> parse_into(T& target, std::span<const std::string_view> args, std::string_view program, bool overlay = false);

template<typename... Ts>
result<> parse_subcommand_variant(std::variant<Ts...>& var, std::string_view cmd_name,
	std::span<const std::string_view> rest, std::string_view program, bool overlay) {
	bool matched = false;
	result<> res;
	([&] {
		if (matched) return;
		auto name = to_kebab(subcommand_name<Ts>());
		if (flag_name_eq(name, cmd_name)) {
			matched = true;
			std::string sub_prog = std::string(program) + " " + name;
			if (overlay && std::holds_alternative<Ts>(var)) {
				res = parse_into(std::get<Ts>(var), rest, sub_prog, true);
			}
			else {
				Ts sub{};
				res = parse_into(sub, rest, sub_prog, overlay);
				if (res) var.template emplace<Ts>(std::move(sub));
			}
		}
	}(), ...);
	if (!matched)
		return std::unexpected(error{ errc::unknown_subcommand, std::format("unknown command '{}'", cmd_name) });
	return res;
}

template<typename Obj>
result<> apply_env_and_required(Obj& obj, std::string_view prefix, const std::vector<std::string>& seen_flags, bool overlay) {
	if (overlay) return {};
	constexpr auto ctx = std::meta::access_context::unchecked();
	result<> res;
	template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^Obj, ctx))) {
		if constexpr (!ser::detail::is_field_skipped(m)) {
			using FT = std::remove_cvref_t<typename [:std::meta::type_of(m):]>;
			if constexpr (ser::detail::is_variant<FT>::value) {
			}
			else if constexpr (is_nested_option_struct<FT>()) {
				if (res)
					res = apply_env_and_required(obj.[:m:], join_flag_name(prefix, ser::detail::field_name(m)), seen_flags, overlay);
			}
			else {
				if (res) {
					std::string full = join_flag_name(prefix, ser::detail::field_name(m));
					bool seen = std::ranges::find(seen_flags, full) != seen_flags.end();
					if (!seen) {
						constexpr auto ev = field_env(m);
						if (!ev.empty()) {
							if (auto val = platform::get_env(ev)) {
								res = assign_field_value(obj.[:m:], *val, full);
								seen = res.has_value();
							}
						}
					}
					if (res && !seen && field_is_required(m))
						res = std::unexpected(error{ errc::missing_required, std::format("missing required argument '{}'", full) });
				}
			}
		}
	}
	return res;
}

template<typename T>
result<> parse_into(T& target, std::span<const std::string_view> args, std::string_view program, bool overlay) {
	std::vector<std::string> seen_flags;
	std::vector<std::string_view> positionals;
	bool stop_options = false;
	bool parsed_subcommand = false;

	constexpr bool has_subcommand = [] consteval {
		constexpr auto ctx = std::meta::access_context::unchecked();
		bool found = false;
		template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^T, ctx))) {
			if constexpr (!ser::detail::is_field_skipped(m)) {
				using FT = std::remove_cvref_t<typename [:std::meta::type_of(m):]>;
				if constexpr (ser::detail::is_variant<FT>::value)
					found = true;
			}
		}
		return found;
	}();

	for (size_t i = 0; i < args.size(); ++i) {
		std::string_view tok = args[i];
		if (!stop_options && tok == "--") {
			stop_options = true;
			continue;
		}
		if (!stop_options && (tok == "-h" || tok == "--help"))
			return std::unexpected(error{ errc::help_requested, build_help<T>(program) });
		if constexpr (!type_version<T>().empty()) {
			if (!stop_options && tok == "--version")
				return std::unexpected(error{ errc::version_requested, std::format("{} {}", program, type_version<T>()) });
		}

		if (!stop_options && tok.size() > 2 && tok.starts_with("--")) {
			std::string_view body = tok.substr(2);
			std::optional<std::string_view> eq_val;
			if (size_t eq = body.find('='); eq != std::string_view::npos) {
				eq_val = body.substr(eq + 1);
				body = body.substr(0, eq);
			}
			bool negated = false;
			std::string_view lookup = body;
			result<> res;
			bool ok = try_apply_long(target, {}, lookup, eq_val, args, i, false, seen_flags, res);
			if (!ok && body.starts_with("no-")) {
				negated = true;
				lookup = body.substr(3);
				ok = try_apply_long(target, {}, lookup, eq_val, args, i, true, seen_flags, res);
			}
			if (!ok) {
				std::vector<std::string> known;
				collect_option_names<T>({}, known);
				auto hint = suggest_option(body, known);
				std::string msg = std::format("unknown option '--{}'", body);
				if (!hint.empty()) msg += std::format(" (did you mean '--{}'?)", hint);
				return std::unexpected(error{ errc::unknown_option, std::move(msg) });
			}
			if (!res) return res;
			(void)negated;
			continue;
		}

		if (!stop_options && tok.size() >= 2 && tok[0] == '-' && !(tok[1] >= '0' && tok[1] <= '9')) {
			for (size_t j = 1; j < tok.size(); ++j) {
				char ch = tok[j];
				if (ch == 'h')
					return std::unexpected(error{ errc::help_requested, build_help<T>(program) });
				std::optional<std::string_view> attached;
				if (j + 1 < tok.size())
					attached = tok.substr(j + 1);
				bool was_bool = false;
				result<> res;
				if (!try_apply_short(target, ch, attached, args, i, seen_flags, was_bool, res))
					return std::unexpected(error{ errc::unknown_option, std::format("unknown option '-{}'", ch) });
				if (!res) return res;
				if (!was_bool) break;
			}
			continue;
		}

		if constexpr (has_subcommand) {
			if (!parsed_subcommand) {
				constexpr auto ctx = std::meta::access_context::unchecked();
				result<> sub_res;
				template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^T, ctx))) {
					if constexpr (!ser::detail::is_field_skipped(m)) {
						using FT = std::remove_cvref_t<typename [:std::meta::type_of(m):]>;
						if constexpr (ser::detail::is_variant<FT>::value) {
							sub_res = parse_subcommand_variant(target.[:m:], tok, args.subspan(i + 1), program, overlay);
							parsed_subcommand = true;
						}
					}
				}
				if (!sub_res) return sub_res;
				break;
			}
		}

		positionals.push_back(tok);
	}

	size_t pos_idx = 0;
	constexpr auto ctx = std::meta::access_context::unchecked();
	result<> pos_res;
	template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^T, ctx))) {
		if constexpr (!ser::detail::is_field_skipped(m) && field_is_positional(m)) {
			using FT = std::remove_cvref_t<typename [:std::meta::type_of(m):]>;
			std::string full = to_kebab(ser::detail::field_name(m));
			if constexpr (is_vector<FT>::value) {
				while (pos_res && pos_idx < positionals.size()) {
					pos_res = assign_field_value(target.[:m:], positionals[pos_idx++], full);
					seen_flags.push_back(full);
				}
			}
			else {
				if (pos_res && pos_idx < positionals.size()) {
					pos_res = assign_field_value(target.[:m:], positionals[pos_idx++], full);
					seen_flags.push_back(full);
				}
			}
		}
	}
	if (!pos_res) return pos_res;
	if (pos_idx < positionals.size())
		return std::unexpected(error{ errc::unexpected_positional, std::format("unexpected positional argument '{}'", positionals[pos_idx]) });

	if constexpr (has_subcommand) {
		if (!overlay && !parsed_subcommand)
			return std::unexpected(error{ errc::missing_required, "missing subcommand" });
	}

	return apply_env_and_required(target, {}, seen_flags, overlay);
}

inline void append_positionals(std::vector<std::string>& out, std::vector<std::string>& positionals) {
	bool need_sep = false;
	for (const auto& p : positionals)
		if (p.starts_with("-")) need_sep = true;
	if (need_sep) out.push_back("--");
	for (auto& p : positionals) out.push_back(std::move(p));
}

template<typename Obj>
void encode_to_argv(const Obj& obj, std::string_view prefix, std::vector<std::string>& out, std::vector<std::string>& positionals, std::vector<std::string>& subcmd_out) {
	Obj defaults{};
	constexpr auto ctx = std::meta::access_context::unchecked();
	template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(^^Obj, ctx))) {
		if constexpr (!ser::detail::is_field_skipped(m)) {
			using FT = std::remove_cvref_t<typename [:std::meta::type_of(m):]>;
			if constexpr (ser::detail::is_variant<FT>::value) {
				std::visit([&](const auto& sub) {
					using SubT = std::remove_cvref_t<decltype(sub)>;
					subcmd_out.push_back(to_kebab(subcommand_name<SubT>()));
					std::vector<std::string> sub_pos, sub_nested;
					encode_to_argv(sub, {}, subcmd_out, sub_pos, sub_nested);
					append_positionals(subcmd_out, sub_pos);
					for (auto& s : sub_nested) subcmd_out.push_back(std::move(s));
				}, obj.[:m:]);
			}
			else if constexpr (is_nested_option_struct<FT>()) {
				encode_to_argv(obj.[:m:], join_flag_name(prefix, ser::detail::field_name(m)), out, positionals, subcmd_out);
			}
			else if constexpr (field_is_positional(m)) {
				if constexpr (is_vector<FT>::value) {
					for (const auto& elem : obj.[:m:])
						positionals.push_back(format_scalar(elem));
				}
				else if constexpr (ser::detail::is_optional<FT>::value) {
					if (obj.[:m:]) positionals.push_back(format_scalar(*obj.[:m:]));
				}
				else
					positionals.push_back(format_scalar(obj.[:m:]));
			}
			else {
				std::string full = join_flag_name(prefix, ser::detail::field_name(m));
				if constexpr (std::is_same_v<FT, bool>) {
					if (obj.[:m:]) out.push_back("--" + full);
					else if (defaults.[:m:] || field_is_required(m)) out.push_back("--no-" + full);
				}
				else if constexpr (ser::detail::is_optional<FT>::value) {
					if (obj.[:m:]) {
						if constexpr (std::is_same_v<typename FT::value_type, bool>)
							out.push_back(*obj.[:m:] ? "--" + full : "--no-" + full);
						else {
							out.push_back("--" + full);
							out.push_back(format_scalar(*obj.[:m:]));
						}
					}
				}
				else if constexpr (is_vector<FT>::value) {
					for (const auto& elem : obj.[:m:]) {
						out.push_back("--" + full);
						out.push_back(format_scalar(elem));
					}
				}
				else {
					out.push_back("--" + full);
					out.push_back(format_scalar(obj.[:m:]));
				}
			}
		}
	}
}

}

template<typename T>
[[nodiscard]] std::string help_text(std::string_view program = "app") {
	return detail::build_help<T>(program);
}

template<typename T>
[[nodiscard]] result<> parse_overlay(T& target, std::span<const std::string_view> args, std::string_view program = "app") {
	return detail::parse_into(target, args, program, true);
}

template<typename T>
[[nodiscard]] result<> parse_overlay(T& target, int argc, const char* const* argv) {
	auto [prog, args] = detail::argv_to_args(argc, argv);
	return detail::parse_into(target, args, prog, true);
}

template<typename T>
[[nodiscard]] result<> parse(T& target, std::span<const std::string_view> args, std::string_view program = "app") {
	return parse_overlay(target, args, program);
}

template<typename T>
[[nodiscard]] result<T> parse(std::span<const std::string_view> args, std::string_view program = "app") {
	T value{};
	if (auto r = detail::parse_into(value, args, program, false); !r)
		return std::unexpected(std::move(r.error()));
	return value;
}

template<typename T>
[[nodiscard]] result<> parse(T& target, int argc, const char* const* argv) {
	return parse_overlay(target, argc, argv);
}

template<typename T>
[[nodiscard]] result<T> parse(int argc, const char* const* argv) {
	auto [prog, args] = detail::argv_to_args(argc, argv);
	T value{};
	if (auto r = detail::parse_into(value, args, prog, false); !r)
		return std::unexpected(std::move(r.error()));
	return value;
}

template<typename T>
[[nodiscard]] T parse_or_exit(int argc, const char* const* argv) {
	auto r = parse<T>(argc, argv);
	if (r) return std::move(*r);
	if (r.error().code == errc::help_requested || r.error().code == errc::version_requested) {
		std::fputs(r.error().message.c_str(), stdout);
		if (r.error().code == errc::version_requested) std::fputc('\n', stdout);
		std::exit(0);
	}
	std::fprintf(stderr, "error: %s\n\n%s", r.error().message.c_str(),
		help_text<T>(argc > 0 && argv && argv[0] ? argv[0] : "app").c_str());
	std::exit(1);
}

}

namespace ser {

template<typename T>
[[nodiscard]] result<> from_argv(T& target, std::span<const std::string_view> args, std::string_view program = "app") {
	if (auto r = arg::parse(target, args, program); !r)
		return std::unexpected(error{ errc::invalid_format, 0, std::move(r.error().message) });
	return {};
}

template<typename T>
[[nodiscard]] result<T> from_argv(std::span<const std::string_view> args, std::string_view program = "app") {
	auto r = arg::parse<T>(args, program);
	if (!r) return std::unexpected(error{ errc::invalid_format, 0, std::move(r.error().message) });
	return std::move(*r);
}

template<typename T>
[[nodiscard]] result<> from_argv(T& target, int argc, const char* const* argv) {
	if (auto r = arg::parse(target, argc, argv); !r)
		return std::unexpected(error{ errc::invalid_format, 0, std::move(r.error().message) });
	return {};
}

template<typename T>
[[nodiscard]] result<T> from_argv(int argc, const char* const* argv) {
	auto r = arg::parse<T>(argc, argv);
	if (!r) return std::unexpected(error{ errc::invalid_format, 0, std::move(r.error().message) });
	return std::move(*r);
}

template<typename T>
[[nodiscard]] std::vector<std::string> to_argv(const T& value) {
	std::vector<std::string> out, pos, subcmd;
	arg::detail::encode_to_argv(value, {}, out, pos, subcmd);
	if (!subcmd.empty()) {
		for (auto& s : subcmd) out.push_back(std::move(s));
	}
	else
		arg::detail::append_positionals(out, pos);
	return out;
}

}
}
