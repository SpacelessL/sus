#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "platform.hpp"
#include "rate_limit.hpp"

namespace spaceless::io {

enum class errc : uint8_t {
	eof = 1,
	invalid_state,
	io_error,
	buffer_too_small,
};

using status = std::expected<void, errc>;

template<typename T>
using result = std::expected<T, errc>;

template<typename S>
concept ByteWriter = requires(std::remove_reference_t<S>& s, std::span<const std::byte> data) {
	{ s.write(data) } -> std::same_as<status>;
	{ s.flush() } -> std::same_as<status>;
	{ s.finish() } -> std::same_as<status>;
};

template<typename S>
concept BufferedByteWriter = ByteWriter<S> && requires(std::remove_reference_t<S>& s, size_t n) {
	{ s.reserve(n) } -> std::same_as<result<std::byte*>>;
	{ s.advance(n) } noexcept -> std::same_as<void>;
};

template<typename S>
concept ByteReader = requires(std::remove_reference_t<S>& s, std::span<std::byte> buf) {
	{ s.read_exact(buf) } -> std::same_as<status>;
};

template<typename S>
concept ContiguousByteReader = ByteReader<S> && requires(std::remove_reference_t<S>& s, size_t n) {
	{ s.peek(n) } -> std::same_as<result<const std::byte*>>;
	{ s.consume(n) } noexcept -> std::same_as<void>;
};

inline std::span<const std::byte> as_bytes(std::string_view sv) noexcept {
	return { reinterpret_cast<const std::byte*>(sv.data()), sv.size() };
}

class buffer_writer {
public:
	explicit buffer_writer(size_t initial_capacity = 0) {
		if (initial_capacity) data_.reserve(initial_capacity);
	}

	status write(std::span<const std::byte> bytes) {
		size_t old_size = data_.size();
		data_.resize(old_size + bytes.size());
		if (!bytes.empty())
			std::memcpy(data_.data() + old_size, bytes.data(), bytes.size());
		return {};
	}
	status write(std::string_view sv) { return write(as_bytes(sv)); }

	result<std::byte*> reserve(size_t n) {
		reserved_base_ = data_.size();
		data_.resize(reserved_base_ + n);
		return data_.data() + reserved_base_;
	}

	void advance(size_t n) noexcept {
		data_.resize(reserved_base_ + n);
	}

	status flush() noexcept { return {}; }
	status finish() noexcept { return {}; }

	[[nodiscard]] const std::vector<std::byte>& data() const noexcept { return data_; }
	[[nodiscard]] std::vector<std::byte> take() noexcept { return std::move(data_); }
	[[nodiscard]] size_t size() const noexcept { return data_.size(); }
	void clear() noexcept { data_.clear(); }

private:
	std::vector<std::byte> data_;
	size_t reserved_base_ = 0;
};

class string_writer {
public:
	explicit string_writer(size_t initial_capacity = 0) {
		if (initial_capacity) data_.reserve(initial_capacity);
	}

	status write(std::span<const std::byte> bytes) {
		data_.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		return {};
	}
	status write(std::string_view sv) { return write(as_bytes(sv)); }

	result<std::byte*> reserve(size_t n) {
		reserved_base_ = data_.size();
		data_.resize(reserved_base_ + n);
		return reinterpret_cast<std::byte*>(data_.data() + reserved_base_);
	}

	void advance(size_t n) noexcept {
		data_.resize(reserved_base_ + n);
	}

	status flush() noexcept { return {}; }
	status finish() noexcept { return {}; }

	[[nodiscard]] const std::string& str() const noexcept { return data_; }
	[[nodiscard]] std::string take() noexcept { return std::move(data_); }
	[[nodiscard]] size_t size() const noexcept { return data_.size(); }
	void clear() noexcept { data_.clear(); }

private:
	std::string data_;
	size_t reserved_base_ = 0;
};

class span_reader {
public:
	explicit span_reader(std::span<const std::byte> data) noexcept : data_(data) {}
	explicit span_reader(std::string_view sv) noexcept : data_(as_bytes(sv)) {}

	status read_exact(std::span<std::byte> buf) noexcept {
		if (remaining() < buf.size())
			return std::unexpected(errc::eof);
		if (!buf.empty())
			std::memcpy(buf.data(), data_.data() + pos_, buf.size());
		pos_ += buf.size();
		return {};
	}

