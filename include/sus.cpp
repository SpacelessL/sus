#include "sus.hpp"

namespace spaceless {

void init(int argc, char** argv, init_option option) {
	std::string_view program = argc > 0 && argv[0] ? argv[0] : "sus";
	console::init(option.console_option);
	logging::init(program, option.logging_option);
	crash::init(program, std::move(option.crash_option));
}

}
