#include "../platform.hpp"

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <unistd.h>

namespace spaceless::platform {

bool handle_valid(native_handle_t handle) noexcept {
	return handle >= 0;
}

native_handle_t open_file_write(const std::filesystem::path& path) noexcept {
	return ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
}

native_handle_t open_file_read(const std::filesystem::path& path) noexcept {
	return ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
}

temp_file create_temp_file(std::string_view prefix, std::string_view suffix) {
	std::error_code ec;
	auto dir = std::filesystem::temp_directory_path(ec);
	if (ec) return {};

	std::string name;
	name.reserve(prefix.size() + 6 + suffix.size());
	name += prefix;
	name += "XXXXXX";
	name += suffix;

	std::string full = (dir / name).string();
	int fd = suffix.empty()
		? ::mkstemp(full.data())
		: ::mkstemps(full.data(), static_cast<int>(suffix.size()));
	if (fd < 0) return {};
	(void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
	return { unique_handle(fd), std::filesystem::path(std::move(full)) };
}

void close_handle(native_handle_t handle) noexcept {
	if (handle >= 0)
		(void)::close(handle);
}

bool write_all(native_handle_t handle, const char* data, size_t size) noexcept {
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
}

intptr_t read_some(native_handle_t handle, char* dst, size_t size) noexcept {
	if (handle < 0) return -1;
	while (true) {
		ssize_t got = ::read(handle, dst, size);
		if (got < 0) {
			if (errno == EINTR) continue;
			return -1;
		}
		return static_cast<intptr_t>(got);
	}
}

void write_stderr(const char* data, size_t size) noexcept {
	(void)write_all(STDERR_FILENO, data, size);
}

void write_stdout(const char* data, size_t size) noexcept {
	(void)write_all(STDOUT_FILENO, data, size);
}

void sync_handle(native_handle_t handle) noexcept {
	if (handle >= 0)
		(void)::fsync(handle);
}

}
