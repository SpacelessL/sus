#include "../platform.hpp"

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

bool is_stdout_tty() noexcept {
	HANDLE h = ::GetStdHandle(STD_OUTPUT_HANDLE);
	if (h == INVALID_HANDLE_VALUE || h == nullptr) return false;
	DWORD mode = 0;
	return ::GetConsoleMode(h, &mode) != 0;
}

console_caps query_console_caps() noexcept {
	HANDLE h = ::GetStdHandle(STD_OUTPUT_HANDLE);
	if (h == INVALID_HANDLE_VALUE || h == nullptr) return {};
	DWORD mode = 0;
	if (!::GetConsoleMode(h, &mode)) return {};
	bool vt = ::SetConsoleMode(h, mode | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
	bool utf8 = (::GetConsoleOutputCP() == CP_UTF8) || (::SetConsoleOutputCP(CP_UTF8) != 0);
	return { true, vt, utf8 };
}

int stdout_width() noexcept {
	CONSOLE_SCREEN_BUFFER_INFO csbi{};
	if (::GetConsoleScreenBufferInfo(::GetStdHandle(STD_OUTPUT_HANDLE), &csbi))
		return static_cast<int>(csbi.srWindow.Right - csbi.srWindow.Left + 1);
	return 80;
}

int stdout_height() noexcept {
	CONSOLE_SCREEN_BUFFER_INFO csbi{};
	if (::GetConsoleScreenBufferInfo(::GetStdHandle(STD_OUTPUT_HANDLE), &csbi))
		return static_cast<int>(csbi.srWindow.Bottom - csbi.srWindow.Top + 1);
	return 24;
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

uint64_t current_thread_id() noexcept {
	return static_cast<uint64_t>(::GetCurrentThreadId());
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
