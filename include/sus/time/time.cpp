#include "time.hpp"
#include "../platform/platform.hpp"

#include <cmath>
#include <format>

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

std::string format_duration(duration d, int num_units, bool compact) {
	using namespace std::chrono;
	if (!std::isfinite(d.count()) || !(std::abs(d.count()) < 1e30)) return compact ? "--" : "unknown";
	if (d.count() < 0) return "-" + format_duration(-d, num_units, compact);

	if (num_units <= 0 || num_units > 11) num_units = 11;

	if (compact) {
		double s = d.count();
		if (s < 1.0)
			return std::format("{:.0f}ms", s * 1000.0);
		if (s < 60.0)
			return std::format("{:.1f}s", s);
		if (s >= 86400.0 * 365.25 * 1e6)
			return std::format("{:.2e}s", s);
		auto total_s = static_cast<int64_t>(s);
		int64_t days_v = total_s / 86400;
		int64_t hrs = (total_s % 86400) / 3600;
		int64_t mins = (total_s % 3600) / 60;
		int64_t secs = total_s % 60;
		if (days_v > 0)
			return std::format("{}d{}h", days_v, hrs);
		if (hrs > 0)
			return std::format("{}h{:02}m", hrs, mins);
		return std::format("{}m{:02}s", mins, secs);
	}

	std::string ret;
	ret.reserve(static_cast<size_t>(num_units) * 15);
	int used = 0;
	auto process = [&]<typename D>(const char* unit) {
		auto n = floor<D>(d);
		d -= n;
		constexpr bool is_second = std::is_same_v<D, seconds>;
		if (used < num_units && (n.count() || !ret.empty() || is_second)) {
			++used;
			if (!ret.empty()) ret += " ";
			if (is_second && used < num_units) {
				d += n;
				ret += std::format("{:.3f} {}{}", d.count(), unit, d.count() == 1.0 ? "" : "s");
			}
			else
				ret += std::format("{} {}{}", n.count(), unit, n.count() == 1 ? "" : "s");
		}
	};

	process.operator()<std::chrono::duration<int64_t, std::ratio_multiply<years::period, std::giga>>>("gigayear");
	process.operator()<std::chrono::duration<int16_t, std::ratio_multiply<years::period, std::mega>>>("megayear");
	process.operator()<std::chrono::duration<int16_t, std::ratio_multiply<years::period, std::kilo>>>("kiloyear");
	process.operator()<years>("year");
	process.operator()<months>("month");
	process.operator()<weeks>("week");
	process.operator()<days>("day");
	process.operator()<hours>("hour");
	process.operator()<minutes>("minute");
	process.operator()<seconds>("second");

	return ret;
}

std::string format_duration_short(duration d) {
	double sec = d.count();
	if (!std::isfinite(sec)) return "--";
	double abs_s = std::abs(sec);
	if (abs_s < 1e-6) return std::format("{:.2f} ns", sec * 1e9);
	if (abs_s < 1e-3) return std::format("{:.2f} us", sec * 1e6);
	if (abs_s < 1.0) return std::format("{:.2f} ms", sec * 1e3);
	return std::format("{:.2f} s", sec);
}

std::string format_bytes(double bytes) {
	if (!std::isfinite(bytes)) return "--";
	static constexpr const char* kUnits[] = { "B", "KB", "MB", "GB", "TB", "PB" };
	double sign = bytes < 0 ? -1.0 : 1.0;
	double v = std::abs(bytes);
	size_t idx = 0;
	while (v >= 1024.0 && idx + 1 < std::size(kUnits)) {
		v /= 1024.0;
		++idx;
	}
	v *= sign;
	if (idx == 0) return std::format("{:.0f} {}", v, kUnits[idx]);
	if (std::abs(v) >= 100.0) return std::format("{:.0f} {}", v, kUnits[idx]);
	if (std::abs(v) >= 10.0) return std::format("{:.1f} {}", v, kUnits[idx]);
	return std::format("{:.2f} {}", v, kUnits[idx]);
}

std::string format_si(double value) {
	if (!std::isfinite(value)) return "--";
	static constexpr const char* kUnits[] = { "", "k", "M", "G", "T", "P" };
	double sign = value < 0 ? -1.0 : 1.0;
	double v = std::abs(value);
	size_t idx = 0;
	while (v >= 1000.0 && idx + 1 < std::size(kUnits)) {
		v /= 1000.0;
		++idx;
	}
	v *= sign;
	if (idx == 0) return std::format("{:g}", v);
	if (std::abs(v) >= 100.0) return std::format("{:.0f}{}", v, kUnits[idx]);
	if (std::abs(v) >= 10.0) return std::format("{:.1f}{}", v, kUnits[idx]);
	return std::format("{:.2f}{}", v, kUnits[idx]);
}

}
