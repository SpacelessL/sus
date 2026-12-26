#include "console.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdio>
#include <memory>
#include <mutex>

namespace spaceless::console {

namespace {

static_assert(std::atomic_bool::is_always_lock_free);
static_assert(std::atomic_size_t::is_always_lock_free);

std::atomic_bool g_emergency_suspended{ false };
std::atomic_size_t g_drawn_lines{ 0 };
std::atomic_bool g_in_sync_output{ false };
thread_local uint64_t t_rendering_slot_id = 0;

size_t write_uint_stack(char* dst, size_t v) noexcept {
	char tmp[24];
	size_t n = 0;
	do {
		tmp[n++] = static_cast<char>('0' + (v % 10));
		v /= 10;
	} while (v > 0 && n < sizeof(tmp));
	for (size_t i = 0; i < n; ++i)
		dst[i] = tmp[n - 1 - i];
	return n;
}

void append_uint(std::string& out, uint8_t v) {
	char buf[8];
	auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), v);
	if (ec == std::errc{}) out.append(buf, static_cast<size_t>(p - buf));
}

enum class esc_kind : uint8_t { none, csi, osc_other, osc8_open, osc8_close, other };

struct esc_result {
	size_t next = 0;
	esc_kind kind = esc_kind::none;
	bool complete = false;
};

esc_result parse_ansi_escape(std::string_view s, size_t pos) noexcept {
	if (pos >= s.size() || s[pos] != '\033') return { pos, esc_kind::none, false };
	if (pos + 1 >= s.size()) return { s.size(), esc_kind::other, false };
	char next = s[pos + 1];
	if (next == '[') {
		size_t i = pos + 2;
		while (i < s.size()) {
			unsigned char c = static_cast<unsigned char>(s[i++]);
			if (c >= 0x40 && c <= 0x7E) return { i, esc_kind::csi, true };
		}
		return { s.size(), esc_kind::csi, false };
	}
	if (next == ']') {
		size_t i = pos + 2;
		size_t body_start = i;
		size_t body_end = s.size();
		bool complete = false;
		while (i < s.size()) {
			if (s[i] == '\007') {
				body_end = i;
				i += 1;
				complete = true;
				break;
			}
			if (s[i] == '\033' && i + 1 < s.size() && s[i + 1] == '\\') {
				body_end = i;
				i += 2;
				complete = true;
				break;
			}
			++i;
		}
		esc_kind k = esc_kind::osc_other;
		std::string_view body = s.substr(body_start, body_end - body_start);
		if (body.starts_with("8;")) {
			size_t second = body.find(';', 2);
			if (second != std::string_view::npos) {
				std::string_view uri = body.substr(second + 1);
				k = uri.empty() ? esc_kind::osc8_close : esc_kind::osc8_open;
			}
		}
		return { i, k, complete };
	}
	return { pos + 2, esc_kind::other, true };
}

struct utf8_char {
	uint32_t cp = 0;
	size_t bytes = 1;
};

utf8_char decode_utf8(std::string_view s, size_t pos) noexcept {
	unsigned char b0 = static_cast<unsigned char>(s[pos]);
	if (b0 < 0x80) return { b0, 1 };
	if (b0 >= 0xC2 && b0 <= 0xDF && pos + 1 < s.size()) {
		unsigned char b1 = static_cast<unsigned char>(s[pos + 1]);
		if ((b1 & 0xC0) == 0x80)
			return { (static_cast<uint32_t>(b0 & 0x1F) << 6) | (b1 & 0x3F), 2 };
	}
	else if (b0 >= 0xE0 && b0 <= 0xEF && pos + 2 < s.size()) {
		unsigned char b1 = static_cast<unsigned char>(s[pos + 1]);
		unsigned char b2 = static_cast<unsigned char>(s[pos + 2]);
		if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
			uint32_t cp = (static_cast<uint32_t>(b0 & 0x0F) << 12) | (static_cast<uint32_t>(b1 & 0x3F) << 6) | (b2 & 0x3F);
			if (cp >= 0x800 && (cp < 0xD800 || cp > 0xDFFF))
				return { cp, 3 };
		}
	}
	else if (b0 >= 0xF0 && b0 <= 0xF4 && pos + 3 < s.size()) {
		unsigned char b1 = static_cast<unsigned char>(s[pos + 1]);
		unsigned char b2 = static_cast<unsigned char>(s[pos + 2]);
		unsigned char b3 = static_cast<unsigned char>(s[pos + 3]);
		if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80) {
			uint32_t cp = (static_cast<uint32_t>(b0 & 0x07) << 18) | (static_cast<uint32_t>(b1 & 0x3F) << 12)
				| (static_cast<uint32_t>(b2 & 0x3F) << 6) | (b3 & 0x3F);
			if (cp >= 0x10000 && cp <= 0x10FFFF)
				return { cp, 4 };
		}
	}
	return { 0xFFFD, 1 };
}

