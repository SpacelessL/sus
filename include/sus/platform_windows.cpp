#include "platform.hpp"

#include <cstdio>
#include <cstdlib>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>

namespace spaceless::platform {

bool handle_valid(native_handle_t handle) noexcept {
	return handle != nullptr && handle != INVALID_HANDLE_VALUE;
}

native_handle_t open_file_write(const std::filesystem::path& path) noexcept {
	HANDLE h = ::CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	return h == INVALID_HANDLE_VALUE ? invalid_handle : h;
}

native_handle_t open_file_read(const std::filesystem::path& path) noexcept {
	HANDLE h = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	return h == INVALID_HANDLE_VALUE ? invalid_handle : h;
}

void close_handle(native_handle_t handle) noexcept {
	if (handle_valid(handle))
		::CloseHandle(handle);
}

bool write_all(native_handle_t handle, const char* data, size_t size) noexcept {
	if (!handle_valid(handle)) return false;
	while (size > 0) {
		DWORD chunk = size > 0x7FFFFFFF ? 0x7FFFFFFF : static_cast<DWORD>(size);
		DWORD written = 0;
		if (!::WriteFile(handle, data, chunk, &written, nullptr) || written == 0)
			return false;
		data += written;
		size -= written;
	}
	return true;
}

intptr_t read_some(native_handle_t handle, char* dst, size_t size) noexcept {
	if (!handle_valid(handle)) return -1;
	DWORD chunk = size > 0x7FFFFFFF ? 0x7FFFFFFF : static_cast<DWORD>(size);
	DWORD got = 0;
	if (!::ReadFile(handle, dst, chunk, &got, nullptr))
		return -1;
	return static_cast<intptr_t>(got);
}

void write_stderr(const char* data, size_t size) noexcept {
	(void)write_all(::GetStdHandle(STD_ERROR_HANDLE), data, size);
}

void sync_handle(native_handle_t handle) noexcept {
	if (handle_valid(handle))
		(void)::FlushFileBuffers(handle);
}

bool is_stdout_tty() noexcept {
	return ::_isatty(::_fileno(stdout)) != 0;
}

int stdout_width() noexcept {
	CONSOLE_SCREEN_BUFFER_INFO csbi{};
	if (::GetConsoleScreenBufferInfo(::GetStdHandle(STD_OUTPUT_HANDLE), &csbi))
		return static_cast<int>(csbi.srWindow.Right - csbi.srWindow.Left + 1);
	return 80;
}

std::optional<std::string> get_env(std::string_view name) {
	if (name.empty()) return std::nullopt;
	std::string key(name);
	char* buf = nullptr;
	size_t len = 0;
	if (::_dupenv_s(&buf, &len, key.c_str()) == 0 && buf) {
		std::string val(buf);
		std::free(buf);
		return val;
	}
	return std::nullopt;
}

std::tm* gmtime_safe(const time_t* timer) noexcept {
	thread_local std::tm ret;
	return ::gmtime_s(&ret, timer) ? nullptr : &ret;
}

std::tm* localtime_safe(const time_t* timer) noexcept {
	thread_local std::tm ret;
	return ::localtime_s(&ret, timer) ? nullptr : &ret;
}

}
