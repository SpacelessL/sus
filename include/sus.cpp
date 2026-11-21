#include "sus.hpp"

namespace spaceless {

void init(int argc, char** argv, init_option option) {
	logging::init(argc > 0 && argv[0] ? argv[0] : "sus", option.logging_option);
}

}