size_t codepoint_width(uint32_t cp) noexcept {
	if (cp == 0) return 0;
	if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) return 0;
	if ((cp >= 0x0300 && cp <= 0x036F)
		|| (cp >= 0x1AB0 && cp <= 0x1AFF)
		|| (cp >= 0x1DC0 && cp <= 0x1DFF)
		|| (cp >= 0x200B && cp <= 0x200F)
		|| (cp >= 0x20D0 && cp <= 0x20FF)
		|| (cp >= 0xFE00 && cp <= 0xFE0F)
		|| (cp >= 0xFE20 && cp <= 0xFE2F))
		return 0;
	if ((cp >= 0x1100 && cp <= 0x115F)
		|| cp == 0x2329 || cp == 0x232A
		|| (cp >= 0x2E80 && cp <= 0x303E)
		|| (cp >= 0x3040 && cp <= 0xA4CF)
		|| (cp >= 0xAC00 && cp <= 0xD7A3)
		|| (cp >= 0xF900 && cp <= 0xFAFF)
		|| (cp >= 0xFE10 && cp <= 0xFE19)
		|| (cp >= 0xFE30 && cp <= 0xFE6F)
		|| (cp >= 0xFF00 && cp <= 0xFF60)
		|| (cp >= 0xFFE0 && cp <= 0xFFE6)
		|| (cp >= 0x1F300 && cp <= 0x1FAFF)
		|| (cp >= 0x20000 && cp <= 0x3FFFD))
		return 2;
	return 1;
}

bool contains_ci(std::string_view hay, std::string_view needle) noexcept {
	if (needle.empty() || hay.size() < needle.size()) return false;
	for (size_t i = 0; i + needle.size() <= hay.size(); ++i) {
		bool ok = true;
		for (size_t j = 0; j < needle.size(); ++j) {
			char a = hay[i + j];
			char b = needle[j];
			if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
			if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
			if (a != b) { ok = false; break; }
		}
		if (ok) return true;
	}
	return false;
}

bool is_dumb_term() noexcept {
	if (auto term = platform::get_env("TERM"); term && *term == "dumb")
		return true;
	return false;
}

bool detect_color_env(const platform::console_caps& caps) noexcept {
	if (auto no_color = platform::get_env("NO_COLOR"); no_color && !no_color->empty())
		return false;
	if (auto force = platform::get_env("CLICOLOR_FORCE"); force && !force->empty() && *force != "0")
		return true;
	if (auto force = platform::get_env("FORCE_COLOR"); force && !force->empty())
		return *force != "0";
	if (auto clicolor = platform::get_env("CLICOLOR"); clicolor && *clicolor == "0")
		return false;
	if (!caps.is_tty || !caps.vt_enabled || is_dumb_term())
		return false;
	return true;
}

bool detect_unicode_env(const platform::console_caps& caps) noexcept {
	if (!caps.utf8_output || is_dumb_term()) return false;
	for (const char* name : { "LC_ALL", "LC_CTYPE", "LANG" }) {
		if (auto val = platform::get_env(name); val && !val->empty())
			return contains_ci(*val, "utf-8") || contains_ci(*val, "utf8");
	}
	return true;
}

