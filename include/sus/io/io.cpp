#include "io.hpp"

#include <algorithm>
#include <cstring>
#include <format>
#include <utility>

namespace spaceless::io {

file_writer::file_writer(const std::filesystem::path& path, size_t buffer_size) : buf_cap_(buffer_size) {
	(void)open(path);
}

file_writer::~file_writer() {
	close();
}

file_writer::file_writer(file_writer&& rhs) noexcept
	: handle_(std::move(rhs.handle_))
	, buf_(std::move(rhs.buf_))
	, buf_cap_(rhs.buf_cap_)
	, pos_(std::exchange(rhs.pos_, 0))
	, bytes_written_(std::exchange(rhs.bytes_written_, 0)) {}

file_writer& file_writer::operator = (file_writer&& rhs) noexcept {
	if (this != &rhs) {
		close();
		handle_ = std::move(rhs.handle_);
		buf_ = std::move(rhs.buf_);
		buf_cap_ = rhs.buf_cap_;
		pos_ = std::exchange(rhs.pos_, 0);
		bytes_written_ = std::exchange(rhs.bytes_written_, 0);
	}
	return *this;
}

void file_writer::ensure_buffer() noexcept {
	if (buf_cap_ == 0 || buf_) return;
	try { buf_ = std::make_unique_for_overwrite<std::byte[]>(buf_cap_); }
	catch (...) {
		buf_.reset();
		buf_cap_ = 0;
	}
}

bool file_writer::open(const std::filesystem::path& path) noexcept {
	close();
	handle_.reset(platform::open_file_write(path));
	bytes_written_ = 0;
	pos_ = 0;
	if (valid()) ensure_buffer();
	return valid();
}

void file_writer::close() noexcept {
	if (valid() && pos_ > 0)
		(void)flush_buffer();
	pos_ = 0;
	handle_.reset();
}

status file_writer::set_buffer_size(size_t buffer_size) {
	if (valid() && pos_ > 0) {
		if (auto r = flush_buffer(); !r) return r;
	}
	if (buffer_size == 0) {
		buf_.reset();
		buf_cap_ = 0;
	}
	else if (valid()) {
		auto next = std::make_unique_for_overwrite<std::byte[]>(buffer_size);
		buf_ = std::move(next);
		buf_cap_ = buffer_size;
	}
	else {
		buf_.reset();
		buf_cap_ = buffer_size;
	}
	return {};
}

status file_writer::flush_buffer() noexcept {
	if (pos_ == 0) return {};
	if (!platform::write_all(handle_.get(), reinterpret_cast<const char*>(buf_.get()), pos_))
		return std::unexpected(errc::io_error);
	pos_ = 0;
	return {};
}

status file_writer::write_slow(std::span<const std::byte> bytes) noexcept {
	if (!buf_) {
		if (!platform::write_all(handle_.get(), reinterpret_cast<const char*>(bytes.data()), bytes.size()))
			return std::unexpected(errc::io_error);
		bytes_written_ += bytes.size();
		return {};
	}

	if (auto r = flush_buffer(); !r) return r;

	if (bytes.size() >= buf_cap_) {
		if (!platform::write_all(handle_.get(), reinterpret_cast<const char*>(bytes.data()), bytes.size()))
			return std::unexpected(errc::io_error);
		bytes_written_ += bytes.size();
		return {};
	}

	std::memcpy(buf_.get(), bytes.data(), bytes.size());
	pos_ = bytes.size();
	bytes_written_ += bytes.size();
	return {};
}

result<std::byte*> file_writer::reserve(size_t n) {
	if (!valid()) return std::unexpected(errc::invalid_state);
	if (!buf_ || n > buf_cap_ - pos_) {
		if (auto r = flush_buffer(); !r) return std::unexpected(r.error());
		if (!buf_ || n > buf_cap_) {
			size_t next_cap = std::max(n, buf_cap_ > 0 ? buf_cap_ : size_t(4096));
			auto next = std::make_unique_for_overwrite<std::byte[]>(next_cap);
			buf_ = std::move(next);
			buf_cap_ = next_cap;
		}
	}
	return buf_.get() + pos_;
}

status file_writer::flush() noexcept {
	if (!valid()) return std::unexpected(errc::invalid_state);
	return flush_buffer();
}

void file_writer::emergency_flush() noexcept {
	if (valid() && buf_ && pos_ > 0) {
		(void)platform::write_all(handle_.get(), reinterpret_cast<const char*>(buf_.get()), pos_);
		pos_ = 0;
	}
}

file_reader::file_reader(const std::filesystem::path& path, size_t buffer_size) : buf_cap_(buffer_size) {
	(void)open(path);
}

file_reader::file_reader(file_reader&& rhs) noexcept
	: handle_(std::move(rhs.handle_))
	, buf_(std::move(rhs.buf_))
	, buf_cap_(rhs.buf_cap_)
	, buf_alloc_(std::exchange(rhs.buf_alloc_, 0))
	, pos_(std::exchange(rhs.pos_, 0))
	, len_(std::exchange(rhs.len_, 0))
	, inline_byte_(rhs.inline_byte_)
	, inline_valid_(std::exchange(rhs.inline_valid_, false))
	, bytes_read_(std::exchange(rhs.bytes_read_, 0)) {}

file_reader& file_reader::operator = (file_reader&& rhs) noexcept {
	if (this != &rhs) {
		handle_ = std::move(rhs.handle_);
		buf_ = std::move(rhs.buf_);
		buf_cap_ = rhs.buf_cap_;
		buf_alloc_ = std::exchange(rhs.buf_alloc_, 0);
		pos_ = std::exchange(rhs.pos_, 0);
		len_ = std::exchange(rhs.len_, 0);
		inline_byte_ = rhs.inline_byte_;
		inline_valid_ = std::exchange(rhs.inline_valid_, false);
		bytes_read_ = std::exchange(rhs.bytes_read_, 0);
	}
	return *this;
}

void file_reader::ensure_buffer() noexcept {
	if (buf_cap_ == 0 || (buf_ && buf_alloc_ >= buf_cap_)) return;
	try {
		buf_ = std::make_unique_for_overwrite<std::byte[]>(buf_cap_);
		buf_alloc_ = buf_cap_;
	}
	catch (...) {
		buf_.reset();
		buf_alloc_ = 0;
		buf_cap_ = 0;
	}
}

bool file_reader::open(const std::filesystem::path& path) noexcept {
	close();
	handle_.reset(platform::open_file_read(path));
	bytes_read_ = 0;
	pos_ = 0;
	len_ = 0;
	inline_valid_ = false;
	if (valid()) ensure_buffer();
	return valid();
}

void file_reader::close() noexcept {
	pos_ = 0;
	len_ = 0;
	inline_valid_ = false;
	handle_.reset();
}

result<const std::byte*> file_reader::peek(size_t n) {
	if (!valid()) return std::unexpected(errc::invalid_state);
	if (n == 0) return buf_ ? buf_.get() + pos_ : nullptr;
	if (!buf_) {
		size_t cap = std::max(n, size_t(4096));
		buf_ = std::make_unique_for_overwrite<std::byte[]>(cap);
		buf_alloc_ = cap;
		pos_ = 0;
		len_ = 0;
		if (inline_valid_) {
			buf_[0] = inline_byte_;
			len_ = 1;
			inline_valid_ = false;
		}
	}
	if (len_ - pos_ >= n)
		return buf_.get() + pos_;
	size_t avail = len_ - pos_;
	if (pos_ > 0) {
		if (avail > 0)
			std::memmove(buf_.get(), buf_.get() + pos_, avail);
		pos_ = 0;
		len_ = avail;
	}
	if (n > buf_alloc_) {
		auto next = std::make_unique_for_overwrite<std::byte[]>(n);
		if (avail > 0) std::memcpy(next.get(), buf_.get(), avail);
		buf_ = std::move(next);
		buf_alloc_ = n;
	}
	while (len_ < n) {
		intptr_t got = platform::read_some(handle_.get(), reinterpret_cast<char*>(buf_.get() + len_), buf_alloc_ - len_);
		if (got < 0) return std::unexpected(errc::io_error);
		if (got == 0) return std::unexpected(errc::eof);
		len_ += static_cast<size_t>(got);
	}
	return buf_.get();
}

result<std::span<const std::byte>> file_reader::peek_available() noexcept {
	if (!valid()) return std::unexpected(errc::invalid_state);
	if (!buf_) {
		if (!inline_valid_) {
			intptr_t got = platform::read_some(handle_.get(), reinterpret_cast<char*>(&inline_byte_), 1);
			if (got < 0) return std::unexpected(errc::io_error);
			if (got == 0) return std::span<const std::byte>{};
			inline_valid_ = true;
		}
		return std::span<const std::byte>{ &inline_byte_, 1 };
	}
	if (pos_ == len_) {
		intptr_t got = platform::read_some(handle_.get(), reinterpret_cast<char*>(buf_.get()), buf_alloc_);
		if (got < 0) return std::unexpected(errc::io_error);
		pos_ = 0;
		len_ = static_cast<size_t>(got);
	}
	return std::span<const std::byte>{ buf_.get() + pos_, len_ - pos_ };
}

void file_reader::consume(size_t n) noexcept {
	if (!buf_) {
		if (inline_valid_ && n > 0) {
			inline_valid_ = false;
			bytes_read_ += 1;
		}
		return;
	}
	size_t step = std::min(n, len_ - pos_);
	pos_ += step;
	bytes_read_ += step;
}

result<size_t> file_reader::read_some(std::span<std::byte> dst) noexcept {
	if (!valid()) return std::unexpected(errc::invalid_state);
	if (dst.empty()) return size_t(0);

	if (!buf_) {
		if (inline_valid_) {
			dst[0] = inline_byte_;
			inline_valid_ = false;
			bytes_read_ += 1;
			return size_t(1);
		}
		intptr_t got = platform::read_some(handle_.get(), reinterpret_cast<char*>(dst.data()), dst.size());
		if (got < 0) return std::unexpected(errc::io_error);
		bytes_read_ += static_cast<uint64_t>(got);
		return static_cast<size_t>(got);
	}

	if (pos_ < len_) {
		size_t n = std::min(dst.size(), len_ - pos_);
		std::memcpy(dst.data(), buf_.get() + pos_, n);
		pos_ += n;
		bytes_read_ += n;
		return n;
	}

	if (dst.size() >= buf_alloc_) {
		intptr_t got = platform::read_some(handle_.get(), reinterpret_cast<char*>(dst.data()), dst.size());
		if (got < 0) return std::unexpected(errc::io_error);
		bytes_read_ += static_cast<uint64_t>(got);
		return static_cast<size_t>(got);
	}

	intptr_t got = platform::read_some(handle_.get(), reinterpret_cast<char*>(buf_.get()), buf_alloc_);
	if (got < 0) return std::unexpected(errc::io_error);
	pos_ = 0;
	len_ = static_cast<size_t>(got);
	if (len_ == 0) return size_t(0);
	size_t n = std::min(dst.size(), len_);
	std::memcpy(dst.data(), buf_.get(), n);
	pos_ = n;
	bytes_read_ += n;
	return n;
}

status file_reader::read_exact(std::span<std::byte> dst) noexcept {
	if (!valid()) return std::unexpected(errc::invalid_state);
	if (dst.empty()) return {};
	if (buf_ && dst.size() <= len_ - pos_) {
		std::memcpy(dst.data(), buf_.get() + pos_, dst.size());
		pos_ += dst.size();
		bytes_read_ += dst.size();
		return {};
	}
	return read_exact_from(*this, dst);
}

rotating_file_writer::rotating_file_writer(std::filesystem::path prefix, size_t max_file_size, std::string suffix, size_t buffer_size)
	: prefix_(std::move(prefix)), suffix_(std::move(suffix)), max_file_size_(max_file_size), file_(buffer_size), retry_limiter_(std::chrono::seconds(1), 2.0, std::chrono::seconds(60)) {
	advance();
}

status rotating_file_writer::write(std::span<const std::byte> bytes) {
	if (!file_.valid()) {
		if (retry_limiter_.update())
			advance();
		if (!file_.valid())
			return std::unexpected(errc::io_error);
	}
	if (auto r = file_.write(bytes); !r) {
		file_.close();
		return r;
	}
	retry_limiter_.reset();
	if ((current_size_ += bytes.size()) >= max_file_size_)
		advance();
	return {};
}

void rotating_file_writer::advance() {
	auto f = prefix_;
	f += std::format(".{}{}", index_, suffix_);
	if (file_.open(f))
		++index_;
	current_size_ = 0;
}

}
