#pragma once

#include "sus/core/macro.hpp"
#include "sus/core/reflect.hpp"
#include "sus/core/enum.hpp"
#include "sus/core/misc.hpp"
#include "sus/core/scope_guard.hpp"
#include "sus/platform/platform.hpp"
#include "sus/time/time.hpp"
#include "sus/time/rate_limit.hpp"
#include "sus/time/stop_watch.hpp"
#include "sus/math/math.hpp"
#include "sus/math/random.hpp"
#include "sus/io/io.hpp"
#include "sus/io/console.hpp"
#include "sus/io/table.hpp"
#include "sus/io/progress_bar.hpp"
#include "sus/serialize.hpp"
#include "sus/serialize/arguments.hpp"
#include "sus/core/any.hpp"
#include "sus/io/any_stream.hpp"
#include "sus/diag/debug.hpp"
#include "sus/diag/logging.hpp"
#include "sus/diag/crash.hpp"
#include "sus/testing/benchmark.hpp"

namespace spaceless {

struct init_option {
	console::init_option console_option = {};
	logging::init_option logging_option = {};
	crash::init_option crash_option = {};
};

void init(int argc, char** argv, init_option option = {});

}