std::string sanitize_live_line(std::string_view raw) {
	std::string out;
	out.reserve(raw.size());
	size_t col = 0;
	for (size_t i = 0; i < raw.size(); ) {
		char c = raw[i];
		if (c == '\r' || c == '\n') break;
		if (c == '\t') {
			size_t spaces = 4 - (col % 4);
			out.append(spaces, ' ');
			col += spaces;
			++i;
			continue;
		}
		if (c == '\033') {
			auto esc = parse_ansi_escape(raw, i);
			if (esc.complete && ((esc.kind == esc_kind::csi && raw[esc.next - 1] == 'm')
				|| esc.kind == esc_kind::osc8_open || esc.kind == esc_kind::osc8_close))
				out.append(raw.substr(i, esc.next - i));
			i = esc.next;
			continue;
		}
		unsigned char uc = static_cast<unsigned char>(c);
		if (uc < 0x20 || uc == 0x7F) {
			++i;
			continue;
		}
		auto ch = decode_utf8(raw, i);
		out.append(raw.substr(i, ch.bytes));
		col += codepoint_width(ch.cp);
		i += ch.bytes;
	}
	return out;
}

struct renderer_holder {
	std::mutex call_mutex;
	live_render_fn fn;
	explicit renderer_holder(live_render_fn f) : fn(std::move(f)) {}
};

struct slot_state {
	uint64_t id = 0;
	bool active = true;
	uint64_t revision = 1;
	std::shared_ptr<renderer_holder> renderer;
	std::vector<std::string> lines;
};

struct console_runtime {
	std::mutex mutex;
	init_option opts;
	bool initialized = false;
	bool cached_tty = false;
	bool cached_color = false;
	bool cached_unicode = true;
	bool cached_live = false;
	bool user_suspended = false;
	bool at_line_start = true;
	uint64_t next_id = 1;
	std::vector<std::shared_ptr<slot_state>> slots;
	std::string last_frame;
	std::atomic_size_t active_slot_count{ 0 };
	std::atomic_bool refresh_busy{ false };

	void recompute_caps_locked() noexcept {
		auto caps = platform::query_console_caps();
		cached_tty = caps.is_tty;

		if (opts.color == mode::always) cached_color = true;
		else if (opts.color == mode::never) cached_color = false;
		else cached_color = detect_color_env(caps);

		if (opts.unicode == mode::always) cached_unicode = true;
		else if (opts.unicode == mode::never) cached_unicode = false;
		else cached_unicode = detect_unicode_env(caps);

		if (opts.live == mode::always) cached_live = true;
		else if (opts.live == mode::never) cached_live = false;
		else cached_live = caps.is_tty && caps.vt_enabled && !is_dumb_term();

		initialized = true;
	}

	void ensure_init_locked() noexcept {
		if (!initialized) recompute_caps_locked();
	}

	int effective_width_locked() const noexcept {
		if (opts.width_override > 0) return opts.width_override;
		int w = platform::stdout_width();
		return w > 0 ? w : 80;
	}

	int effective_height_locked() const noexcept {
		if (opts.height_override > 0) return opts.height_override;
		int h = platform::stdout_height();
		return h > 0 ? h : 24;
	}

	void append_clear_live(std::string& out, size_t n) const {
		if (n == 0) return;
		if (n > 1) {
			out += "\033[";
			char buf[24];
			size_t len = write_uint_stack(buf, n - 1);
			out.append(buf, len);
			out.push_back('A');
		}
		out += "\r\033[J";
	}

	std::string build_live_frame_locked(size_t& out_line_count) const {
		int w = effective_width_locked();
		int h = effective_height_locked();
		size_t max_cols = w > 1 ? static_cast<size_t>(w - 1) : 1;
		size_t max_rows = h > 1 ? static_cast<size_t>(h - 1) : 1;
		std::string frame;
		out_line_count = 0;
		for (const auto& slot : slots) {
			for (const auto& raw_line : slot->lines) {
				if (out_line_count >= max_rows) return frame;
				if (out_line_count > 0) frame.push_back('\n');
				std::string clean = sanitize_live_line(raw_line);
				if (visible_width(clean) > max_cols)
					frame += truncate(clean, max_cols);
				else
					frame += clean;
				++out_line_count;
			}
		}
		return frame;
	}

