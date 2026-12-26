#include "console.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdio>
#include <mutex>

namespace spaceless::console {

namespace {

void append_uint(std::string& out, uint8_t v) {
	char buf[8];
	auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), v);
	if (ec == std::errc{}) out.append(buf, static_cast<size_t>(p - buf));
}

size_t skip_ansi_escape(std::string_view s, size_t pos) noexcept {
	if (pos >= s.size() || s[pos] != '\033') return pos;
	if (pos + 1 >= s.size()) return s.size();
	char next = s[pos + 1];
	if (next == '[') {
		size_t i = pos + 2;
		while (i < s.size()) {
			unsigned char c = static_cast<unsigned char>(s[i++]);
			if (c >= 0x40 && c <= 0x7E) return i;
		}
		return s.size();
	}
	if (next == ']') {
		size_t i = pos + 2;
		while (i < s.size()) {
			if (s[i] == '\007') return i + 1;
			if (s[i] == '\033' && i + 1 < s.size() && s[i + 1] == '\\') return i + 2;
			++i;
		}
		return s.size();
	}
	return pos + 2;
}

struct utf8_char {
	uint32_t cp = 0;
	size_t bytes = 1;
};

utf8_char decode_utf8(std::string_view s, size_t pos) noexcept {
	unsigned char b0 = static_cast<unsigned char>(s[pos]);
	if (b0 < 0x80) return { b0, 1 };
	if ((b0 & 0xE0) == 0xC0 && pos + 1 < s.size()) {
		unsigned char b1 = static_cast<unsigned char>(s[pos + 1]);
		if ((b1 & 0xC0) == 0x80)
			return { (static_cast<uint32_t>(b0 & 0x1F) << 6) | (b1 & 0x3F), 2 };
	}
	else if ((b0 & 0xF0) == 0xE0 && pos + 2 < s.size()) {
		unsigned char b1 = static_cast<unsigned char>(s[pos + 1]);
		unsigned char b2 = static_cast<unsigned char>(s[pos + 2]);
		if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80)
			return { (static_cast<uint32_t>(b0 & 0x0F) << 12) | (static_cast<uint32_t>(b1 & 0x3F) << 6) | (b2 & 0x3F), 3 };
	}
	else if ((b0 & 0xF8) == 0xF0 && pos + 3 < s.size()) {
		unsigned char b1 = static_cast<unsigned char>(s[pos + 1]);
		unsigned char b2 = static_cast<unsigned char>(s[pos + 2]);
		unsigned char b3 = static_cast<unsigned char>(s[pos + 3]);
		if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80)
			return { (static_cast<uint32_t>(b0 & 0x07) << 18) | (static_cast<uint32_t>(b1 & 0x3F) << 12) | (static_cast<uint32_t>(b2 & 0x3F) << 6) | (b3 & 0x3F), 4 };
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

bool detect_color_env(bool tty) noexcept {
	if (auto no_color = platform::get_env("NO_COLOR"); no_color && !no_color->empty())
		return false;
	if (auto force = platform::get_env("CLICOLOR_FORCE"); force && !force->empty() && *force != "0")
		return true;
	if (auto force = platform::get_env("FORCE_COLOR"); force && !force->empty() && *force != "0")
		return true;
	if (auto clicolor = platform::get_env("CLICOLOR"); clicolor && *clicolor == "0")
		return false;
	if (!tty) return false;
	if (auto term = platform::get_env("TERM"); term && *term == "dumb")
		return false;
	return true;
}

bool detect_unicode_env() noexcept {
	for (const char* name : { "LC_ALL", "LC_CTYPE", "LANG" }) {
		if (auto val = platform::get_env(name); val && !val->empty())
			return contains_ci(*val, "utf-8") || contains_ci(*val, "utf8");
	}
	return true;
}

struct slot_entry {
	uint64_t id = 0;
	live_render_fn renderer;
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
	bool at_line_start = true;
	uint64_t next_id = 1;
	std::vector<slot_entry> slots;
	std::string last_frame;
	std::atomic_size_t active_slot_count = 0;
	std::atomic_size_t drawn_lines = 0;
	std::atomic_bool suspended = false;

