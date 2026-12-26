#include "../platform.hpp"

#include <cstdlib>
#include <pthread.h>
#include <sys/ioctl.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif

namespace spaceless::platform {

bool is_stdout_tty() noexcept {
	return ::isatty(STDOUT_FILENO) != 0;
}

console_caps query_console_caps() noexcept {
	bool tty = is_stdout_tty();
	return { tty, tty, true };
}

int stdout_width() noexcept {
	winsize ws{};
	if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
		return static_cast<int>(ws.ws_col);
	return 80;
}

int stdout_height() noexcept {
	winsize ws{};
	if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0)
		return static_cast<int>(ws.ws_row);
	return 24;
}

std::optional<std::string> get_env(std::string_view name) {
	if (name.empty()) return std::nullopt;
	std::string key(name);
	if (const char* v = std::getenv(key.c_str()))
		return std::string(v);
	return std::nullopt;
}

uint64_t current_thread_id() noexcept {
#if defined(__linux__)
	return static_cast<uint64_t>(::syscall(SYS_gettid));
#elif defined(__APPLE__)
	uint64_t tid = 0;
	(void)::pthread_threadid_np(nullptr, &tid);
	return tid;
#else
	return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(::pthread_self()));
#endif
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
