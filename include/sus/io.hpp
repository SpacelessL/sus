#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <memory>
#include <new>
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
	{ s.read_some(buf) } -> std::same_as<result<size_t>>;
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

template<typename R>
inline status read_exact_from(R& r, std::span<std::byte> buf) {
	while (!buf.empty()) {
		auto got = r.read_some(buf);
		if (!got) return std::unexpected(got.error());
		if (*got == 0) return std::unexpected(errc::eof);
		buf = buf.subspan(*got);
	}
	return {};
}

class buffer_writer {
public:
	explicit buffer_writer(size_t initial_capacity = 0) {
		if (initial_capacity) data_.reserve(initial_capacity);
	}

	status write(std::span<const std::byte> bytes) {
		if (bytes.empty()) return {};
		size_t old_size = data_.size();
		if (bytes.size() > data_.max_size() - old_size)
			return std::unexpected(errc::buffer_too_small);
		uintptr_t src = reinterpret_cast<uintptr_t>(bytes.data());
		uintptr_t beg = reinterpret_cast<uintptr_t>(data_.data());
		uintptr_t end = beg + old_size;
		bool aliased = old_size > 0 && src >= beg && src < end;
		size_t alias_off = aliased ? static_cast<size_t>(src - beg) : 0;
		data_.resize(old_size + bytes.size());
		const std::byte* from = aliased ? data_.data() + alias_off : bytes.data();
		std::memcpy(data_.data() + old_size, from, bytes.size());
		return {};
	}
	status write(std::string_view sv) { return write(as_bytes(sv)); }

