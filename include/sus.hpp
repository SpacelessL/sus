#pragma once

#include "sus/platform.hpp"
#include "sus/io.hpp"
#include "sus/logging.hpp"
#include "sus/crash_handler.hpp"
#include "sus/benchmark.hpp"
#include "sus/debug.hpp"
#include "sus/macro.hpp"
#include "sus/math.hpp"
#include "sus/misc.hpp"
#include "sus/progress_bar.hpp"
#include "sus/random.hpp"
#include "sus/rate_limit.hpp"
#include "sus/scope_guard.hpp"
#include "sus/stop_watch.hpp"
#include "sus/enum.hpp"
#include "sus/serialize.hpp"
#include "sus/arguments.hpp"
#include "sus/any.hpp"

namespace spaceless {

struct init_option {
	logging::init_option logging_option;
	crash_handler::init_option crash_option;
};

void init(int argc, char** argv, init_option option = {});

}