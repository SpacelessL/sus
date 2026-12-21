#include "io.hpp"

#include <cstdio>
#include <format>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace spaceless::io {

bool raw_write_all(native_handle_t handle, const char* data, size_t size) noexcept {
#if defined(_WIN32)
	if (!handle || handle == INVALID_HANDLE_VALUE) return false;
	while (size > 0) {
		DWORD chunk = size > 0x7FFFFFFF ? 0x7FFFFFFF : static_cast<DWORD>(size);
		DWORD written = 0;
		if (!::WriteFile(handle, data, chunk, &written, nullptr) || written == 0)
			return false;
		data += written;
		size -= written;
	}
	return true;
#else
	if (handle < 0) return false;
	while (size > 0) {
		ssize_t written = ::write(handle, data, size);
		if (written < 0) {
			if (errno == EINTR) continue;
			return false;
		}
		if (written == 0) return false;
		data += written;
		size -= static_cast<size_t>(written);
	}
	return true;
#endif
}

void raw_write_stderr(const char* data, size_t size) noexcept {
#if defined(_WIN32)
	(void)raw_write_all(::GetStdHandle(STD_ERROR_HANDLE), data, size);
#else
	(void)raw_write_all(STDERR_FILENO, data, size);
#endif
}

void raw_sync(native_handle_t handle) noexcept {
#if defined(_WIN32)
	if (handle && handle != INVALID_HANDLE_VALUE)
		(void)::FlushFileBuffers(handle);
#else
	if (handle >= 0)
		(void)::fsync(handle);
#endif
}

bool is_stdout_tty() noexcept {
#if defined(_WIN32)
	return ::_isatty(::_fileno(stdout)) != 0;
#else
	return ::isatty(STDOUT_FILENO) != 0;
#endif
}

file_writer::file_writer(const std::filesystem::path& path) {
	(void)open(path);
}

file_writer::~file_writer() {
	close();
}

file_writer::file_writer(file_writer&& rhs) noexcept
	: handle_(std::exchange(rhs.handle_, invalid_handle))
	, bytes_written_(std::exchange(rhs.bytes_written_, 0)) {}

file_writer& file_writer::operator = (file_writer&& rhs) noexcept {
	if (this != &rhs) {
		close();
		handle_ = std::exchange(rhs.handle_, invalid_handle);
		bytes_written_ = std::exchange(rhs.bytes_written_, 0);
	}
	return *this;
}

bool file_writer::valid() const noexcept {
#if defined(_WIN32)
	return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE;
#else
	return handle_ >= 0;
#endif
}

bool file_writer::open(const std::filesystem::path& path) noexcept {
	close();
#if defined(_WIN32)
	handle_ = ::CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (handle_ == INVALID_HANDLE_VALUE)
		handle_ = invalid_handle;
#else
	handle_ = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
#endif
	bytes_written_ = 0;
	return valid();
}

void file_writer::close() noexcept {
	if (!valid()) return;
#if defined(_WIN32)
	::CloseHandle(handle_);
#else
	::close(handle_);
#endif
	handle_ = invalid_handle;
}

status file_writer::write(std::span<const std::byte> bytes) noexcept {
	if (!valid()) return std::unexpected(errc::invalid_state);
	if (bytes.empty()) return {};
	if (!raw_write_all(handle_, reinterpret_cast<const char*>(bytes.data()), bytes.size()))
		return std::unexpected(errc::io_error);
	bytes_written_ += bytes.size();
	return {};
}

status file_writer::flush() noexcept {
	if (!valid()) return std::unexpected(errc::invalid_state);
	return {};
}

file_reader::file_reader(const std::filesystem::path& path) {
	(void)open(path);
}

file_reader::~file_reader() {
	close();
}

file_reader::file_reader(file_reader&& rhs) noexcept
	: handle_(std::exchange(rhs.handle_, invalid_handle))
	, bytes_read_(std::exchange(rhs.bytes_read_, 0)) {}

file_reader& file_reader::operator = (file_reader&& rhs) noexcept {
	if (this != &rhs) {
		close();
		handle_ = std::exchange(rhs.handle_, invalid_handle);
		bytes_read_ = std::exchange(rhs.bytes_read_, 0);
	}
	return *this;
}

bool file_reader::valid() const noexcept {
#if defined(_WIN32)
	return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE;
#else
	return handle_ >= 0;
#endif
}

bool file_reader::open(const std::filesystem::path& path) noexcept {
	close();
#if defined(_WIN32)
	handle_ = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (handle_ == INVALID_HANDLE_VALUE)
		handle_ = invalid_handle;
#else
	handle_ = ::open(path.c_str(), O_RDONLY);
#endif
	bytes_read_ = 0;
	return valid();
}

void file_reader::close() noexcept {
	if (!valid()) return;
#if defined(_WIN32)
	::CloseHandle(handle_);
#else
	::close(handle_);
#endif
	handle_ = invalid_handle;
}

status file_reader::read_exact(std::span<std::byte> buf) noexcept {
	if (!valid()) return std::unexpected(errc::invalid_state);
	auto* dst = reinterpret_cast<char*>(buf.data());
	size_t remaining = buf.size();
	while (remaining > 0) {
#if defined(_WIN32)
		DWORD chunk = remaining > 0x7FFFFFFF ? 0x7FFFFFFF : static_cast<DWORD>(remaining);
		DWORD got = 0;
		if (!::ReadFile(handle_, dst, chunk, &got, nullptr))
			return std::unexpected(errc::io_error);
		if (got == 0)
			return std::unexpected(errc::eof);
		dst += got;
		remaining -= got;
		bytes_read_ += got;
#else
		ssize_t got = ::read(handle_, dst, remaining);
		if (got < 0) {
			if (errno == EINTR) continue;
			return std::unexpected(errc::io_error);
		}
		if (got == 0)
			return std::unexpected(errc::eof);
		dst += got;
		remaining -= static_cast<size_t>(got);
		bytes_read_ += static_cast<uint64_t>(got);
#endif
	}
	return {};
}

rotating_file_writer::rotating_file_writer(std::filesystem::path prefix, size_t max_file_size, std::string suffix)
	: prefix_(std::move(prefix)), suffix_(std::move(suffix)), max_file_size_(max_file_size), retry_limiter_(1.0, 2.0, 60.0) {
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