	io::status write_raw_stdout(std::string_view data, bool do_flush) noexcept {
		if (!data.empty()) {
			if (std::fwrite(data.data(), 1, data.size(), stdout) != data.size())
				return std::unexpected(io::errc::io_error);
		}
		if (do_flush && std::fflush(stdout) != 0)
			return std::unexpected(io::errc::io_error);
		return {};
	}

	io::status clear_drawn_live_locked() noexcept {
		size_t prev_lines = g_drawn_lines.load(std::memory_order_acquire);
		if (prev_lines == 0) {
			last_frame.clear();
			return {};
		}
		std::string out;
		out.reserve(48);
		bool sync = opts.synchronized_output && cached_live;
		if (sync) {
			out += "\033[?2026h";
			g_in_sync_output.store(true, std::memory_order_release);
		}
		append_clear_live(out, prev_lines);
		if (sync) out += "\033[?2026l";
		auto st = write_raw_stdout(out, true);
		g_in_sync_output.store(false, std::memory_order_release);
		if (st) {
			last_frame.clear();
			g_drawn_lines.store(0, std::memory_order_release);
		}
		return st;
	}

	io::status commit_live_locked(bool force_redraw) noexcept {
		if (g_emergency_suspended.load(std::memory_order_acquire) || user_suspended) return {};
		ensure_init_locked();
		if (!cached_live || !at_line_start) return {};

		size_t new_lines = 0;
		std::string frame = build_live_frame_locked(new_lines);
		size_t prev_lines = g_drawn_lines.load(std::memory_order_acquire);

		if (!force_redraw && new_lines == prev_lines && frame == last_frame)
			return {};
		if (prev_lines == 0 && new_lines == 0)
			return {};

		std::string out;
		out.reserve(frame.size() + 64);
		bool sync = opts.synchronized_output;
		if (sync) {
			out += "\033[?2026h";
			g_in_sync_output.store(true, std::memory_order_release);
		}
		append_clear_live(out, prev_lines);
		if (new_lines > 0) out += frame;
		if (sync) out += "\033[?2026l";

		auto st = write_raw_stdout(out, true);
		g_in_sync_output.store(false, std::memory_order_release);
		if (st) {
			last_frame = std::move(frame);
			g_drawn_lines.store(new_lines, std::memory_order_release);
		}
		return st;
	}

	io::status write_text_locked(std::string_view text) noexcept {
		if (text.empty()) return {};
		ensure_init_locked();

		size_t prev_lines = g_drawn_lines.load(std::memory_order_acquire);
		bool ends_nl = text.back() == '\n';

		if (!at_line_start && prev_lines == 0) {
			auto st = write_raw_stdout(text, false);
			if (st) {
				at_line_start = ends_nl;
				if (ends_nl && !g_emergency_suspended.load(std::memory_order_acquire) && !user_suspended && cached_live && !slots.empty())
					(void)commit_live_locked(true);
			}
			return st;
		}

		bool can_redraw = !g_emergency_suspended.load(std::memory_order_acquire) && !user_suspended && cached_live && !slots.empty() && ends_nl;
		size_t new_lines = 0;
		std::string frame;
		if (can_redraw)
			frame = build_live_frame_locked(new_lines);

		if (prev_lines == 0 && new_lines == 0) {
			auto st = write_raw_stdout(text, false);
			if (st) at_line_start = ends_nl;
			return st;
		}

		std::string out;
		out.reserve(text.size() + frame.size() + 64);
		bool sync = opts.synchronized_output && cached_live;
		if (sync) {
			out += "\033[?2026h";
			g_in_sync_output.store(true, std::memory_order_release);
		}
		append_clear_live(out, prev_lines);
		out.append(text);
		if (new_lines > 0) out += frame;
		if (sync) out += "\033[?2026l";

		auto st = write_raw_stdout(out, true);
		g_in_sync_output.store(false, std::memory_order_release);
		if (st) {
			at_line_start = ends_nl;
			last_frame = new_lines > 0 ? std::move(frame) : std::string{};
			g_drawn_lines.store(new_lines, std::memory_order_release);
		}
		return st;
	}
};

