#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <meta>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "console.hpp"
#include "debug.hpp"
#include "io.hpp"

namespace spaceless {

enum class table_align : uint8_t {
	left,
	right,
	center,
};

enum class table_border : uint8_t {
	rounded,
	box,
	ascii,
	minimal,
	markdown,
	none,
};

struct color_scale {
	console::color low = console::color::rgb(80, 220, 120);
	console::color mid = console::color::rgb(245, 245, 245);
	console::color high = console::color::rgb(240, 85, 85);
	std::optional<double> pivot = std::nullopt;
	std::optional<double> min_val = std::nullopt;
	std::optional<double> max_val = std::nullopt;
	bool invert = false;
	bool background = false;
	bool per_column = false;

	[[nodiscard]] static constexpr color_scale green_to_red() noexcept { return {}; }
	[[nodiscard]] static constexpr color_scale red_to_green() noexcept {
		color_scale s;
		s.invert = true;
		return s;
	}
	[[nodiscard]] static constexpr color_scale diverging(double pivot_val = 0.0) noexcept {
		color_scale s;
		s.pivot = pivot_val;
		return s;
	}

	[[nodiscard]] constexpr color_scale inverted() const noexcept { auto s = *this; s.invert = !s.invert; return s; }
	[[nodiscard]] constexpr color_scale as_background() const noexcept { auto s = *this; s.background = true; return s; }
	[[nodiscard]] constexpr color_scale by_column() const noexcept { auto s = *this; s.per_column = true; return s; }
	[[nodiscard]] constexpr color_scale with_range(double lo, double hi) const noexcept { auto s = *this; s.min_val = lo; s.max_val = hi; return s; }
	[[nodiscard]] constexpr color_scale with_pivot(double p) const noexcept { auto s = *this; s.pivot = p; return s; }

	[[nodiscard]] console::style evaluate(double v, double lo, double hi) const noexcept;
};

struct color_rule {
	std::vector<std::string> col_names;
	std::vector<size_t> cols;
	std::vector<size_t> rows;
	color_scale scale;

	[[nodiscard]] static color_rule columns(std::vector<std::string> names, color_scale s, std::vector<size_t> rows = {}) {
		return { std::move(names), {}, std::move(rows), s };
	}
	[[nodiscard]] static color_rule indices(std::vector<size_t> cols, color_scale s, std::vector<size_t> rows = {}) {
		return { {}, std::move(cols), std::move(rows), s };
	}
};

struct table_render_option {
	table_border border = table_border::rounded;
	console::mode color = console::mode::auto_detect;
	console::mode unicode = console::mode::auto_detect;
	size_t cell_padding = 1;
	size_t max_col_width = 0;
	console::style header_style = console::style{}.bold();
	console::style border_style = console::style{}.dim();
};

struct csv_option {
	char delimiter = ',';
	bool has_header = true;
	bool parse_numbers = true;
};

class table {
public:
	struct cell {
		std::string text;
		std::optional<double> value;
		std::optional<console::style> style;
		std::optional<table_align> align;

		cell() = default;
		cell(std::string s) : text(std::move(s)) {}
		cell(std::string_view sv) : text(sv) {}
		cell(const char* s) : text(s ? s : "") {}
		cell(std::span<const std::byte> bytes) : text(reinterpret_cast<const char*>(bytes.data()), bytes.size()) {}
		cell(double v) : value(v) {}
		template<std::integral I>
		requires (!std::is_same_v<std::remove_cvref_t<I>, bool>)
		cell(I v) : value(static_cast<double>(v)) {}
		cell(bool b) : text(b ? "true" : "false") {}

		[[nodiscard]] cell with_style(console::style st) && { style = st; return std::move(*this); }
		[[nodiscard]] cell with_align(table_align a) && { align = a; return std::move(*this); }

		[[nodiscard]] std::string format_plain(int col_precision = -1) const;
	};

	class row_ref {
	public:
		row_ref(table& tbl, size_t row_idx) noexcept : tbl_(&tbl), row_idx_(row_idx) {}

		[[nodiscard]] cell& operator [] (std::string_view col_name) {
			size_t c = tbl_->ensure_column(col_name);
			return (*this)[c];
		}

		[[nodiscard]] cell& operator [] (size_t col_idx) {
			auto& row = tbl_->rows_[row_idx_];
			if (col_idx >= row.size()) row.resize(col_idx + 1);
			return row[col_idx];
		}

	private:
		table* tbl_;
		size_t row_idx_;
	};

	table() = default;
	explicit table(std::vector<std::string> headers, std::vector<color_rule> rules = {})
		: headers_(std::move(headers)), rules_(std::move(rules)) {}

	void set_headers(std::vector<std::string> headers) { headers_ = std::move(headers); }
	[[nodiscard]] const std::vector<std::string>& headers() const noexcept { return headers_; }

	[[nodiscard]] size_t ensure_column(std::string_view name);
	[[nodiscard]] std::optional<size_t> find_column(std::string_view name) const noexcept;

	void set_column_align(size_t col, table_align a);
	void set_column_align(std::string_view name, table_align a) { set_column_align(ensure_column(name), a); }
	void set_column_precision(size_t col, int prec);
	void set_column_precision(std::string_view name, int prec) { set_column_precision(ensure_column(name), prec); }

	void add_color_scale(std::vector<std::string> col_names, color_scale scale, std::vector<size_t> rows = {}) {
		rules_.push_back(color_rule::columns(std::move(col_names), scale, std::move(rows)));
	}
	void add_color_scale(std::vector<size_t> cols, color_scale scale, std::vector<size_t> rows = {}) {
		rules_.push_back(color_rule::indices(std::move(cols), scale, std::move(rows)));
	}
	void clear_color_scales() noexcept { rules_.clear(); }

