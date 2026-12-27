#pragma once

#include <chrono>
#include <ctime>
#include <string>

namespace spaceless {

using duration = std::chrono::duration<double>;

[[nodiscard]] std::tm* gmtime_safe(const time_t* timer);
[[nodiscard]] std::tm* localtime_safe(const time_t* timer);
[[nodiscard]] std::string format_local_time(std::chrono::system_clock::time_point tp, const char* fmt = "%Y%m%d-%H%M%S");
[[nodiscard]] std::string format_duration(duration d, int num_units = 2, bool compact = false);
[[nodiscard]] std::string format_duration_short(duration d);
[[nodiscard]] std::string format_bytes(double bytes);
[[nodiscard]] std::string format_si(double value);

}