	void recompute_caps_locked() noexcept {
		cached_tty = platform::is_stdout_tty();
		if (cached_tty) (void)platform::enable_virtual_terminal();

		if (opts.color == mode::always) cached_color = true;
		else if (opts.color == mode::never) cached_color = false;
		else cached_color = detect_color_env(cached_tty);

		if (opts.unicode == mode::always) cached_unicode = true;
		else if (opts.unicode == mode::never) cached_unicode = false;
		else cached_unicode = detect_unicode_env();

		if (opts.live == mode::always) cached_live = true;
		else if (opts.live == mode::never) cached_live = false;
		else {
			auto term = platform::get_env("TERM");
			cached_live = cached_tty && (!term || *term != "dumb");
		}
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

	void append_clear_live(std::string& out, size_t n) const {
		if (n == 0) return;
		if (n > 1) {
			out += "\033[";
			char buf[24];
			auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), n - 1);
			if (ec == std::errc{}) out.append(buf, static_cast<size_t>(p - buf));
			out.push_back('A');
		}
		out += "\r\033[J";
	}

	std::string build_live_frame_locked(size_t& out_line_count) const {
		int w = effective_width_locked();
		size_t max_cols = w > 1 ? static_cast<size_t>(w - 1) : 1;
		std::string frame;
		out_line_count = 0;
		for (const auto& slot : slots) {
			for (const auto& raw_line : slot.lines) {
				if (out_line_count > 0) frame.push_back('\n');
				std::string_view sv = raw_line;
				if (auto nl = sv.find_first_of("\r\n"); nl != std::string_view::npos)
					sv = sv.substr(0, nl);
				if (visible_width(sv) > max_cols)
					frame += truncate(sv, max_cols);
				else
					frame += sv;
				++out_line_count;
			}
		}
		return frame;
	}

	void commit_live_locked(bool force_redraw) noexcept {
		if (suspended.load(std::memory_order_acquire)) return;
		ensure_init_locked();
		if (!cached_live || !at_line_start) return;

		size_t new_lines = 0;
		std::string frame = build_live_frame_locked(new_lines);
		size_t prev_lines = drawn_lines.load(std::memory_order_acquire);

		if (!force_redraw && new_lines == prev_lines && frame == last_frame)
			return;
		if (prev_lines == 0 && new_lines == 0)
			return;

		std::string out;
		out.reserve(frame.size() + 64);
		if (opts.synchronized_output) out += "\033[?2026h";
		append_clear_live(out, prev_lines);
		if (new_lines > 0) out += frame;
		if (opts.synchronized_output) out += "\033[?2026l";

		(void)std::fwrite(out.data(), 1, out.size(), stdout);
		(void)std::fflush(stdout);
		last_frame = std::move(frame);
		drawn_lines.store(new_lines, std::memory_order_release);
	}

	void write_text_locked(std::string_view text) noexcept {
		if (text.empty()) return;
		ensure_init_locked();

		size_t prev_lines = drawn_lines.load(std::memory_order_acquire);
		bool can_redraw = !suspended.load(std::memory_order_acquire) && cached_live && !slots.empty();
		bool ends_nl = text.back() == '\n';

		if (prev_lines == 0 && (!can_redraw || !ends_nl)) {
			(void)std::fwrite(text.data(), 1, text.size(), stdout);
			at_line_start = ends_nl;
			return;
		}

		std::string out;
		out.reserve(text.size() + last_frame.size() + 64);
		if (opts.synchronized_output && cached_live) out += "\033[?2026h";
		append_clear_live(out, prev_lines);
		out.append(text);
		at_line_start = ends_nl;

		size_t new_lines = 0;
		if (can_redraw && ends_nl) {
			std::string frame = build_live_frame_locked(new_lines);
			if (new_lines > 0) out += frame;
			last_frame = std::move(frame);
		}
		else
			last_frame.clear();

		if (opts.synchronized_output && cached_live) out += "\033[?2026l";

		(void)std::fwrite(out.data(), 1, out.size(), stdout);
		if (new_lines > 0 || prev_lines > 0) (void)std::fflush(stdout);
		drawn_lines.store(new_lines, std::memory_order_release);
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
			i = skip_ansi_escape(s, i);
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
			i = skip_ansi_escape(s, i);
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
	out.reserve(s.size() + reset_sgr.size());
	size_t cur_w = 0;
	bool saw_ansi = false;
	for (size_t i = 0; i < s.size(); ) {
		if (s[i] == '\033') {
			size_t next = skip_ansi_escape(s, i);
			out.append(s.substr(i, next - i));
			saw_ansi = true;
			i = next;
			continue;
		}
		auto ch = decode_utf8(s, i);
		size_t cw = codepoint_width(ch.cp);
		if (cur_w + cw > budget) break;
		out.append(s.substr(i, ch.bytes));
		cur_w += cw;
		i += ch.bytes;
	}
	if (saw_ansi) out.append(reset_sgr);
	if (ell_w <= max_cols) out.append(ellipsis);
	return out;
}

