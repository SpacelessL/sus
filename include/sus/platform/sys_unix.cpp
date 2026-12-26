#include "../platform.hpp"

#include <cstdlib>
#include <sys/ioctl.h>
#include <unistd.h>

namespace spaceless::platform {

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
