#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "../core/enum.hpp"
#include "io.hpp"
#include "../platform/platform.hpp"

namespace spaceless::console {

enum class mode : uint8_t {
	auto_detect,
	always,
	never,
};

struct init_option {
	mode color = mode::auto_detect;
	mode unicode = mode::auto_detect;
	mode live = mode::auto_detect;
	bool synchronized_output = true;
	int width_override = 0;
	int height_override = 0;
};

void init(init_option opt = {}) noexcept;
void set_options(init_option opt) noexcept;
[[nodiscard]] init_option options() noexcept;

[[nodiscard]] bool is_tty() noexcept;
[[nodiscard]] bool color_enabled() noexcept;
[[nodiscard]] bool unicode_enabled() noexcept;
[[nodiscard]] bool live_enabled() noexcept;
[[nodiscard]] bool live_suspended() noexcept;
[[nodiscard]] int width() noexcept;
[[nodiscard]] int height() noexcept;

struct color {
	enum class kind : uint8_t { none, basic, ansi256, rgb };
	kind type = kind::none;
	uint8_t r = 0;
	uint8_t g = 0;
	uint8_t b = 0;

	[[nodiscard]] static constexpr color none() noexcept { return {}; }
	[[nodiscard]] static constexpr color basic(uint8_t code) noexcept { return { kind::basic, code, 0, 0 }; }
	[[nodiscard]] static constexpr color ansi256(uint8_t idx) noexcept { return { kind::ansi256, idx, 0, 0 }; }
	[[nodiscard]] static constexpr color rgb(uint8_t rv, uint8_t gv, uint8_t bv) noexcept { return { kind::rgb, rv, gv, bv }; }
	[[nodiscard]] static constexpr color hex(uint32_t rrggbb) noexcept {
		return rgb(static_cast<uint8_t>((rrggbb >> 16) & 0xFFu), static_cast<uint8_t>((rrggbb >> 8) & 0xFFu), static_cast<uint8_t>(rrggbb & 0xFFu));
	}

	[[nodiscard]] constexpr bool empty() const noexcept { return type == kind::none; }
	constexpr bool operator == (const color&) const = default;

	static const color black;
	static const color red;
	static const color green;
	static const color yellow;
	static const color blue;
	static const color magenta;
	static const color cyan;
	static const color white;
	static const color bright_black;
	static const color bright_red;
	static const color bright_green;
	static const color bright_yellow;
	static const color bright_blue;
	static const color bright_magenta;
	static const color bright_cyan;
	static const color bright_white;
};

inline constexpr color color::black = color::basic(0);
inline constexpr color color::red = color::basic(1);
inline constexpr color color::green = color::basic(2);
inline constexpr color color::yellow = color::basic(3);
inline constexpr color color::blue = color::basic(4);
inline constexpr color color::magenta = color::basic(5);
inline constexpr color color::cyan = color::basic(6);
inline constexpr color color::white = color::basic(7);
inline constexpr color color::bright_black = color::basic(8);
inline constexpr color color::bright_red = color::basic(9);
inline constexpr color color::bright_green = color::basic(10);
inline constexpr color color::bright_yellow = color::basic(11);
inline constexpr color color::bright_blue = color::basic(12);
inline constexpr color color::bright_magenta = color::basic(13);
inline constexpr color color::bright_cyan = color::basic(14);
inline constexpr color color::bright_white = color::basic(15);

enum class [[=bit_flags]] attr : uint8_t {
	none = 0,
	bold = 1 << 0,
	dim = 1 << 1,
	italic = 1 << 2,
	underline = 1 << 3,
	reverse = 1 << 4,
	strikethrough = 1 << 5,
};

struct style {
	color fg_color;
	color bg_color;
	attr attrs = attr::none;

	[[nodiscard]] constexpr style fg(color c) const noexcept { auto s = *this; s.fg_color = c; return s; }
	[[nodiscard]] constexpr style bg(color c) const noexcept { auto s = *this; s.bg_color = c; return s; }
	[[nodiscard]] constexpr style with(attr a) const noexcept { auto s = *this; s.attrs = s.attrs | a; return s; }
	[[nodiscard]] constexpr style bold() const noexcept { return with(attr::bold); }
	[[nodiscard]] constexpr style dim() const noexcept { return with(attr::dim); }
	[[nodiscard]] constexpr style italic() const noexcept { return with(attr::italic); }
	[[nodiscard]] constexpr style underline() const noexcept { return with(attr::underline); }
	[[nodiscard]] constexpr style reverse() const noexcept { return with(attr::reverse); }
	[[nodiscard]] constexpr style strikethrough() const noexcept { return with(attr::strikethrough); }
	[[nodiscard]] constexpr bool empty() const noexcept { return fg_color.empty() && bg_color.empty() && attrs == attr::none; }
	constexpr bool operator == (const style&) const = default;