	result<const std::byte*> peek(size_t n) const noexcept {
		if (remaining() < n)
			return std::unexpected(errc::eof);
		return data_.data() + pos_;
	}

	void consume(size_t n) noexcept { pos_ += n; }

	[[nodiscard]] size_t offset() const noexcept { return pos_; }
	[[nodiscard]] size_t remaining() const noexcept { return data_.size() - pos_; }

private:
	std::span<const std::byte> data_;
	size_t pos_ = 0;
};

using native_handle_t = platform::native_handle_t;
inline constexpr native_handle_t invalid_handle = platform::invalid_handle;

inline bool raw_write_all(native_handle_t handle, const char* data, size_t size) noexcept {
	return platform::write_all(handle, data, size);
}
inline void raw_write_stderr(const char* data, size_t size) noexcept {
	platform::write_stderr(data, size);
}
inline void raw_sync(native_handle_t handle) noexcept {
	platform::sync_handle(handle);
}
inline bool is_stdout_tty() noexcept {
	return platform::is_stdout_tty();
}

class file_writer {
public:
	file_writer() noexcept = default;
	explicit file_writer(const std::filesystem::path& path);
	~file_writer();

	file_writer(const file_writer&) = delete;
	file_writer& operator = (const file_writer&) = delete;
	file_writer(file_writer&& rhs) noexcept;
	file_writer& operator = (file_writer&& rhs) noexcept;

	[[nodiscard]] static file_writer adopt(native_handle_t handle) noexcept {
		file_writer w;
		w.handle_ = handle;
		return w;
	}

	bool open(const std::filesystem::path& path) noexcept;
	void close() noexcept;
	[[nodiscard]] bool valid() const noexcept;
	[[nodiscard]] native_handle_t native_handle() const noexcept { return handle_; }
	[[nodiscard]] uint64_t bytes_written() const noexcept { return bytes_written_; }

	status write(std::span<const std::byte> bytes) noexcept;
	status write(std::string_view sv) noexcept { return write(as_bytes(sv)); }
	status flush() noexcept;
	status finish() noexcept { return flush(); }

private:
	native_handle_t handle_ = invalid_handle;
	uint64_t bytes_written_ = 0;
};

class file_reader {
public:
	file_reader() noexcept = default;
	explicit file_reader(const std::filesystem::path& path);
	~file_reader();

	file_reader(const file_reader&) = delete;
	file_reader& operator = (const file_reader&) = delete;
	file_reader(file_reader&& rhs) noexcept;
	file_reader& operator = (file_reader&& rhs) noexcept;

	bool open(const std::filesystem::path& path) noexcept;
	void close() noexcept;
	[[nodiscard]] bool valid() const noexcept;
	[[nodiscard]] uint64_t bytes_read() const noexcept { return bytes_read_; }

	status read_exact(std::span<std::byte> buf) noexcept;

private:
	native_handle_t handle_ = invalid_handle;
	uint64_t bytes_read_ = 0;
};

class rotating_file_writer {
public:
	static constexpr size_t kDefaultMaxFileSize = 100'000'000;

	explicit rotating_file_writer(std::filesystem::path prefix, size_t max_file_size = kDefaultMaxFileSize, std::string suffix = ".log");
	~rotating_file_writer() = default;

	rotating_file_writer(const rotating_file_writer&) = delete;
	rotating_file_writer& operator = (const rotating_file_writer&) = delete;
	rotating_file_writer(rotating_file_writer&&) noexcept = default;
	rotating_file_writer& operator = (rotating_file_writer&&) noexcept = default;

	[[nodiscard]] bool valid() const noexcept { return file_.valid(); }
	[[nodiscard]] native_handle_t native_handle() const noexcept { return file_.native_handle(); }

	status write(std::span<const std::byte> bytes);
	status write(std::string_view sv) { return write(as_bytes(sv)); }
	status flush() noexcept { return file_.flush(); }
	status finish() noexcept { return file_.finish(); }

private:
	void advance();

	std::filesystem::path prefix_;
	std::string suffix_;
	size_t max_file_size_;
	size_t current_size_ = 0;
	int index_ = 0;
	file_writer file_;
	exponential_rate_limiter<> retry_limiter_;
};

template<typename T>
using stored_stream_t = std::conditional_t<std::is_lvalue_reference_v<T>, T, std::remove_reference_t<T>>;

template<typename W>
requires ByteWriter<std::remove_reference_t<W>>
class buffered_writer {
	static_assert(!std::is_rvalue_reference_v<W>, "buffered_writer cannot store an rvalue reference");
public:
	explicit buffered_writer(W&& inner, size_t capacity = 64ull << 10)
		: inner_(std::forward<W>(inner)), buf_(capacity > 0 ? capacity : 4096) {}

