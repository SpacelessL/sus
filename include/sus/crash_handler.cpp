#include "crash_handler.hpp"

#include <atomic>
#include <cstdlib>
#include <exception>
#include <stacktrace>

#include "logging.hpp"

namespace spaceless {

namespace detail {

crash_handler::init_option& crash_handler_option() noexcept {
	static crash_handler::init_option opt;
	return opt;
}

std::string& crash_handler_program() noexcept {
	static std::string prog;
	return prog;
}

bool crash_handler_begin_crash() noexcept {
	static std::atomic_flag crashing = ATOMIC_FLAG_INIT;
	return !crashing.test_and_set(std::memory_order_acq_rel);
}

void crash_handler_init_platform();
void crash_handler_on_terminate_platform() noexcept;

}

namespace {

static void terminate_handler() noexcept {
	if (!detail::crash_handler_begin_crash())
		std::abort();

	const auto& opt = detail::crash_handler_option();

	std::string detail_msg;
	if (auto eptr = std::current_exception()) {
		try { std::rethrow_exception(eptr); }
		catch (const std::exception& e) { detail_msg = e.what(); }
		catch (...) { detail_msg = "unknown exception"; }
	}

	try {
		logging::emergency_write("\n=== CRASH: std::terminate");
		if (!detail_msg.empty()) {
			logging::emergency_write(": ");
			logging::emergency_write(detail_msg);
		}
		logging::emergency_write(" ===\n");

		if (contains_all(opt.flags, crash_handler::init_option::print_stacktrace)) {
			auto trace = std::to_string(std::stacktrace::current());
			logging::emergency_write("Stacktrace:\n");
			logging::emergency_write(trace);
			logging::emergency_write("\n");
		}
	}
	catch (...) {}

	if (contains_all(opt.flags, crash_handler::init_option::flush_logs)) {
		logging::flush();
		logging::emergency_flush();
	}

	if (opt.on_crash) {
		try { opt.on_crash(crash_info{ "std::terminate", 0 }); }
		catch (...) {}
	}

	detail::crash_handler_on_terminate_platform();
	std::abort();
}

}

void crash_handler::init(std::string_view program, init_option option) {
	detail::crash_handler_program() = std::string(program);
	detail::crash_handler_option() = std::move(option);

	if (contains_all(detail::crash_handler_option().flags, init_option::catch_terminate))
		std::set_terminate(&terminate_handler);

	detail::crash_handler_init_platform();
}

}
