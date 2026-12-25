#include "debug.hpp"
#include "logging.hpp"

#if !defined(SUS_DISABLE_DEBUG_BREAK) && __has_include(<debugging>)
#include <debugging>
#endif

namespace spaceless::detail {

static std::string indent_lines(std::string_view s) {
	std::string out;
	out.reserve(s.size() + 64);
	for (char c : s) {
		out.push_back(c);
		if (c == '\n') out.push_back('\t');
	}
	return out;
}

void report_error(std::string_view assertion, std::string_view reason, std::stacktrace trace, std::source_location loc) {
#if !defined(SUS_DISABLE_DEBUG_BREAK) && __has_include(<debugging>)
	std::breakpoint_if_debugging();
#endif
	log_dispatcher dispatcher(loc);
	dispatcher.get_proxy(log_level::critical)("\n{}{}{}\nStacktrace:\n\t{}", assertion, reason.empty() ? "." : ": ", reason, indent_lines(std::to_string(trace)));
	logging::flush();
	throw assert_error(std::format("{}{}{}", assertion, reason.empty() ? "" : " : ", reason), std::move(trace), loc);
}

}