	result<std::byte*> reserve(size_t n) {
		reserved_base_ = data_.size();
		if (n > data_.max_size() - reserved_base_)
			return std::unexpected(errc::buffer_too_small);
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
		if (n > data_.max_size() - reserved_base_)
			return std::unexpected(errc::buffer_too_small);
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

	result<size_t> read_some(std::span<std::byte> buf) noexcept {
		size_t n = buf.size() < remaining() ? buf.size() : remaining();
		if (n > 0) {
			std::memcpy(buf.data(), data_.data() + pos_, n);
			pos_ += n;
		}
		return n;
	}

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

	result<std::span<const std::byte>> peek_available() const noexcept {
		return data_.subspan(pos_);
	}

	void consume(size_t n) noexcept {
		size_t rem = remaining();
		pos_ += n < rem ? n : rem;
	}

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

inline constexpr size_t kDefaultBufferSize = 32ull << 10;

class file_writer {
public:
	static constexpr size_t kDefaultBufferSize = io::kDefaultBufferSize;

	explicit file_writer(size_t buffer_size = kDefaultBufferSize) noexcept : buf_cap_(buffer_size) {}
	explicit file_writer(const std::filesystem::path& path, size_t buffer_size = kDefaultBufferSize);
	~file_writer();

	file_writer(const file_writer&) = delete;
	file_writer& operator = (const file_writer&) = delete;
	file_writer(file_writer&& rhs) noexcept;
	file_writer& operator = (file_writer&& rhs) noexcept;

	[[nodiscard]] static file_writer adopt(native_handle_t handle, size_t buffer_size = kDefaultBufferSize) {
		file_writer w(buffer_size);
		w.handle_.reset(handle);
		if (w.valid()) w.ensure_buffer();
		return w;
	}
	[[nodiscard]] static file_writer adopt(platform::unique_handle handle, size_t buffer_size = kDefaultBufferSize) {
		file_writer w(buffer_size);
		w.handle_ = std::move(handle);
		if (w.valid()) w.ensure_buffer();
		return w;
	}

	bool open(const std::filesystem::path& path) noexcept;
	void close() noexcept;
	[[nodiscard]] bool valid() const noexcept { return handle_.valid(); }
	[[nodiscard]] native_handle_t native_handle() const noexcept { return handle_.get(); }
	[[nodiscard]] uint64_t bytes_written() const noexcept { return bytes_written_; }
	[[nodiscard]] size_t buffer_size() const noexcept { return buf_cap_; }
	status set_buffer_size(size_t buffer_size);
	status write(std::span<const std::byte> bytes) noexcept {
		if (!valid()) return std::unexpected(errc::invalid_state);
		if (bytes.empty()) return {};
		if (buf_ && bytes.size() <= buf_cap_ - pos_) {
			std::memcpy(buf_.get() + pos_, bytes.data(), bytes.size());
			pos_ += bytes.size();
			bytes_written_ += bytes.size();
			return {};
		}
		return write_slow(bytes);
	}
	status write(std::string_view sv) noexcept { return write(as_bytes(sv)); }
	result<std::byte*> reserve(size_t n);
	void advance(size_t n) noexcept { pos_ += n; bytes_written_ += n; }
	status flush() noexcept;
	status finish() noexcept { return flush(); }
	void emergency_flush() noexcept;
	[[nodiscard]] std::span<const std::byte> pending() const noexcept { return { buf_.get(), pos_ }; }

private:
	void ensure_buffer() noexcept;
	status flush_buffer() noexcept;
	status write_slow(std::span<const std::byte> bytes) noexcept;

	platform::unique_handle handle_;
	std::unique_ptr<std::byte[]> buf_;
	size_t buf_cap_ = kDefaultBufferSize;
	size_t pos_ = 0;
	uint64_t bytes_written_ = 0;
};

class file_reader {
public:
	static constexpr size_t kDefaultBufferSize = io::kDefaultBufferSize;

	explicit file_reader(size_t buffer_size = kDefaultBufferSize) noexcept : buf_cap_(buffer_size) {}
	explicit file_reader(const std::filesystem::path& path, size_t buffer_size = kDefaultBufferSize);
	~file_reader() = default;

	file_reader(const file_reader&) = delete;
	file_reader& operator = (const file_reader&) = delete;
	file_reader(file_reader&& rhs) noexcept;
	file_reader& operator = (file_reader&& rhs) noexcept;

	[[nodiscard]] static file_reader adopt(native_handle_t handle, size_t buffer_size = kDefaultBufferSize) {
		file_reader r(buffer_size);
		r.handle_.reset(handle);
		if (r.valid()) r.ensure_buffer();
		return r;
	}
	[[nodiscard]] static file_reader adopt(platform::unique_handle handle, size_t buffer_size = kDefaultBufferSize) {
		file_reader r(buffer_size);
		r.handle_ = std::move(handle);
		if (r.valid()) r.ensure_buffer();
		return r;
	}

	bool open(const std::filesystem::path& path) noexcept;
	void close() noexcept;
	[[nodiscard]] bool valid() const noexcept { return handle_.valid(); }
	[[nodiscard]] native_handle_t native_handle() const noexcept { return handle_.get(); }
	[[nodiscard]] uint64_t bytes_read() const noexcept { return bytes_read_; }
	[[nodiscard]] size_t buffer_size() const noexcept { return buf_cap_; }

	result<size_t> read_some(std::span<std::byte> buf) noexcept;
	status read_exact(std::span<std::byte> buf) noexcept;
	result<const std::byte*> peek(size_t n);
	result<std::span<const std::byte>> peek_available() noexcept;
	void consume(size_t n) noexcept;

private:
	void ensure_buffer() noexcept;

	platform::unique_handle handle_;
	std::unique_ptr<std::byte[]> buf_;
	size_t buf_cap_ = kDefaultBufferSize;
	size_t buf_alloc_ = 0;
	size_t pos_ = 0;
	size_t len_ = 0;
	std::byte inline_byte_{};
	bool inline_valid_ = false;
	uint64_t bytes_read_ = 0;
};

class rotating_file_writer {
public:
	static constexpr size_t kDefaultMaxFileSize = 100'000'000;

	explicit rotating_file_writer(std::filesystem::path prefix, size_t max_file_size = kDefaultMaxFileSize
		, std::string suffix = ".log", size_t buffer_size = file_writer::kDefaultBufferSize);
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
	void emergency_flush() noexcept { file_.emergency_flush(); }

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
	explicit buffered_writer(W&& inner, size_t capacity = kDefaultBufferSize)
		: inner_(std::forward<W>(inner)), buf_(capacity > 0 ? capacity : 4096) {}

	buffered_writer(const buffered_writer&) = delete;
	buffered_writer& operator = (const buffered_writer&) = delete;
	buffered_writer(buffered_writer&& rhs) noexcept(std::is_lvalue_reference_v<W> || std::is_nothrow_move_constructible_v<W>)
		: inner_(std::forward<W>(rhs.inner_)), buf_(std::move(rhs.buf_)), pos_(std::exchange(rhs.pos_, 0)) {}
	buffered_writer& operator = (buffered_writer&&) = delete;

	~buffered_writer() {
		try {
			if (pos_ > 0) (void)flush_buffer();
		}
		catch (...) {}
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

	[[nodiscard]] bool valid() const noexcept {
		if constexpr (requires { inner_.valid(); })
			return inner_.valid();
		else
			return true;
	}

	[[nodiscard]] native_handle_t native_handle() const noexcept {
		if constexpr (requires { inner_.native_handle(); })
			return inner_.native_handle();
		else
			return invalid_handle;
	}

	void emergency_flush() noexcept {
		if constexpr (requires { inner_.emergency_flush(); })
			inner_.emergency_flush();
		if (pos_ > 0) {
			if (auto h = native_handle(); platform::handle_valid(h)) {
				(void)platform::write_all(h, reinterpret_cast<const char*>(buf_.data()), pos_);
				pos_ = 0;
			}
		}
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
		if (r) pos_ = 0;
		return r;
	}

	W inner_;
	std::vector<std::byte> buf_;
	size_t pos_ = 0;
};

template<typename W>
requires ByteWriter<std::remove_reference_t<W>>
buffered_writer(W&&, size_t = kDefaultBufferSize) -> buffered_writer<stored_stream_t<W>>;

template<typename R>
requires ByteReader<std::remove_reference_t<R>>
class buffered_reader {
	static_assert(!std::is_rvalue_reference_v<R>, "buffered_reader cannot store an rvalue reference");
public:
	explicit buffered_reader(R&& inner, size_t capacity = kDefaultBufferSize)
		: inner_(std::forward<R>(inner)), buf_(capacity > 0 ? capacity : 4096) {}

	buffered_reader(const buffered_reader&) = delete;
	buffered_reader& operator = (const buffered_reader&) = delete;
	buffered_reader(buffered_reader&& rhs) noexcept(std::is_lvalue_reference_v<R> || std::is_nothrow_move_constructible_v<R>)
		: inner_(std::forward<R>(rhs.inner_))
		, buf_(std::move(rhs.buf_))
		, head_(std::exchange(rhs.head_, 0))
		, tail_(std::exchange(rhs.tail_, 0)) {}
	buffered_reader& operator = (buffered_reader&&) = delete;

	result<size_t> read_some(std::span<std::byte> dst) {
		if (dst.empty()) return size_t(0);
		if (size_t avail = available(); avail > 0) {
			size_t n = dst.size() < avail ? dst.size() : avail;
			std::memcpy(dst.data(), buf_.data() + head_, n);
			head_ += n;
			return n;
		}
		if (dst.size() >= buf_.size())
			return inner_.read_some(dst);
		auto got = inner_.read_some(buf_);
		if (!got) return std::unexpected(got.error());
		head_ = 0;
		tail_ = *got;
		size_t n = dst.size() < tail_ ? dst.size() : tail_;
		if (n > 0) {
			std::memcpy(dst.data(), buf_.data(), n);
			head_ = n;
		}
		return n;
	}

	status read_exact(std::span<std::byte> dst) {
		if (dst.size() <= available()) {
			if (!dst.empty()) {
				std::memcpy(dst.data(), buf_.data() + head_, dst.size());
				head_ += dst.size();
			}
			return {};
		}
		return read_exact_from(*this, dst);
	}

	result<const std::byte*> peek(size_t n) {
		if (available() >= n)
			return buf_.data() + head_;
		size_t avail = available();
		if (head_ > 0) {
			if (avail > 0)
				std::memmove(buf_.data(), buf_.data() + head_, avail);
			head_ = 0;
			tail_ = avail;
		}
		if (n > buf_.size())
			buf_.resize(n);
		while (tail_ < n) {
			auto got = inner_.read_some({ buf_.data() + tail_, buf_.size() - tail_ });
			if (!got) return std::unexpected(got.error());
			if (*got == 0) return std::unexpected(errc::eof);
			tail_ += *got;
		}
		return buf_.data();
	}

	result<std::span<const std::byte>> peek_available() {
		if (head_ == tail_) {
			auto got = inner_.read_some(buf_);
			if (!got) return std::unexpected(got.error());
			head_ = 0;
			tail_ = *got;
		}
		return std::span<const std::byte>{ buf_.data() + head_, tail_ - head_ };
	}

	void consume(size_t n) noexcept {
		size_t avail = available();
		head_ += n < avail ? n : avail;
	}

	[[nodiscard]] size_t available() const noexcept { return tail_ - head_; }
	[[nodiscard]] auto& inner() noexcept { return inner_; }
	[[nodiscard]] const auto& inner() const noexcept { return inner_; }

private:
	R inner_;
	std::vector<std::byte> buf_;
	size_t head_ = 0;
	size_t tail_ = 0;
};

template<typename R>
requires ByteReader<std::remove_reference_t<R>>
buffered_reader(R&&, size_t = kDefaultBufferSize) -> buffered_reader<stored_stream_t<R>>;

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

[[nodiscard]] constexpr auto identity_adaptor() noexcept {
	return make_adaptor([](auto&& s) -> decltype(auto) { return std::forward<decltype(s)>(s); });
}

template<typename A, typename B>
[[nodiscard]] constexpr auto operator | (adaptor<A> first, adaptor<B> second) {
	return make_adaptor([a = std::move(first.fn), b = std::move(second.fn)](auto&& sink) mutable {
		return std::move(a)(std::move(b)(std::forward<decltype(sink)>(sink)));
	});
}

template<typename Fn, ByteWriter W>
[[nodiscard]] constexpr decltype(auto) operator | (adaptor<Fn> a, W&& writer) {
	return std::move(a.fn)(std::forward<W>(writer));
}

template<ByteReader R, typename Fn>
[[nodiscard]] constexpr decltype(auto) operator | (R&& reader, adaptor<Fn> a) {
	return std::move(a.fn)(std::forward<R>(reader));
}

[[nodiscard]] inline auto buffered(size_t capacity = kDefaultBufferSize) noexcept {
	return make_adaptor([capacity](auto&& s) {
		using S = stored_stream_t<decltype(s)>;
		if constexpr (ByteWriter<S>)
			return buffered_writer<S>(std::forward<decltype(s)>(s), capacity);
		else if constexpr (ByteReader<S>)
			return buffered_reader<S>(std::forward<decltype(s)>(s), capacity);
		else
			static_assert(false, "io::buffered requires a ByteWriter or ByteReader");
	});
}

namespace detail {

template<typename Container, ByteReader R>
result<Container> read_all_into(R& r, size_t chunk_size) {
	Container out;
	if (chunk_size == 0) chunk_size = 4096;
	while (true) {
		size_t old_size = out.size();
		if (chunk_size > out.max_size() - old_size)
			return std::unexpected(errc::buffer_too_small);
		out.resize(old_size + chunk_size);
		auto got = r.read_some({ reinterpret_cast<std::byte*>(out.data() + old_size), chunk_size });
		if (!got) return std::unexpected(got.error());
		out.resize(old_size + *got);
		if (*got == 0) return out;
	}
}

}

template<ByteReader R>
[[nodiscard]] result<std::vector<std::byte>> read_all(R& r, size_t chunk_size = kDefaultBufferSize) {
	return detail::read_all_into<std::vector<std::byte>>(r, chunk_size);
}

template<ByteReader R>
[[nodiscard]] result<std::string> read_all_string(R& r, size_t chunk_size = kDefaultBufferSize) {
	return detail::read_all_into<std::string>(r, chunk_size);
}

template<ByteReader R>
[[nodiscard]] result<bool> read_line(R& r, std::string& out) {
	out.clear();
	bool any = false;
	if constexpr (requires(R& rr) { { rr.peek_available() } -> std::same_as<result<std::span<const std::byte>>>; rr.consume(size_t(0)); }) {
		while (true) {
			auto avail = r.peek_available();
			if (!avail) return std::unexpected(avail.error());
			if (avail->empty()) {
				if (!any) return false;
				if (!out.empty() && out.back() == '\r') out.pop_back();
				return true;
			}
			any = true;
			const char* base = reinterpret_cast<const char*>(avail->data());
			if (const void* found = std::memchr(base, '\n', avail->size())) {
				size_t len = static_cast<size_t>(static_cast<const char*>(found) - base);
				out.append(base, len);
				r.consume(len + 1);
				if (!out.empty() && out.back() == '\r') out.pop_back();
				return true;
			}
			out.append(base, avail->size());
			r.consume(avail->size());
		}
	}
	else {
		while (true) {
			std::byte b{};
			auto got = r.read_some({ &b, 1 });
			if (!got) return std::unexpected(got.error());
			if (*got == 0) {
				if (!any) return false;
				if (!out.empty() && out.back() == '\r') out.pop_back();
				return true;
			}
			any = true;
			char c = static_cast<char>(b);
			if (c == '\n') {
				if (!out.empty() && out.back() == '\r') out.pop_back();
				return true;
			}
			out.push_back(c);
		}
	}
}

template<ByteReader R, ByteWriter W>
[[nodiscard]] result<uint64_t> copy(R& src, W& dst, size_t chunk_size = kDefaultBufferSize) {
	std::vector<std::byte> buf(chunk_size > 0 ? chunk_size : 4096);
	uint64_t total = 0;
	while (true) {
		auto got = src.read_some(buf);
		if (!got) return std::unexpected(got.error());
		if (*got == 0) return total;
		if (auto w = dst.write({ buf.data(), *got }); !w)
			return std::unexpected(w.error());
		total += *got;
	}
}

[[nodiscard]] inline result<std::vector<std::byte>> read_file(const std::filesystem::path& path) {
	file_reader fr(path);
	if (!fr.valid()) return std::unexpected(errc::io_error);
	return read_all(fr);
}

[[nodiscard]] inline result<std::string> read_file_string(const std::filesystem::path& path) {
	file_reader fr(path);
	if (!fr.valid()) return std::unexpected(errc::io_error);
	return read_all_string(fr);
}

[[nodiscard]] inline status write_file(const std::filesystem::path& path, std::span<const std::byte> data) {
	file_writer fw(path);
	if (!fw.valid()) return std::unexpected(errc::io_error);
	if (auto r = fw.write(data); !r) return r;
	return fw.finish();
}

[[nodiscard]] inline status write_file(const std::filesystem::path& path, std::string_view text) {
	return write_file(path, as_bytes(text));
}

namespace detail {

struct writer_vtable {
	status (*write)(void*, std::span<const std::byte>);
	status (*flush)(void*);
	status (*finish)(void*);
	native_handle_t (*native_handle)(const void*) noexcept;
	void (*emergency_flush)(void*) noexcept;
};

struct reader_vtable {
	result<size_t> (*read_some)(void*, std::span<std::byte>);
	status (*read_exact)(void*, std::span<std::byte>);
};

template<ByteWriter W>
const writer_vtable* get_writer_vtable() noexcept {
	static constexpr writer_vtable vt{
		.write = [](void* p, std::span<const std::byte> d) { return static_cast<W*>(p)->write(d); },
		.flush = [](void* p) { return static_cast<W*>(p)->flush(); },
		.finish = [](void* p) { return static_cast<W*>(p)->finish(); },
		.native_handle = [](const void* p) noexcept -> native_handle_t {
			if constexpr (requires(const W& w) { { w.native_handle() } -> std::convertible_to<native_handle_t>; })
				return static_cast<const W*>(p)->native_handle();
			else
				return invalid_handle;
		},
		.emergency_flush = [](void* p) noexcept {
			if constexpr (requires(W& w) { w.emergency_flush(); })
				static_cast<W*>(p)->emergency_flush();
		},
	};
	return &vt;
}

template<ByteReader R>
const reader_vtable* get_reader_vtable() noexcept {
	static constexpr reader_vtable vt{
		.read_some = [](void* p, std::span<std::byte> b) { return static_cast<R*>(p)->read_some(b); },
		.read_exact = [](void* p, std::span<std::byte> b) { return static_cast<R*>(p)->read_exact(b); },
	};
	return &vt;
}

template<typename Ops, size_t SboSize = 64>
class any_stream_storage {
public:
	struct vtable {
		Ops ops;
		void (*destroy)(void*) noexcept;
		void (*move)(void*, void*) noexcept;
		void* (*ptr)(void*) noexcept;
	};

	template<typename T>
	static constexpr bool use_sbo_v = sizeof(T) <= SboSize
		&& alignof(T) <= alignof(std::max_align_t)
		&& std::is_nothrow_move_constructible_v<T>;

	any_stream_storage() noexcept = default;
	~any_stream_storage() { reset(); }

	any_stream_storage(const any_stream_storage&) = delete;
	any_stream_storage& operator = (const any_stream_storage&) = delete;

	any_stream_storage(any_stream_storage&& rhs) noexcept {
		if (rhs.vt_) {
			rhs.vt_->move(storage_, rhs.storage_);
			vt_ = std::exchange(rhs.vt_, nullptr);
		}
	}

	any_stream_storage& operator = (any_stream_storage&& rhs) noexcept {
		if (this != &rhs) {
			reset();
			if (rhs.vt_) {
				rhs.vt_->move(storage_, rhs.storage_);
				vt_ = std::exchange(rhs.vt_, nullptr);
			}
		}
		return *this;
	}

	template<typename T>
	void emplace(T&& value, Ops ops) {
		using U = std::decay_t<T>;
		reset();
		if constexpr (use_sbo_v<U>)
			std::construct_at(reinterpret_cast<U*>(storage_), std::forward<T>(value));
		else
			*reinterpret_cast<U**>(storage_) = new U(std::forward<T>(value));
		vt_ = get_vtable<U>(ops);
	}

	void reset() noexcept {
		if (vt_) {
			vt_->destroy(storage_);
			vt_ = nullptr;
		}
	}

	[[nodiscard]] bool has_value() const noexcept { return vt_ != nullptr; }
	[[nodiscard]] const Ops& ops() const noexcept { return vt_->ops; }
	[[nodiscard]] void* ptr() noexcept { return vt_ ? vt_->ptr(storage_) : nullptr; }
	[[nodiscard]] const void* ptr() const noexcept { return vt_ ? vt_->ptr(const_cast<std::byte*>(storage_)) : nullptr; }

private:
	template<typename U>
	static const vtable* get_vtable(Ops ops) noexcept {
		static const vtable vt{
			.ops = ops,
			.destroy = [](void* s) noexcept {
				if constexpr (use_sbo_v<U>)
					std::destroy_at(std::launder(reinterpret_cast<U*>(s)));
				else {
					auto** p = reinterpret_cast<U**>(s);
					delete *p;
					*p = nullptr;
				}
			},
			.move = [](void* dst, void* src) noexcept {
				if constexpr (use_sbo_v<U>) {
					auto* sp = std::launder(reinterpret_cast<U*>(src));
					std::construct_at(reinterpret_cast<U*>(dst), std::move(*sp));
					std::destroy_at(sp);
				}
				else {
					auto** dp = reinterpret_cast<U**>(dst);
					auto** sp = reinterpret_cast<U**>(src);
					*dp = *sp;
					*sp = nullptr;
				}
			},
			.ptr = [](void* s) noexcept -> void* {
				if constexpr (use_sbo_v<U>)
					return std::launder(reinterpret_cast<U*>(s));
				else
					return *reinterpret_cast<U**>(s);
			},
		};
		return &vt;
	}

	static constexpr size_t storage_bytes = SboSize < sizeof(void*) ? sizeof(void*) : SboSize;
	alignas(std::max_align_t) std::byte storage_[storage_bytes]{};
	const vtable* vt_ = nullptr;
};

}

class writer_ref {
public:
	template<ByteWriter W>
	requires (!std::same_as<std::remove_cvref_t<W>, writer_ref>)
	writer_ref(W& w) noexcept
		: obj_(&w), vt_(detail::get_writer_vtable<std::remove_reference_t<W>>()) {}

	status write(std::span<const std::byte> data) { return vt_->write(obj_, data); }
	status write(std::string_view sv) { return write(as_bytes(sv)); }
	status flush() { return vt_->flush(obj_); }
	status finish() { return vt_->finish(obj_); }
	[[nodiscard]] native_handle_t native_handle() const noexcept { return vt_->native_handle(obj_); }
	void emergency_flush() noexcept { vt_->emergency_flush(obj_); }

private:
	void* obj_;
	const detail::writer_vtable* vt_;
};

class reader_ref {
public:
	template<ByteReader R>
	requires (!std::same_as<std::remove_cvref_t<R>, reader_ref>)
	reader_ref(R& r) noexcept
		: obj_(&r), vt_(detail::get_reader_vtable<std::remove_reference_t<R>>()) {}

	result<size_t> read_some(std::span<std::byte> buf) { return vt_->read_some(obj_, buf); }
	status read_exact(std::span<std::byte> buf) { return vt_->read_exact(obj_, buf); }

private:
	void* obj_;
	const detail::reader_vtable* vt_;
};

class any_writer {
public:
	any_writer() noexcept = default;
	any_writer(any_writer&&) noexcept = default;
	any_writer& operator = (any_writer&&) noexcept = default;

	template<std::same_as<writer_ref> Ref>
	any_writer(Ref ref) {
		storage_.emplace(ref, *detail::get_writer_vtable<writer_ref>());
	}

	template<typename W, typename U = std::decay_t<W>>
	requires (!std::is_lvalue_reference_v<W> && !std::same_as<U, any_writer> && !std::same_as<U, writer_ref> && ByteWriter<U> && std::move_constructible<U>)
	any_writer(W&& writer) {
		storage_.emplace(std::forward<W>(writer), *detail::get_writer_vtable<U>());
	}

	void reset() noexcept { storage_.reset(); }
	[[nodiscard]] bool has_value() const noexcept { return storage_.has_value(); }
	[[nodiscard]] explicit operator bool () const noexcept { return has_value(); }

	status write(std::span<const std::byte> data) {
		if (!storage_.has_value()) return std::unexpected(errc::invalid_state);
		return storage_.ops().write(storage_.ptr(), data);
	}
	status write(std::string_view sv) { return write(as_bytes(sv)); }

	status flush() {
		if (!storage_.has_value()) return std::unexpected(errc::invalid_state);
		return storage_.ops().flush(storage_.ptr());
	}

	status finish() {
		if (!storage_.has_value()) return std::unexpected(errc::invalid_state);
		return storage_.ops().finish(storage_.ptr());
	}

	[[nodiscard]] native_handle_t native_handle() const noexcept {
		return storage_.has_value() ? storage_.ops().native_handle(storage_.ptr()) : invalid_handle;
	}

	void emergency_flush() noexcept {
		if (storage_.has_value())
			storage_.ops().emergency_flush(storage_.ptr());
	}

private:
	detail::any_stream_storage<detail::writer_vtable> storage_;
};

class any_reader {
public:
	any_reader() noexcept = default;
	any_reader(any_reader&&) noexcept = default;
	any_reader& operator = (any_reader&&) noexcept = default;

	template<std::same_as<reader_ref> Ref>
	any_reader(Ref ref) {
		storage_.emplace(ref, *detail::get_reader_vtable<reader_ref>());
	}

	template<typename R, typename U = std::decay_t<R>>
	requires (!std::is_lvalue_reference_v<R> && !std::same_as<U, any_reader> && !std::same_as<U, reader_ref> && ByteReader<U> && std::move_constructible<U>)
	any_reader(R&& reader) {
		storage_.emplace(std::forward<R>(reader), *detail::get_reader_vtable<U>());
	}

	void reset() noexcept { storage_.reset(); }
	[[nodiscard]] bool has_value() const noexcept { return storage_.has_value(); }
	[[nodiscard]] explicit operator bool () const noexcept { return has_value(); }

	result<size_t> read_some(std::span<std::byte> buf) {
		if (!storage_.has_value()) return std::unexpected(errc::invalid_state);
		return storage_.ops().read_some(storage_.ptr(), buf);
	}

	status read_exact(std::span<std::byte> buf) {
		if (!storage_.has_value()) return std::unexpected(errc::invalid_state);
		return storage_.ops().read_exact(storage_.ptr(), buf);
	}

private:
	detail::any_stream_storage<detail::reader_vtable> storage_;
};

}