console_runtime& runtime() noexcept {
	static console_runtime* rt = new console_runtime();
	return *rt;
}

}

void style::append_sgr(std::string& out) const {
	if (empty()) return;
	out += "\033[";
	bool first = true;
	auto sep = [&] {
		if (!first) out.push_back(';');
		first = false;
	};
	if (contains_all(attrs, attr::bold)) { sep(); out.push_back('1'); }
	if (contains_all(attrs, attr::dim)) { sep(); out.push_back('2'); }
	if (contains_all(attrs, attr::italic)) { sep(); out.push_back('3'); }
	if (contains_all(attrs, attr::underline)) { sep(); out.push_back('4'); }
	if (contains_all(attrs, attr::reverse)) { sep(); out.push_back('7'); }
	if (contains_all(attrs, attr::strikethrough)) { sep(); out.push_back('9'); }

	auto append_color = [&](const color& c, bool bg) {
		switch (c.type) {
			case color::kind::none: break;
			case color::kind::basic: {
				sep();
				uint8_t base = c.r < 8 ? (bg ? 40 : 30) : (bg ? 100 : 90);
				append_uint(out, static_cast<uint8_t>(base + (c.r & 7)));
				break;
			}
			case color::kind::ansi256:
				sep();
				out += bg ? "48;5;" : "38;5;";
				append_uint(out, c.r);
				break;
			case color::kind::rgb:
				sep();
				out += bg ? "48;2;" : "38;2;";
				append_uint(out, c.r); out.push_back(';');
				append_uint(out, c.g); out.push_back(';');
				append_uint(out, c.b);
				break;
		}
	};

	append_color(fg_color, false);
	append_color(bg_color, true);
	out.push_back('m');
}

std::string style::to_sgr() const {
	std::string out;
	append_sgr(out);
	return out;
}

size_t visible_width(std::string_view s) noexcept {
	size_t w = 0;
	for (size_t i = 0; i < s.size(); ) {
		if (s[i] == '\033') {
			i = parse_ansi_escape(s, i).next;
			continue;
		}
		auto ch = decode_utf8(s, i);
		w += codepoint_width(ch.cp);
		i += ch.bytes;
	}
	return w;
}

std::string strip_ansi(std::string_view s) {
	std::string out;
	out.reserve(s.size());
	for (size_t i = 0; i < s.size(); ) {
		if (s[i] == '\033') {
			i = parse_ansi_escape(s, i).next;
			continue;
		}
		out.push_back(s[i++]);
	}
	return out;
}

std::string truncate(std::string_view s, size_t max_cols, std::string_view ellipsis) {
	if (visible_width(s) <= max_cols) return std::string(s);
	size_t ell_w = visible_width(ellipsis);
	size_t budget = max_cols > ell_w ? max_cols - ell_w : 0;

	std::string out;
	out.reserve(s.size() + 24);
	size_t cur_w = 0;
	bool saw_csi = false;
	bool in_osc8 = false;
	for (size_t i = 0; i < s.size(); ) {
		if (s[i] == '\033') {
			auto esc = parse_ansi_escape(s, i);
			if (esc.complete) {
				out.append(s.substr(i, esc.next - i));
				if (esc.kind == esc_kind::csi) saw_csi = true;
				else if (esc.kind == esc_kind::osc8_open) in_osc8 = true;
				else if (esc.kind == esc_kind::osc8_close) in_osc8 = false;
			}
			i = esc.next;
			continue;
		}
		auto ch = decode_utf8(s, i);
		size_t cw = codepoint_width(ch.cp);
		if (cur_w + cw > budget) break;
		out.append(s.substr(i, ch.bytes));
		cur_w += cw;
		i += ch.bytes;
	}
	if (in_osc8) out += "\033]8;;\033\\";
	if (saw_csi) out.append(reset_sgr);
	if (ell_w <= max_cols) out.append(ellipsis);
	return out;
}

