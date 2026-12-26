#pragma once

#include <chrono>
#include <ctime>
#include <string>

namespace spaceless {

[[nodiscard]] std::tm* gmtime_safe(const time_t* timer);
[[nodiscard]] std::tm* localtime_safe(const time_t* timer);
[[nodiscard]] std::string format_local_time(std::chrono::system_clock::time_point tp, const char* fmt = "%Y%m%d-%H%M%S");

}
