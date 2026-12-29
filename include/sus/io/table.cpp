#include "table.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>

namespace spaceless {

namespace {

uint8_t lerp_u8(uint8_t a, uint8_t b, double t) noexcept {
	double v = std::lerp(static_cast<double>(a), static_cast<double>(b), std::clamp(t, 0.0, 1.0));
	return static_cast<uint8_t>(std::clamp(std::round(v), 0.0, 255.0));
}

console::color lerp_color(const console::color& a, const console::color& b, double t) noexcept {
	return console::color::rgb(lerp_u8(a.r, b.r, t), lerp_u8(a.g, b.g, t), lerp_u8(a.b, b.b, t));
}

struct border_glyphs {
	std::string_view tl, t, tr;
	std::string_view ml, m, mr;
	std::string_view bl, b, br;
	std::string_view h, v;
	bool draw_outer = true;
	bool draw_header_sep = true;
	bool draw_v = true;
};

border_glyphs get_border_glyphs(table_border style, bool use_unicode) noexcept {
	if (!use_unicode && (style == table_border::rounded || style == table_border::box))
		style = table_border::ascii;

	switch (style) {
		case table_border::rounded:
			return { "╭", "┬", "╮", "├", "┼", "┤", "╰", "┴", "╯", "─", "│", true, true, true };
		case table_border::box:
			return { "┌", "┬", "┐", "├", "┼", "┤", "└", "┴", "┘", "─", "│", true, true, true };
		case table_border::ascii:
			return { "+", "+", "+", "+", "+", "+", "+", "+", "+", "-", "|", true, true, true };
		case table_border::minimal:
			return { "", "", "", "", use_unicode ? "─" : "-", "", "", "", "", use_unicode ? "─" : "-", " ", false, true, false };
		case table_border::markdown:
			return { "", "", "", "|", "|", "|", "", "", "", "-", "|", false, true, true };
		case table_border::none:
			return { "", "", "", "", "", "", "", "", "", "", " ", false, false, false };
	}
	return { "+", "+", "+", "+", "+", "+", "+", "+", "+", "-", "|", true, true, true };
}

void append_padded(std::string& out, std::string_view text, size_t target_w, table_align align, size_t pad, const std::optional<console::style>& st, console::mode cmode, bool use_unicode) {
	std::string fitted;
	std::string_view shown = text;
	size_t vis = console::visible_width(shown);
	if (vis > target_w) {
		fitted = console::truncate(shown, target_w, use_unicode ? "…" : "...");
		shown = fitted;
		vis = console::visible_width(shown);
	}
	size_t rem = target_w > vis ? (target_w - vis) : 0;
	size_t left_sp = pad;
	size_t right_sp = pad;
	if (align == table_align::left) right_sp += rem;
	else if (align == table_align::right) left_sp += rem;
	else {
		left_sp += rem / 2;
		right_sp += rem - (rem / 2);
	}

	bool bg_fill = st.has_value() && !st->bg_color.empty() && console::resolve_color(cmode);
	if (bg_fill) {
		std::string full;
		full.reserve(shown.size() + left_sp + right_sp);
		full.append(left_sp, ' ');
		full.append(shown);
		full.append(right_sp, ' ');
		console::append_styled(out, full, *st, cmode);
	}
	else {
		out.append(left_sp, ' ');
		if (st.has_value()) console::append_styled(out, shown, *st, cmode);
		else out.append(shown);
		out.append(right_sp, ' ');
	}
}

void append_hrule(std::string& out, const std::vector<size_t>& widths, size_t pad, std::string_view left, std::string_view mid, std::string_view right, std::string_view h, const console::style& bst, console::mode cmode) {
	std::string line;
	line += left;
	for (size_t c = 0; c < widths.size(); ++c) {
		if (c > 0) line += mid;
		size_t n = widths[c] + pad * 2;
		for (size_t i = 0; i < n; ++i) line += h;
	}
	line += right;
	console::append_styled(out, line, bst, cmode);
	out.push_back('\n');
}

void append_csv_field(std::string& out, std::string_view field, char delim) {
	bool needs_quote = false;
	for (char c : field) {
		if (c == delim || c == '"' || c == '\n' || c == '\r') {
			needs_quote = true;
			break;
		}
	}
	if (!needs_quote) {
		out.append(field);
		return;
	}
	out.push_back('"');
	for (char c : field) {
		if (c == '"') out += "\"\"";
		else out.push_back(c);
	}
	out.push_back('"');
}

std::optional<double> try_parse_number(std::string_view s) noexcept {
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
	if (s.empty()) return std::nullopt;
	double v = 0.0;
	auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
	if (ec == std::errc{} && ptr == s.data() + s.size() && std::isfinite(v))
		return v;
	return std::nullopt;
}

std::optional<double> cell_numeric_value(const table::cell& c) noexcept {
	if (c.value.has_value())
		return std::isfinite(*c.value) ? c.value : std::nullopt;
	if (!c.text.empty())
		return try_parse_number(c.text);
	return std::nullopt;
}

}

console::style color_scale::evaluate(double v, double lo, double hi) const noexcept {
	if (!std::isfinite(v)) return {};
	console::color c_low = invert ? high : low;
	console::color c_high = invert ? low : high;

	console::color chosen = mid;
	if (pivot.has_value()) {
		double p = *pivot;
		double eff_lo = min_val.value_or(lo);
		double eff_hi = max_val.value_or(hi);
		if (v < p) {
			double denom = p - eff_lo;
			double t = (denom > 0.0) ? std::clamp((p - v) / denom, 0.0, 1.0) : 1.0;
			chosen = lerp_color(mid, c_low, t);
		}
		else if (v > p) {
			double denom = eff_hi - p;
			double t = (denom > 0.0) ? std::clamp((v - p) / denom, 0.0, 1.0) : 1.0;
			chosen = lerp_color(mid, c_high, t);
		}
		else
			chosen = mid;
	}
	else {
		double eff_lo = min_val.value_or(lo);
		double eff_hi = max_val.value_or(hi);
		double span = eff_hi - eff_lo;
		if (!(span > 0.0))
			chosen = mid;
		else {
			double t = std::clamp((v - eff_lo) / span, 0.0, 1.0);
			if (t <= 0.5) chosen = lerp_color(c_low, mid, t * 2.0);
			else chosen = lerp_color(mid, c_high, (t - 0.5) * 2.0);
		}
	}

	console::style st;
	if (background) {
		st = st.bg(chosen);
		double lum = 0.299 * chosen.r + 0.587 * chosen.g + 0.114 * chosen.b;
		st = st.fg(lum > 140.0 ? console::color::black : console::color::bright_white);
	}
	else
		st = st.fg(chosen);
	return st;
}

std::string table::cell::format_plain(int col_precision) const {
	if (!text.empty()) return text;
	if (value.has_value()) {
		if (!std::isfinite(*value)) return "--";
		if (col_precision >= 0) return std::format("{:.{}f}", *value, col_precision);
		return std::format("{:g}", *value);
	}
	return {};
}

std::optional<size_t> table::find_column(std::string_view name) const noexcept {
	for (size_t i = 0; i < headers_.size(); ++i)
		if (headers_[i] == name) return i;
	return std::nullopt;
}

size_t table::ensure_column(std::string_view name) {
	if (auto idx = find_column(name)) return *idx;
	headers_.emplace_back(name);
	return headers_.size() - 1;
}

void table::set_column_align(size_t col, table_align a) {
	if (col >= col_aligns_.size()) col_aligns_.resize(col + 1);
	col_aligns_[col] = a;
}

void table::set_column_precision(size_t col, int prec) {
	if (col >= col_precisions_.size()) col_precisions_.resize(col + 1, -1);
	col_precisions_[col] = prec;
}

size_t table::col_count() const noexcept {
	size_t n = headers_.size();
	for (const auto& r : rows_)
		if (r.size() > n) n = r.size();
	return n;
}

std::string table::render(const table_render_option& opt) const {
	size_t ncols = col_count();
	if (ncols == 0) return {};

	bool use_unicode = (opt.unicode == console::mode::always)
		|| (opt.unicode == console::mode::auto_detect && console::unicode_enabled());
	auto g = get_border_glyphs(opt.border, use_unicode);
	size_t pad = opt.border == table_border::none ? 1 : opt.cell_padding;

	std::vector<std::vector<std::string>> texts(rows_.size(), std::vector<std::string>(ncols));
	std::vector<std::vector<std::optional<console::style>>> styles(rows_.size(), std::vector<std::optional<console::style>>(ncols));
	std::vector<size_t> widths(ncols, 0);

	for (size_t c = 0; c < headers_.size(); ++c)
		widths[c] = std::max(widths[c], console::visible_width(headers_[c]));

	for (size_t r = 0; r < rows_.size(); ++r) {
		for (size_t c = 0; c < rows_[r].size(); ++c) {
			int prec = c < col_precisions_.size() ? col_precisions_[c] : -1;
			texts[r][c] = rows_[r][c].format_plain(prec);
			widths[c] = std::max(widths[c], console::visible_width(texts[r][c]));
		}
	}

	if (opt.max_col_width > 0) {
		for (size_t& w : widths)
			w = std::min(w, opt.max_col_width);
	}
	if (opt.border == table_border::markdown) {
		for (size_t& w : widths)
			if (w < 3) w = 3;
	}

	for (const auto& rule : rules_) {
		std::vector<size_t> target_rows;
		if (rule.rows.empty()) {
			target_rows.resize(rows_.size());
			for (size_t r = 0; r < rows_.size(); ++r) target_rows[r] = r;
		}
		else {
			for (size_t r : rule.rows)
				if (r < rows_.size()) target_rows.push_back(r);
		}
		if (target_rows.empty()) continue;

		std::vector<size_t> target_cols;
		for (const auto& cname : rule.col_names) {
			if (auto idx = find_column(cname))
				target_cols.push_back(*idx);
		}
		for (size_t c : rule.cols)
			if (c < ncols) target_cols.push_back(c);
		if (rule.col_names.empty() && rule.cols.empty()) {
			target_cols.resize(ncols);
			for (size_t c = 0; c < ncols; ++c) target_cols[c] = c;
		}
		if (target_cols.empty()) continue;

		auto apply_group = [&](const std::vector<size_t>& gr_cols) {
			double lo = std::numeric_limits<double>::infinity();
			double hi = -std::numeric_limits<double>::infinity();
			bool found = false;
			for (size_t r : target_rows) {
				for (size_t c : gr_cols) {
					if (c < rows_[r].size()) {
						if (auto v = cell_numeric_value(rows_[r][c])) {
							if (*v < lo) lo = *v;
							if (*v > hi) hi = *v;
							found = true;
						}
					}
				}
			}
			if (!found) return;
			for (size_t r : target_rows) {
				for (size_t c : gr_cols) {
					if (c < rows_[r].size()) {
						if (auto v = cell_numeric_value(rows_[r][c]))
							styles[r][c] = rule.scale.evaluate(*v, lo, hi);
					}
				}
			}
		};

		if (rule.scale.per_column) {
			for (size_t c : target_cols)
				apply_group({ c });
		}
		else
			apply_group(target_cols);
	}

	for (size_t r = 0; r < rows_.size(); ++r) {
		for (size_t c = 0; c < rows_[r].size(); ++c) {
			if (rows_[r][c].style.has_value())
				styles[r][c] = rows_[r][c].style;
		}
	}

	std::string out;
	out.reserve((rows_.size() + 4) * ncols * 16);

	if (g.draw_outer)
		append_hrule(out, widths, pad, g.tl, g.t, g.tr, g.h, opt.border_style, opt.color);

	if (!headers_.empty()) {
		if (g.draw_v) console::append_styled(out, g.v, opt.border_style, opt.color);
		for (size_t c = 0; c < ncols; ++c) {
			if (c > 0) console::append_styled(out, g.v, opt.border_style, opt.color);
			std::string_view htext = c < headers_.size() ? std::string_view(headers_[c]) : std::string_view{};
			table_align ha = (c < col_aligns_.size() && col_aligns_[c]) ? *col_aligns_[c] : table_align::left;
			append_padded(out, htext, widths[c], ha, pad, opt.header_style, opt.color, use_unicode);
		}
		if (g.draw_v) console::append_styled(out, g.v, opt.border_style, opt.color);
		out.push_back('\n');

		if (g.draw_header_sep)
			append_hrule(out, widths, pad, g.ml, g.m, g.mr, g.h, opt.border_style, opt.color);
	}

	for (size_t r = 0; r < rows_.size(); ++r) {
		if (g.draw_v) console::append_styled(out, g.v, opt.border_style, opt.color);
		for (size_t c = 0; c < ncols; ++c) {
			if (c > 0) console::append_styled(out, g.v, opt.border_style, opt.color);
			table_align a = table_align::left;
			if (c < rows_[r].size() && rows_[r][c].align) a = *rows_[r][c].align;
			else if (c < col_aligns_.size() && col_aligns_[c]) a = *col_aligns_[c];
			else if (c < rows_[r].size() && rows_[r][c].value.has_value()) a = table_align::right;
			append_padded(out, texts[r][c], widths[c], a, pad, styles[r][c], opt.color, use_unicode);
		}
		if (g.draw_v) console::append_styled(out, g.v, opt.border_style, opt.color);
		out.push_back('\n');
	}

	if (g.draw_outer)
		append_hrule(out, widths, pad, g.bl, g.b, g.br, g.h, opt.border_style, opt.color);

	if (!out.empty() && out.back() == '\n') out.pop_back();
	return out;
}

std::string table::to_csv(const csv_option& opt) const {
	size_t ncols = col_count();
	if (ncols == 0) return {};

	std::string out;
	if (!headers_.empty()) {
		for (size_t c = 0; c < ncols; ++c) {
			if (c > 0) out.push_back(opt.delimiter);
			if (c < headers_.size()) append_csv_field(out, headers_[c], opt.delimiter);
		}
		out.push_back('\n');
	}

	for (const auto& row : rows_) {
		for (size_t c = 0; c < ncols; ++c) {
			if (c > 0) out.push_back(opt.delimiter);
			if (c < row.size()) {
				int prec = c < col_precisions_.size() ? col_precisions_[c] : -1;
				append_csv_field(out, row[c].format_plain(prec), opt.delimiter);
			}
		}
		out.push_back('\n');
	}
	return out;
}

table table::parse_csv(std::string_view input, const csv_option& opt) {
	std::vector<std::vector<std::string>> raw_rows;
	std::vector<std::string> cur_row;
	std::string field;
	bool in_quotes = false;
	bool had_field = false;

	for (size_t i = 0; i < input.size(); ++i) {
		char c = input[i];
		if (in_quotes) {
			if (c == '"') {
				if (i + 1 < input.size() && input[i + 1] == '"') {
					field.push_back('"');
					++i;
				}
				else
					in_quotes = false;
			}
			else
				field.push_back(c);
		}
		else {
			if (c == '"' && field.empty() && !had_field) {
				in_quotes = true;
				had_field = true;
			}
			else if (c == opt.delimiter) {
				cur_row.push_back(std::move(field));
				field.clear();
				had_field = false;
			}
			else if (c == '\r' || c == '\n') {
				if (c == '\r' && i + 1 < input.size() && input[i + 1] == '\n') ++i;
				if (!cur_row.empty() || !field.empty() || had_field) {
					cur_row.push_back(std::move(field));
					field.clear();
					raw_rows.push_back(std::move(cur_row));
					cur_row.clear();
					had_field = false;
				}
			}
			else {
				field.push_back(c);
				had_field = true;
			}
		}
	}
	if (!cur_row.empty() || !field.empty() || had_field) {
		cur_row.push_back(std::move(field));
		raw_rows.push_back(std::move(cur_row));
	}

	table tbl;
	size_t start_row = 0;
	if (opt.has_header && !raw_rows.empty()) {
		tbl.set_headers(std::move(raw_rows[0]));
		start_row = 1;
	}
	for (size_t r = start_row; r < raw_rows.size(); ++r) {
		std::vector<cell> row;
		row.reserve(raw_rows[r].size());
		for (auto& s : raw_rows[r]) {
			if (opt.parse_numbers) {
				if (auto num = try_parse_number(s)) {
					row.emplace_back(*num);
					continue;
				}
			}
			row.emplace_back(std::move(s));
		}
		tbl.add_row(std::move(row));
	}
	return tbl;
}

}
