#include "time.hpp"
#include "platform.hpp"

namespace spaceless {

std::tm* gmtime_safe(const time_t* timer) {
	return platform::gmtime_safe(timer);
}

std::tm* localtime_safe(const time_t* timer) {
	return platform::localtime_safe(timer);
}

std::string format_local_time(std::chrono::system_clock::time_point tp, const char* fmt) {
	auto sec = std::chrono::floor<std::chrono::seconds>(tp);
	auto in_time_t = std::chrono::system_clock::to_time_t(sec);
	char buffer[128];
	if (auto local = localtime_safe(&in_time_t)) {
		if (size_t len = std::strftime(buffer, sizeof(buffer), fmt, local); len > 0)
			return std::string(buffer, len);
	}
	return {};
}

}
