#pragma once

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "binary.hpp"
#include "json.hpp"
#include "text.hpp"

namespace spaceless::ser {

struct binary_tag {
	binary_options opt{};
};

struct json_tag {
	json_options opt{};
};

struct text_tag {
	text_options opt{};
};

[[nodiscard]] inline binary_tag binary(binary_options opt = {}) noexcept { return { opt }; }
[[nodiscard]] inline json_tag json(json_options opt = {}) noexcept { return { opt }; }
[[nodiscard]] inline text_tag text(text_options opt = {}) noexcept { return { opt }; }

using any_format = std::variant<binary_tag, json_tag, text_tag>;

namespace detail {

template<typename T>
concept FormatTag = std::is_same_v<T, binary_tag>
	|| std::is_same_v<T, json_tag>
	|| std::is_same_v<T, text_tag>
	|| std::is_same_v<T, any_format>;

template<typename T>
concept ReadFormatTag = std::is_same_v<T, binary_tag>
	|| std::is_same_v<T, json_tag>
	|| std::is_same_v<T, any_format>;

}

struct to_file_tag {
	std::filesystem::path path;
};

struct to_buffer_tag {};
struct to_string_tag {};

[[nodiscard]] inline to_file_tag to_file(std::filesystem::path path) { return { std::move(path) }; }
[[nodiscard]] inline to_buffer_tag to_buffer() noexcept { return {}; }
[[nodiscard]] inline to_string_tag to_string() noexcept { return {}; }

template<typename... Ts>
struct read_tag {};

template<typename... Ts>
[[nodiscard]] inline read_tag<Ts...> read() noexcept { return {}; }

template<typename FormatTag, typename Adaptor, typename... Ts>
struct write_pipeline {
	std::tuple<Ts...> values;
	FormatTag format;
	Adaptor adaptor;

	template<typename Fn>
	[[nodiscard]] auto operator | (io::adaptor<Fn> next) && {
		auto composed = std::move(adaptor) | std::move(next);
		return write_pipeline<FormatTag, decltype(composed), Ts...>{
			std::move(values), format, std::move(composed)
		};
	}

	template<typename NextTransform>
	requires (!io::ByteWriter<NextTransform>)
	[[nodiscard]] auto operator | (NextTransform next) && {
		auto composed = std::move(adaptor) | io::make_adaptor(std::move(next));
		return write_pipeline<FormatTag, decltype(composed), Ts...>{
			std::move(values), format, std::move(composed)
		};
	}

	template<io::ByteWriter W>
	[[nodiscard]] result<> run(W&& sink) && {
		auto&& writer = std::move(adaptor)(std::forward<W>(sink));
		auto write_with = [&](const auto& fmt) -> result<> {
			using F = std::remove_cvref_t<decltype(fmt)>;
			if constexpr (std::is_same_v<F, binary_tag>) {
				if constexpr (sizeof...(Ts) == 1)
					return write_binary(writer, std::get<0>(values), fmt.opt);
				else
					return write_binary(writer, values, fmt.opt);
			}
			else if constexpr (std::is_same_v<F, json_tag>) {
				if constexpr (sizeof...(Ts) == 1)
					return write_json(writer, std::get<0>(values), fmt.opt);
				else
					return write_json(writer, values, fmt.opt);
			}
			else if constexpr (std::is_same_v<F, text_tag>) {
				text_encoder enc(writer, fmt.opt);
				status s;
				if constexpr (sizeof...(Ts) == 1)
					s = serialize(enc, std::get<0>(values));
				else
					s = serialize(enc, values);
				if (!s) return std::unexpected(error{ s.error(), 0, "text write failed" });
				return {};
			}
		};
		result<> res;
		if constexpr (std::is_same_v<FormatTag, any_format>)
			res = std::visit(write_with, format);
		else
			res = write_with(format);
		if (!res) return res;
		if (auto r = writer.finish(); !r)
			return std::unexpected(error{ detail::from_io_errc(r.error()), 0, "stream finish failed" });
		return {};
	}

	template<io::ByteWriter W>
	[[nodiscard]] result<> operator | (W&& sink) && {
		return std::move(*this).run(std::forward<W>(sink));
	}

	[[nodiscard]] result<> operator | (to_file_tag tag) && {
		io::file_writer fw(tag.path);
		if (!fw.valid())
			return std::unexpected(error{ errc::io_error, 0, "failed to open file for writing" });
		io::buffered_writer bw(fw);
		return std::move(*this).run(bw);
	}

	[[nodiscard]] result<std::vector<std::byte>> operator | (to_buffer_tag) && {
		io::buffer_writer bw(256);
		if (auto r = std::move(*this).run(bw); !r)
			return std::unexpected(std::move(r.error()));
		return bw.take();
	}

	[[nodiscard]] result<std::string> operator | (to_string_tag) && {
		io::string_writer sw(128);
		if (auto r = std::move(*this).run(sw); !r)
			return std::unexpected(std::move(r.error()));
		return sw.take();
	}
};

template<typename... Ts>
struct write_source {
	std::tuple<Ts...> values;

