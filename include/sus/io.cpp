#include "io.hpp"

#include <format>
#include <utility>

namespace spaceless::io {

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
	return platform::handle_valid(handle_);
}

bool file_writer::open(const std::filesystem::path& path) noexcept {
	close();
	handle_ = platform::open_file_write(path);
	bytes_written_ = 0;
	return valid();
}

void file_writer::close() noexcept {
	if (!valid()) return;
	platform::close_handle(handle_);
	handle_ = invalid_handle;
}

status file_writer::write(std::span<const std::byte> bytes) noexcept {
	if (!valid()) return std::unexpected(errc::invalid_state);
	if (bytes.empty()) return {};
	if (!platform::write_all(handle_, reinterpret_cast<const char*>(bytes.data()), bytes.size()))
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
	return platform::handle_valid(handle_);
}

bool file_reader::open(const std::filesystem::path& path) noexcept {
	close();
	handle_ = platform::open_file_read(path);
	bytes_read_ = 0;
	return valid();
}

void file_reader::close() noexcept {
	if (!valid()) return;
	platform::close_handle(handle_);
	handle_ = invalid_handle;
}

result<size_t> file_reader::read_some(std::span<std::byte> buf) noexcept {
	if (!valid()) return std::unexpected(errc::invalid_state);
	if (buf.empty()) return size_t(0);
	intptr_t got = platform::read_some(handle_, reinterpret_cast<char*>(buf.data()), buf.size());
	if (got < 0) return std::unexpected(errc::io_error);
	bytes_read_ += static_cast<uint64_t>(got);
	return static_cast<size_t>(got);
}

status file_reader::read_exact(std::span<std::byte> buf) noexcept {
	if (!valid()) return std::unexpected(errc::invalid_state);
	return read_exact_from(*this, buf);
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