	buffered_writer(const buffered_writer&) = delete;
	buffered_writer& operator = (const buffered_writer&) = delete;
	buffered_writer(buffered_writer&& rhs) noexcept
		: inner_(std::forward<W>(rhs.inner_)), buf_(std::move(rhs.buf_)), pos_(std::exchange(rhs.pos_, 0)) {}
	buffered_writer& operator = (buffered_writer&&) = delete;

	~buffered_writer() {
		if (pos_ > 0) (void)flush_buffer();
	}

	status write(std::span<const std::byte> bytes) {
		if (bytes.empty()) return {};
		if (bytes.size() <= buf_.size() - pos_) {
			std::memcpy(buf_.data() + pos_, bytes.data(), bytes.size());
			pos_ += bytes.size();
			return {};
		}
		if (auto r = flush_buffer(); !r) return r;
		if (bytes.size() >= buf_.size())
			return inner_.write(bytes);
		std::memcpy(buf_.data(), bytes.data(), bytes.size());
		pos_ = bytes.size();
		return {};
	}
	status write(std::string_view sv) { return write(as_bytes(sv)); }

	result<std::byte*> reserve(size_t n) {
		if (n > buf_.size() - pos_) {
			if (auto r = flush_buffer(); !r) return std::unexpected(r.error());
			if (n > buf_.size()) buf_.resize(n);
		}
		return buf_.data() + pos_;
	}

	void advance(size_t n) noexcept {
		pos_ += n;
	}

	status flush() {
		if (auto r = flush_buffer(); !r) return r;
		return inner_.flush();
	}

	status finish() {
		if (auto r = flush_buffer(); !r) return r;
		return inner_.finish();
	}

	[[nodiscard]] std::span<const std::byte> pending() const noexcept {
		return { buf_.data(), pos_ };
	}

	[[nodiscard]] auto& inner() noexcept { return inner_; }
	[[nodiscard]] const auto& inner() const noexcept { return inner_; }

private:
	status flush_buffer() {
		if (pos_ == 0) return {};
		auto r = inner_.write({ buf_.data(), pos_ });
		pos_ = 0;
		return r;
	}

	W inner_;
	std::vector<std::byte> buf_;
	size_t pos_ = 0;
};

template<typename W>
requires ByteWriter<std::remove_reference_t<W>>
buffered_writer(W&&, size_t = 64ull << 10) -> buffered_writer<stored_stream_t<W>>;

template<typename Fn>
struct adaptor {
	Fn fn;

	template<typename S>
	[[nodiscard]] decltype(auto) operator () (S&& s) && {
		return std::move(fn)(std::forward<S>(s));
	}

	template<typename S>
	[[nodiscard]] decltype(auto) operator () (S&& s) const& {
		return fn(std::forward<S>(s));
	}
};

template<typename Fn>
[[nodiscard]] constexpr auto make_adaptor(Fn&& fn) {
	return adaptor<std::decay_t<Fn>>{ std::forward<Fn>(fn) };
}

template<typename A, typename B>
[[nodiscard]] constexpr auto operator | (adaptor<A> first, adaptor<B> second) {
	return make_adaptor([a = std::move(first.fn), b = std::move(second.fn)](auto&& sink) mutable {
		return std::move(a)(std::move(b)(std::forward<decltype(sink)>(sink)));
	});
}

template<typename Fn, ByteWriter W>
[[nodiscard]] constexpr auto operator | (adaptor<Fn> a, W&& writer) {
	return std::move(a.fn)(std::forward<W>(writer));
}

template<ByteReader R, typename Fn>
[[nodiscard]] constexpr auto operator | (R&& reader, adaptor<Fn> a) {
	return std::move(a.fn)(std::forward<R>(reader));
}

[[nodiscard]] inline auto buffered(size_t capacity = 64ull << 10) noexcept {
	return make_adaptor([capacity](auto&& w) {
		return buffered_writer<stored_stream_t<decltype(w)>>(std::forward<decltype(w)>(w), capacity);
	});
}

}