void init(init_option opt) noexcept {
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	(void)rt.clear_drawn_live_locked();
	rt.opts = opt;
	rt.user_suspended = false;
	g_emergency_suspended.store(false, std::memory_order_release);
	rt.last_frame.clear();
	rt.recompute_caps_locked();
	if (rt.cached_live && !rt.slots.empty())
		(void)rt.commit_live_locked(true);
}

void set_options(init_option opt) noexcept {
	init(opt);
}

init_option options() noexcept {
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	rt.ensure_init_locked();
	return rt.opts;
}

bool is_tty() noexcept {
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	rt.ensure_init_locked();
	return rt.cached_tty;
}

bool color_enabled() noexcept {
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	rt.ensure_init_locked();
	return rt.cached_color;
}

bool unicode_enabled() noexcept {
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	rt.ensure_init_locked();
	return rt.cached_unicode;
}

bool live_enabled() noexcept {
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	rt.ensure_init_locked();
	return rt.cached_live;
}

bool live_suspended() noexcept {
	if (g_emergency_suspended.load(std::memory_order_acquire)) return true;
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	return rt.user_suspended;
}

int width() noexcept {
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	rt.ensure_init_locked();
	return rt.effective_width_locked();
}

int height() noexcept {
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	rt.ensure_init_locked();
	return rt.effective_height_locked();
}

live_slot create_live_slot(live_render_fn renderer) {
	auto holder = renderer ? std::make_shared<renderer_holder>(std::move(renderer)) : std::shared_ptr<renderer_holder>{};
	auto slot = std::make_shared<slot_state>();
	slot->renderer = std::move(holder);

	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	rt.ensure_init_locked();
	uint64_t id = rt.next_id++;
	slot->id = id;
	rt.slots.push_back(std::move(slot));
	rt.active_slot_count.store(rt.slots.size(), std::memory_order_release);
	return live_slot(id);
}

bool has_live_slots() noexcept {
	return runtime().active_slot_count.load(std::memory_order_acquire) > 0;
}

void live_slot::set_renderer(live_render_fn fn) {
	uint64_t target = id_.load(std::memory_order_acquire);
	if (target == 0) return;
	auto next = fn ? std::make_shared<renderer_holder>(std::move(fn)) : std::shared_ptr<renderer_holder>{};
	std::shared_ptr<renderer_holder> retired;
	{
		auto& rt = runtime();
		std::lock_guard guard(rt.mutex);
		for (auto& s : rt.slots) {
			if (s->id == target) {
				retired = std::exchange(s->renderer, std::move(next));
				++s->revision;
				break;
			}
		}
	}
	if (retired && t_rendering_slot_id != target)
		std::lock_guard drain(retired->call_mutex);
}

void live_slot::set_lines(std::vector<std::string> lines) {
	uint64_t target = id_.load(std::memory_order_acquire);
	if (target == 0) return;
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	for (auto& s : rt.slots) {
		if (s->id == target) {
			s->lines = std::move(lines);
			++s->revision;
			break;
		}
	}
	(void)rt.commit_live_locked(false);
}

void live_slot::set_line(std::string line) {
	std::vector<std::string> lines;
	if (!line.empty()) lines.push_back(std::move(line));
	set_lines(std::move(lines));
}

void live_slot::clear() {
	set_lines({});
}