	template<detail::FormatTag FormatTag>
	[[nodiscard]] auto operator | (FormatTag fmt) && {
		auto id = io::identity_adaptor();
		return write_pipeline<FormatTag, decltype(id), Ts...>{
			std::move(values), fmt, std::move(id)
		};
	}
};

template<typename... Ts>
[[nodiscard]] auto write(Ts&&... values) {
	return write_source<std::conditional_t<std::is_lvalue_reference_v<Ts>, const std::remove_reference_t<Ts>&, std::remove_cvref_t<Ts>>...>{
		std::forward_as_tuple(std::forward<Ts>(values)...)
	};
}

template<typename Reader, typename FormatTag>
struct read_format_pipeline {
	Reader reader;
	FormatTag format;

	template<typename... Ts>
	[[nodiscard]] auto operator | (read_tag<Ts...>) && {
		using Out = std::conditional_t<sizeof...(Ts) == 1, std::tuple_element_t<0, std::tuple<Ts...>>, std::tuple<Ts...>>;
		auto read_with = [&](const auto& fmt) -> result<Out> {
			using F = std::remove_cvref_t<decltype(fmt)>;
			if constexpr (std::is_same_v<F, binary_tag>)
				return read_binary<Out>(reader, fmt.opt);
			else if constexpr (std::is_same_v<F, json_tag>)
				return read_json<Out>(reader, fmt.opt);
			else
				return std::unexpected(error{ errc::invalid_format, 0, "text format is write-only" });
		};
		if constexpr (std::is_same_v<FormatTag, any_format>)
			return std::visit(read_with, format);
		else
			return read_with(format);
	}
};

template<io::ByteReader R, detail::ReadFormatTag FormatTag>
[[nodiscard]] auto operator | (R&& reader, FormatTag fmt) {
	return read_format_pipeline<io::stored_stream_t<R>, FormatTag>{ std::forward<R>(reader), fmt };
}

[[nodiscard]] inline auto from_file(const std::filesystem::path& path) {
	return io::buffered_reader(io::file_reader(path));
}

[[nodiscard]] inline auto from_buffer(std::span<const std::byte> data) noexcept {
	return io::span_reader(data);
}

[[nodiscard]] inline auto from_string(std::string_view sv) noexcept {
	return io::span_reader(sv);
}

template<io::ByteReader R>
[[nodiscard]] decltype(auto) from_reader(R&& reader) noexcept {
	return std::forward<R>(reader);
}

class any_serializer {
public:
	any_serializer() noexcept = default;
	any_serializer(any_format fmt, io::any_writer writer) noexcept
		: format_(fmt), writer_(std::move(writer)) {}

	[[nodiscard]] bool has_value() const noexcept { return writer_.has_value(); }
	[[nodiscard]] explicit operator bool () const noexcept { return has_value(); }
	[[nodiscard]] const any_format& format() const noexcept { return format_; }

	template<typename T>
	[[nodiscard]] result<> write(const T& value) {
		if (!writer_.has_value())
			return std::unexpected(error{ errc::io_error, 0, "empty any_serializer" });
		return std::visit([&](const auto& fmt) -> result<> {
			using F = std::remove_cvref_t<decltype(fmt)>;
			if constexpr (std::is_same_v<F, binary_tag>)
				return write_binary(writer_, value, fmt.opt);
			else if constexpr (std::is_same_v<F, json_tag>)
				return write_json(writer_, value, fmt.opt);
			else {
				text_encoder enc(writer_, fmt.opt);
				if (auto s = serialize(enc, value); !s)
					return std::unexpected(error{ s.error(), 0, "text write failed" });
				return {};
			}
		}, format_);
	}

	[[nodiscard]] result<> flush() {
		if (auto r = writer_.flush(); !r)
			return std::unexpected(error{ detail::from_io_errc(r.error()), 0, "flush failed" });
		return {};
	}

	[[nodiscard]] result<> finish() {
		if (auto r = writer_.finish(); !r)
			return std::unexpected(error{ detail::from_io_errc(r.error()), 0, "finish failed" });
		return {};
	}

private:
	any_format format_{ binary_tag{} };
	io::any_writer writer_;
};

class any_deserializer {
public:
	any_deserializer() noexcept = default;
	any_deserializer(any_format fmt, io::any_reader reader) noexcept
		: format_(fmt), reader_(std::move(reader)) {}

	[[nodiscard]] bool has_value() const noexcept { return reader_.has_value(); }
	[[nodiscard]] explicit operator bool () const noexcept { return has_value(); }
	[[nodiscard]] const any_format& format() const noexcept { return format_; }

	template<typename T>
	[[nodiscard]] result<T> read() {
		if (!reader_.has_value())
			return std::unexpected(error{ errc::io_error, 0, "empty any_deserializer" });
		return std::visit([&](const auto& fmt) -> result<T> {
			using F = std::remove_cvref_t<decltype(fmt)>;
			if constexpr (std::is_same_v<F, binary_tag>)
				return read_binary<T>(reader_, fmt.opt);
			else if constexpr (std::is_same_v<F, json_tag>)
				return read_json<T>(reader_, fmt.opt);
			else
				return std::unexpected(error{ errc::invalid_format, 0, "text format is write-only" });
		}, format_);
	}

private:
	any_format format_{ binary_tag{} };
	io::any_reader reader_;
};

}
