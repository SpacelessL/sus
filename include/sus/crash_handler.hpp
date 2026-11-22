#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include "enum.hpp"

namespace spaceless {

struct crash_info {
	std::string_view reason;
	int code = 0;
};

class crash_handler {
public:
	struct init_option {
		enum class flag : uint8_t {
			none = 0,
			catch_signals = 1 << 0,
			catch_terminate = 1 << 1,
			flush_logs = 1 << 2,
			print_stacktrace = 1 << 3,
			generate_coredump = 1 << 4,
			all = catch_signals | catch_terminate | flush_logs | print_stacktrace | generate_coredump,
		};
		using enum flag;
		flag flags = all;
		std::string dump_path;
		std::function<void(const crash_info&)> on_crash;
	};

	static void init(std::string_view program) { init(program, init_option{}); }
	static void init(std::string_view program, init_option option);
};

template<>
struct is_bit_flags<crash_handler::init_option::flag> : std::true_type {};

}