void init(init_option opt) noexcept {
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	rt.opts = opt;
	rt.suspended.store(false, std::memory_order_release);
	rt.recompute_caps_locked();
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

int width() noexcept {
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	rt.ensure_init_locked();
	return rt.effective_width_locked();
}

live_slot create_live_slot(live_render_fn renderer) {
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	rt.ensure_init_locked();
	uint64_t id = rt.next_id++;
	rt.slots.push_back(slot_entry{ id, std::move(renderer), {} });
	rt.active_slot_count.store(rt.slots.size(), std::memory_order_release);
	return live_slot(id);
}

bool has_live_slots() noexcept {
	return runtime().active_slot_count.load(std::memory_order_acquire) > 0;
}

void live_slot::set_renderer(live_render_fn fn) {
	if (id_ == 0) return;
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	for (auto& s : rt.slots) {
		if (s.id == id_) {
			s.renderer = std::move(fn);
			break;
		}
	}
}

void live_slot::set_lines(std::vector<std::string> lines) {
	if (id_ == 0) return;
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	for (auto& s : rt.slots) {
		if (s.id == id_) {
			s.lines = std::move(lines);
			break;
		}
	}
	rt.commit_live_locked(false);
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
	if (id_ == 0) return;
	uint64_t target = std::exchange(id_, 0);
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	std::string left;
	auto it = std::find_if(rt.slots.begin(), rt.slots.end(), [target](const slot_entry& e) { return e.id == target; });
	if (it != rt.slots.end()) {
		if (leave_output && rt.cached_live) {
			for (const auto& l : it->lines) {
				left += l;
				left.push_back('\n');
			}
		}
		rt.slots.erase(it);
		rt.active_slot_count.store(rt.slots.size(), std::memory_order_release);
	}
	if (!left.empty())
		rt.write_text_locked(left);
	else
		rt.commit_live_locked(true);
}

void refresh_live() noexcept {
	auto& rt = runtime();
	if (rt.suspended.load(std::memory_order_acquire)) return;
	if (rt.active_slot_count.load(std::memory_order_acquire) == 0) return;

	int w = 80;
	std::vector<std::pair<uint64_t, live_render_fn>> pending;
	{
		std::lock_guard guard(rt.mutex);
		rt.ensure_init_locked();
		if (!rt.cached_live || rt.slots.empty()) return;
		w = rt.effective_width_locked();
		pending.reserve(rt.slots.size());
		for (const auto& s : rt.slots)
			if (s.renderer) pending.emplace_back(s.id, s.renderer);
	}

	std::vector<std::pair<uint64_t, std::vector<std::string>>> rendered;
	rendered.reserve(pending.size());
	for (auto& [id, fn] : pending) {
		std::vector<std::string> lines;
		try { fn(w, lines); }
		catch (...) {}
		rendered.emplace_back(id, std::move(lines));
	}

	{
		std::lock_guard guard(rt.mutex);
		for (auto& [id, lines] : rendered) {
			for (auto& s : rt.slots) {
				if (s.id == id) {
					s.lines = std::move(lines);
					break;
				}
			}
		}
		rt.commit_live_locked(false);
	}
}

void suspend_live() noexcept {
	auto& rt = runtime();
	rt.suspended.store(true, std::memory_order_seq_cst);
	size_t n = rt.drawn_lines.exchange(0, std::memory_order_acq_rel);
	if (n == 0) return;
	static constexpr std::string_view kClear = "\r\033[J\n";
	if (n > 1) {
		char buf[32];
		buf[0] = '\033';
		buf[1] = '[';
		auto [p, ec] = std::to_chars(buf + 2, buf + sizeof(buf) - 8, n - 1);
		if (ec == std::errc{}) {
			*p++ = 'A';
			*p++ = '\r';
			*p++ = '\033';
			*p++ = '[';
			*p++ = 'J';
			platform::write_stdout(buf, static_cast<size_t>(p - buf));
			return;
		}
	}
	platform::write_stdout(kClear.data(), kClear.size());
}

void write_output(std::string_view text) noexcept {
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	rt.write_text_locked(text);
}

void flush_output() noexcept {
	auto& rt = runtime();
	std::lock_guard guard(rt.mutex);
	(void)std::fflush(stdout);
}

}