	void append_sgr(std::string& out) const;
	[[nodiscard]] std::string to_sgr() const;
};

inline constexpr std::string_view reset_sgr = "\033[0m";

[[nodiscard]] inline bool resolve_color(mode m) noexcept {
	if (m == mode::always) return true;
	if (m == mode::never) return false;
	return color_enabled();
}

inline void append_styled(std::string& out, std::string_view text, const style& st, mode color_override = mode::auto_detect) {
	if (text.empty()) return;
	std::string owned;
	if (!out.empty() && text.data() >= out.data() && text.data() < out.data() + out.size()) {
		owned.assign(text);
		text = owned;
	}
	if (st.empty() || !resolve_color(color_override)) {
		out.append(text);
		return;
	}
	st.append_sgr(out);
	out.append(text);
	out.append(reset_sgr);
}

template<typename Stored>
struct styled_value {
	Stored value;
	style st;
	mode color_override = mode::auto_detect;
};

template<typename T>
[[nodiscard]] constexpr auto styled(T&& v, style st, mode color_override = mode::auto_detect) {
	using Raw = std::remove_cvref_t<T>;
	if constexpr (std::is_same_v<Raw, const char*> || std::is_same_v<Raw, char*> || std::is_same_v<Raw, std::string_view>)
		return styled_value<std::string_view>{ std::string_view(v), st, color_override };
	else if constexpr (std::is_lvalue_reference_v<T> && std::is_array_v<std::remove_reference_t<T>>
		&& std::is_same_v<std::remove_cv_t<std::remove_extent_t<std::remove_reference_t<T>>>, char>)
		return styled_value<std::string_view>{ std::string_view(v), st, color_override };
	else if constexpr (std::is_lvalue_reference_v<T>)
		return styled_value<const Raw&>{ v, st, color_override };
	else
		return styled_value<Raw>{ std::forward<T>(v), st, color_override };
}

[[nodiscard]] size_t visible_width(std::string_view s) noexcept;
[[nodiscard]] std::string strip_ansi(std::string_view s);
[[nodiscard]] std::string truncate(std::string_view s, size_t max_cols, std::string_view ellipsis = "");

using live_render_fn = std::function<void(int width, std::vector<std::string>& lines)>;

class live_slot {
public:
	live_slot() noexcept = default;
	~live_slot() { close(false); }

	live_slot(const live_slot&) = delete;
	live_slot& operator = (const live_slot&) = delete;

	live_slot(live_slot&& rhs) noexcept : id_(rhs.id_.exchange(0, std::memory_order_acq_rel)) {}
	live_slot& operator = (live_slot&& rhs) noexcept {
		if (this != &rhs) {
			close(false);
			id_.store(rhs.id_.exchange(0, std::memory_order_acq_rel), std::memory_order_release);
		}
		return *this;
	}

	[[nodiscard]] bool active() const noexcept { return id_.load(std::memory_order_acquire) != 0; }
	[[nodiscard]] explicit operator bool () const noexcept { return active(); }

	void set_renderer(live_render_fn fn);
	void set_lines(std::vector<std::string> lines);
	void set_line(std::string line);
	void clear();
	void close(bool leave_output = false);

private:
	friend live_slot create_live_slot(live_render_fn renderer);
	explicit live_slot(uint64_t id) noexcept : id_(id) {}
	std::atomic_uint64_t id_{ 0 };
};

[[nodiscard]] live_slot create_live_slot(live_render_fn renderer = {});
[[nodiscard]] bool has_live_slots() noexcept;
void refresh_live() noexcept;
void suspend_live() noexcept;
void resume_live() noexcept;
void emergency_suspend_live() noexcept;
[[nodiscard]] io::status write_output(std::string_view text) noexcept;
[[nodiscard]] io::status flush_output() noexcept;

class stdout_writer {
public:
	io::status write(std::span<const std::byte> bytes) noexcept {
		return write_output({ reinterpret_cast<const char*>(bytes.data()), bytes.size() });
	}
	io::status write(std::string_view sv) noexcept {
		return write_output(sv);
	}
	io::status flush() noexcept {
		return flush_output();
	}
	io::status finish() noexcept { return flush(); }
	void emergency_flush() noexcept { emergency_suspend_live(); }
};

template<typename... Args>
void print(std::format_string<Args...> fmt, Args&&... args) {
	(void)write_output(std::format(fmt, std::forward<Args>(args)...));
}

template<typename... Args>
void println(std::format_string<Args...> fmt, Args&&... args) {
	std::string s = std::format(fmt, std::forward<Args>(args)...);
	s.push_back('\n');
	(void)write_output(s);
}

}

template<typename Stored>
struct std::formatter<spaceless::console::styled_value<Stored>> {
	std::formatter<std::remove_cvref_t<Stored>> inner;

	template<typename ParseContext>
	constexpr auto parse(ParseContext& ctx) {
		return inner.parse(ctx);
	}

	template<typename FmtContext>
	auto format(const spaceless::console::styled_value<Stored>& sv, FmtContext& ctx) const {
		bool use_color = !sv.st.empty() && spaceless::console::resolve_color(sv.color_override);
		auto out = ctx.out();
		if (use_color) {
			std::string sgr = sv.st.to_sgr();
			for (char c : sgr) *out++ = c;
		}
		ctx.advance_to(out);
		out = inner.format(sv.value, ctx);
		if (use_color) {
			for (char c : spaceless::console::reset_sgr) *out++ = c;
		}
		return out;
	}
};