void live_slot::close(bool leave_output) {
	uint64_t target = id_.exchange(0, std::memory_order_acq_rel);
	if (target == 0) return;

	std::shared_ptr<slot_state> removed;
	std::shared_ptr<renderer_holder> retired_renderer;
	{
		auto& rt = runtime();
		std::lock_guard guard(rt.mutex);
		std::string left;
		auto it = std::find_if(rt.slots.begin(), rt.slots.end(), [target](const auto& s) { return s->id == target; });
		if (it != rt.slots.end()) {
			removed = std::move(*it);
			removed->active = false;
			++removed->revision;
			retired_renderer = std::move(removed->renderer);
			if (leave_output && rt.cached_live) {
				for (const auto& l : removed->lines) {
					left += sanitize_live_line(l);
					left.push_back('\n');
				}
			}
			rt.slots.erase(it);
			rt.active_slot_count.store(rt.slots.size(), std::memory_order_release);
		}
		if (!left.empty())
			(void)rt.write_text_locked(left);
		else
			(void)rt.commit_live_locked(true);
	}
	if (retired_renderer && t_rendering_slot_id != target)
		std::lock_guard drain(retired_renderer->call_mutex);
}

void refresh_live() noexcept {
	if (g_emergency_suspended.load(std::memory_order_acquire)) return;
	auto& rt = runtime();
	if (rt.active_slot_count.load(std::memory_order_acquire) == 0) return;
	if (rt.refresh_busy.exchange(true, std::memory_order_acq_rel)) return;

	struct busy_guard {
		std::atomic_bool& f;
		~busy_guard() { f.store(false, std::memory_order_release); }
	} guard_busy{ rt.refresh_busy };

	struct task_item {
		std::shared_ptr<slot_state> slot;
		std::shared_ptr<renderer_holder> holder;
		uint64_t rev = 0;
	};

	int w = 80;
	std::vector<task_item> tasks;
	{
		std::lock_guard guard(rt.mutex);
		rt.ensure_init_locked();
		if (rt.user_suspended || !rt.cached_live || rt.slots.empty()) return;
		w = rt.effective_width_locked();
		tasks.reserve(rt.slots.size());
		for (const auto& s : rt.slots)
			if (s->renderer) tasks.push_back({ s, s->renderer, s->revision });
	}

	std::vector<std::pair<task_item, std::vector<std::string>>> results;
	results.reserve(tasks.size());
	for (auto& item : tasks) {
		std::vector<std::string> lines;
		{
			std::lock_guard call_lock(item.holder->call_mutex);
			uint64_t prev_id = std::exchange(t_rendering_slot_id, item.slot->id);
			try { item.holder->fn(w, lines); }
			catch (...) {}
			t_rendering_slot_id = prev_id;
		}
		results.emplace_back(std::move(item), std::move(lines));
	}

	{
		std::lock_guard guard(rt.mutex);
		for (auto& [item, lines] : results) {
			if (item.slot->active && item.slot->revision == item.rev)
				item.slot->lines = std::move(lines);
		}
		(void)rt.commit_live_locked(false);
	}
}

void suspend_live() noexcept {
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	rt.user_suspended = true;
	(void)rt.clear_drawn_live_locked();
}

void resume_live() noexcept {
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	rt.user_suspended = false;
	if (!g_emergency_suspended.load(std::memory_order_acquire) && rt.cached_live && !rt.slots.empty())
		(void)rt.commit_live_locked(true);
}

void emergency_suspend_live() noexcept {
	g_emergency_suspended.store(true, std::memory_order_seq_cst);
	bool was_sync = g_in_sync_output.exchange(false, std::memory_order_acq_rel);
	size_t n = g_drawn_lines.exchange(0, std::memory_order_acq_rel);
	if (!was_sync && n == 0) return;

	char buf[96];
	size_t pos = 0;
	auto append_lit = [&](std::string_view sv) noexcept {
		for (char c : sv)
			if (pos < sizeof(buf)) buf[pos++] = c;
	};
	if (was_sync) append_lit("\033[?2026l");
	if (n > 1) {
		append_lit("\033[");
		if (pos + 24 < sizeof(buf))
			pos += write_uint_stack(buf + pos, n - 1);
		append_lit("A");
	}
	if (n > 0) append_lit("\r\033[J");
	append_lit("\033[0m");
	platform::write_stdout(buf, pos);
}

io::status write_output(std::string_view text) noexcept {
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	return rt.write_text_locked(text);
}

io::status flush_output() noexcept {
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	return rt.write_raw_stdout({}, true);
}

}
