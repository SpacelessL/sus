#include "crash.hpp"

#include <atomic>
#include <chrono>
#include <exception>
#include <filesystem>
#include <format>
#include <stacktrace>

#include "logging.hpp"
#include "platform.hpp"
#include "time.hpp"

namespace spaceless {

namespace detail {
platform::native_handle_t emergency_file_handle() noexcept;
}

namespace {

static crash::init_option g_option;
static std::string g_program;
static std::atomic_flag g_crashing = ATOMIC_FLAG_INIT;

static std::filesystem::path make_dump_path() {
	if (!g_option.dump_path.empty())
		return g_option.dump_path;
	using namespace std::chrono;
	auto now = floor<seconds>(system_clock::now());
	auto in_time_t = system_clock::to_time_t(now);
	char buffer[32] = "";
	if (auto local = localtime_safe(&in_time_t))
		(void)std::strftime(buffer, sizeof(buffer), "%Y%m%d-%H%M%S", local);
	return std::format("{}_{}.dmp", g_program.empty() ? "sus" : g_program, buffer);
}

static void on_platform_crash(const platform::crash_context& ctx) noexcept {
	if (g_crashing.test_and_set(std::memory_order_acq_rel))
		return;

	logging::emergency_write("\n=== CRASH: ");
	logging::emergency_write(ctx.reason);
	logging::emergency_write(" ===\n");

	if (!ctx.stack_overflow && contains_all(g_option.flags, crash::init_option::print_stacktrace)) {
		logging::emergency_write("Stacktrace:\n");
		platform::write_crash_stacktrace(detail::emergency_file_handle());
	}

	if (contains_all(g_option.flags, crash::init_option::flush_logs))
		logging::emergency_flush();

	if (ctx.needs_dump_file && contains_all(g_option.flags, crash::init_option::generate_coredump)) {
		try { platform::write_crash_dump(make_dump_path(), ctx.native_info); }
		catch (...) {}
	}

	if (g_option.on_crash) {
		try { g_option.on_crash(crash_info{ ctx.reason, ctx.code }); }
		catch (...) {}
	}
}

static void terminate_handler() noexcept {
	if (g_crashing.test_and_set(std::memory_order_acq_rel))
		platform::abort_process(contains_all(g_option.flags, crash::init_option::generate_coredump));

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

		if (contains_all(g_option.flags, crash::init_option::print_stacktrace)) {
			auto trace = std::to_string(std::stacktrace::current());
			logging::emergency_write("Stacktrace:\n");
			logging::emergency_write(trace);
			logging::emergency_write("\n");
		}
	}
	catch (...) {}

	if (contains_all(g_option.flags, crash::init_option::flush_logs)) {
		logging::flush();
		logging::emergency_flush();
	}

	if (contains_all(g_option.flags, crash::init_option::generate_coredump)) {
		try { platform::write_crash_dump(make_dump_path(), nullptr); }
		catch (...) {}
	}

	if (g_option.on_crash) {
		try { g_option.on_crash(crash_info{ "std::terminate", 0 }); }
		catch (...) {}
	}

	platform::abort_process(contains_all(g_option.flags, crash::init_option::generate_coredump));
}

}

void crash::init(std::string_view program, init_option option) {
	g_program = std::string(program);
	g_option = std::move(option);

	bool gen_coredump = contains_all(g_option.flags, init_option::generate_coredump);
	if (gen_coredump)
		platform::enable_coredump();

	if (contains_all(g_option.flags, init_option::catch_terminate))
		std::set_terminate(&terminate_handler);

	if (contains_all(g_option.flags, init_option::catch_signals))
		platform::install_crash_handler(&on_platform_crash, gen_coredump);
}

}
