#include "platform.hpp"

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace spaceless::platform {

bool handle_valid(native_handle_t handle) noexcept {
	return handle >= 0;
}

native_handle_t open_file_write(const std::filesystem::path& path) noexcept {
	return ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
}

native_handle_t open_file_read(const std::filesystem::path& path) noexcept {
	return ::open(path.c_str(), O_RDONLY);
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

void sync_handle(native_handle_t handle) noexcept {
	if (handle >= 0)
		(void)::fsync(handle);
}

bool is_stdout_tty() noexcept {
	return ::isatty(STDOUT_FILENO) != 0;
}

int stdout_width() noexcept {
	winsize ws{};
	if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
		return static_cast<int>(ws.ws_col);
	return 80;
}

std::optional<std::string> get_env(std::string_view name) {
	if (name.empty()) return std::nullopt;
	std::string key(name);
	if (const char* v = std::getenv(key.c_str()))
		return std::string(v);
	return std::nullopt;
}

std::tm* gmtime_safe(const time_t* timer) noexcept {
	thread_local std::tm ret;
	return ::gmtime_r(timer, &ret);
}

std::tm* localtime_safe(const time_t* timer) noexcept {
	thread_local std::tm ret;
	return ::localtime_r(timer, &ret);
}

}