	[[nodiscard]] row_ref add_row() {
		rows_.emplace_back();
		return { *this, rows_.size() - 1 };
	}

	void add_row(std::vector<cell> row) { rows_.push_back(std::move(row)); }

	template<typename... Args>
	requires (sizeof...(Args) > 0 && (std::constructible_from<cell, Args> && ...))
	void add_row(Args&&... args) {
		std::vector<cell> row;
		row.reserve(sizeof...(Args));
		(row.emplace_back(std::forward<Args>(args)), ...);
		rows_.push_back(std::move(row));
	}

	[[nodiscard]] size_t row_count() const noexcept { return rows_.size(); }
	[[nodiscard]] size_t col_count() const noexcept;
	[[nodiscard]] bool empty() const noexcept { return headers_.empty() && rows_.empty(); }

	[[nodiscard]] const std::vector<std::vector<cell>>& rows() const noexcept { return rows_; }
	[[nodiscard]] std::vector<std::vector<cell>>& rows() noexcept { return rows_; }
	[[nodiscard]] cell& at(size_t r, size_t c) { return rows_.at(r).at(c); }
	[[nodiscard]] const cell& at(size_t r, size_t c) const { return rows_.at(r).at(c); }

	[[nodiscard]] std::string render(const table_render_option& opt = {}) const;

	template<io::ByteWriter W>
	[[nodiscard]] io::status write_csv(W& writer, const csv_option& opt = {}) const {
		std::string s = to_csv(opt);
		return writer.write(io::as_bytes(s));
	}
	[[nodiscard]] std::string to_csv(const csv_option& opt = {}) const;

	[[nodiscard]] static table parse_csv(std::string_view input, const csv_option& opt = {});

	template<io::ByteReader R>
	[[nodiscard]] static io::result<table> from_csv(R& reader, const csv_option& opt = {}) {
		auto s = io::read_all_string(reader);
		if (!s) return std::unexpected(s.error());
		return parse_csv(*s, opt);
	}

	template<std::ranges::input_range R>
	[[nodiscard]] static table from_rows(const R& items, std::vector<color_rule> rules = {}) {
		using Elem = std::remove_cvref_t<std::ranges::range_value_t<R>>;
		std::vector<std::string> hdrs;
		collect_struct_headers<Elem>(hdrs);
		table tbl(std::move(hdrs), std::move(rules));
		for (const auto& item : items) {
			std::vector<cell> row;
			row.reserve(tbl.headers_.size());
			collect_struct_cells(item, row);
			tbl.add_row(std::move(row));
		}
		return tbl;
	}

private:
	template<typename T>
	static void collect_struct_headers(std::vector<std::string>& out) {
		constexpr auto r = std::meta::dealias(^^T);
		constexpr auto ctx = std::meta::access_context::unchecked();
		template for (constexpr auto b : std::define_static_array(std::meta::bases_of(r, ctx))) {
			using BaseT = typename [:std::meta::type_of(b):];
			collect_struct_headers<BaseT>(out);
		}
		template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(r, ctx))) {
			out.emplace_back(std::meta::identifier_of(m));
		}
	}

	template<typename T>
	static void collect_struct_cells(const T& item, std::vector<cell>& out) {
		constexpr auto r = std::meta::dealias(^^T);
		constexpr auto ctx = std::meta::access_context::unchecked();
		template for (constexpr auto b : std::define_static_array(std::meta::bases_of(r, ctx))) {
			using BaseT = typename [:std::meta::type_of(b):];
			collect_struct_cells(static_cast<const BaseT&>(item), out);
		}
		template for (constexpr auto m : std::define_static_array(std::meta::nonstatic_data_members_of(r, ctx))) {
			const auto& v = item.[:m:];
			using F = std::remove_cvref_t<decltype(v)>;
			if constexpr (std::is_same_v<F, bool>)
				out.emplace_back(v);
			else if constexpr (std::is_arithmetic_v<F>)
				out.emplace_back(static_cast<double>(v));
			else if constexpr (std::is_same_v<F, std::string> || std::is_same_v<F, std::string_view>)
				out.emplace_back(std::string(v));
			else
				out.emplace_back(std::format("{}", detail::format_arg(v)));
		}
	}

	std::vector<std::string> headers_;
	std::vector<std::vector<cell>> rows_;
	std::vector<std::optional<table_align>> col_aligns_;
	std::vector<int> col_precisions_;
	std::vector<color_rule> rules_;
};

}

template<>
struct std::formatter<spaceless::table> {
	spaceless::table_render_option opt;
	bool as_csv = false;

	template<typename ParseContext>
	constexpr auto parse(ParseContext& ctx) {
		auto it = ctx.begin();
		auto end = ctx.end();
		if (it != end && *it != '}') {
			std::string_view rem(&*it, static_cast<size_t>(end - it));
			if (rem.starts_with("csv")) {
				as_csv = true;
				return it + 3;
			}
			for (; it != end && *it != '}'; ++it) {
				switch (*it) {
					case 'c': opt.color = spaceless::console::mode::always; break;
					case 'p': opt.color = spaceless::console::mode::never; break;
					case 'm': opt.border = spaceless::table_border::markdown; break;
					case 'a': opt.border = spaceless::table_border::ascii; break;
					case 'b': opt.border = spaceless::table_border::box; break;
					case 'n': opt.border = spaceless::table_border::none; break;
					default: throw std::format_error("Invalid format specifier for table");
				}
			}
		}
		return it;
	}

	template<typename FmtContext>
	auto format(const spaceless::table& tbl, FmtContext& ctx) const {
		std::string s = as_csv ? tbl.to_csv() : tbl.render(opt);
		return std::format_to(ctx.out(), "{}", s);
	}
};
