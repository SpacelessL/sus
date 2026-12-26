#include "time.hpp"
#include "platform.hpp"

namespace spaceless {

std::tm* gmtime_safe(const time_t* timer) {
	return platform::gmtime_safe(timer);
}

std::tm* localtime_safe(const time_t* timer) {
	return platform::localtime_safe(timer);
}

}
