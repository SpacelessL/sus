#pragma once

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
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

template<typename FormatTag, typename Transform, typename... Ts>
struct write_pipeline {
	std::tuple<const Ts&...> values;
	FormatTag format;
	Transform transform;

	template<typename NextTransform>
	requires (!io::ByteWriter<NextTransform>)
	[[nodiscard]] auto operator | (NextTransform next) && {
		auto composed = [prev = std::move(transform), cur = std::move(next)](auto&& w) mutable {
			return std::move(prev)(std::move(cur)(std::forward<decltype(w)>(w)));
		};
		return write_pipeline<FormatTag, decltype(composed), Ts...>{
			values, format, std::move(composed)
		};
	}

	template<io::ByteWriter W>
	[[nodiscard]] result<> run(W& sink) && {
		auto&& writer = std::move(transform)(sink);
		result<> res;
		if constexpr (std::is_same_v<FormatTag, binary_tag>) {
			if constexpr (sizeof...(Ts) == 1)
				res = write_binary(writer, std::get<0>(values), format.opt);
			else
				res = write_binary(writer, values, format.opt);
		}
		else if constexpr (std::is_same_v<FormatTag, json_tag>) {
			if constexpr (sizeof...(Ts) == 1)
				res = write_json(writer, std::get<0>(values), format.opt);
			else
				res = write_json(writer, values, format.opt);
		}
		else if constexpr (std::is_same_v<FormatTag, text_tag>) {
			text_encoder enc(writer, format.opt);
			status s;
			if constexpr (sizeof...(Ts) == 1)
				s = serialize(enc, std::get<0>(values));
			else
				s = serialize(enc, values);
			if (!s) res = std::unexpected(error{ s.error(), 0, "text write failed" });
		}
		if (!res) return res;
		if (auto r = writer.finish(); !r)
			return std::unexpected(error{ detail::from_io_errc(r.error()), 0, "stream finish failed" });
		return {};
	}

	template<io::ByteWriter W>
	[[nodiscard]] result<> operator | (W& sink) && {
		return std::move(*this).run(sink);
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
	std::tuple<const Ts&...> values;

	template<typename FormatTag>
	requires (std::is_same_v<FormatTag, binary_tag> || std::is_same_v<FormatTag, json_tag> || std::is_same_v<FormatTag, text_tag>)
	[[nodiscard]] auto operator | (FormatTag fmt) && {
		auto identity = [](auto&& w) -> decltype(auto) { return std::forward<decltype(w)>(w); };
		return write_pipeline<FormatTag, decltype(identity), Ts...>{
			values, fmt, std::move(identity)
		};
	}
};

template<typename... Ts>
[[nodiscard]] auto write(const Ts&... values) noexcept {
	return write_source<Ts...>{ std::tie(values...) };
}

template<typename Reader, typename FormatTag>
struct read_format_pipeline {
	Reader reader;
	FormatTag format;

	template<typename... Ts>
	[[nodiscard]] auto operator | (read_tag<Ts...>) && {
		if constexpr (std::is_same_v<FormatTag, binary_tag>) {
			if constexpr (sizeof...(Ts) == 1)
				return read_binary<Ts...>(reader, format.opt);
			else
				return read_binary<std::tuple<Ts...>>(reader, format.opt);
		}
		else if constexpr (std::is_same_v<FormatTag, json_tag>) {
			if constexpr (sizeof...(Ts) == 1)
				return read_json<Ts...>(reader, format.opt);
			else
				return read_json<std::tuple<Ts...>>(reader, format.opt);
		}
	}
};

template<typename Reader>
struct read_source {
	Reader reader;

	template<typename FormatTag>
	requires (std::is_same_v<FormatTag, binary_tag> || std::is_same_v<FormatTag, json_tag>)
	[[nodiscard]] auto operator | (FormatTag fmt) && {
		return read_format_pipeline<Reader, FormatTag>{ std::move(reader), fmt };
	}

	template<typename Transform>
	requires (!std::is_same_v<Transform, binary_tag> && !std::is_same_v<Transform, json_tag>)
	[[nodiscard]] auto operator | (Transform transform) && {
		auto next = std::move(transform)(std::move(reader));
		return read_source<decltype(next)>{ std::move(next) };
	}
};

[[nodiscard]] inline auto from_file(const std::filesystem::path& path) {
	return read_source<io::buffered_reader<io::file_reader>>{ io::buffered_reader(io::file_reader(path)) };
}

[[nodiscard]] inline auto from_buffer(std::span<const std::byte> data) noexcept {
	return read_source<io::span_reader>{ io::span_reader(data) };
}

[[nodiscard]] inline auto from_string(std::string_view sv) noexcept {
	return read_source<io::span_reader>{ io::span_reader(sv) };
}

template<io::ByteReader R>
[[nodiscard]] auto from_reader(R&& reader) {
	return read_source<std::decay_t<R>>{ std::forward<R>(reader) };
}

}
