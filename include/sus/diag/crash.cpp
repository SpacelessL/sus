#include "crash.hpp"

#include <atomic>
#include <chrono>
#include <exception>
#include <filesystem>
#include <format>
#include <stacktrace>

#include "logging.hpp"
#include "../platform/platform.hpp"
#include "../time/time.hpp"

namespace spaceless {

namespace detail {
platform::native_handle_t emergency_file_handle() noexcept;
}

namespace {

static crash::init_option& crash_option() noexcept {
	static auto* opt = new crash::init_option();
	return *opt;
}

static std::string& crash_program() noexcept {
	static auto* prog = new std::string();
	return *prog;
}

static std::atomic<uint64_t> g_crashing_tid = 0;

static bool claim_crash_owner() noexcept {
	uint64_t tid = platform::current_thread_id();
	if (tid == 0) tid = 1;
	uint64_t expected = 0;
	if (g_crashing_tid.compare_exchange_strong(expected, tid, std::memory_order_acq_rel))
		return true;
	if (expected != tid)
		platform::park_crashing_thread();
	return false;
}

static std::filesystem::path make_dump_path() {
	const auto& opt = crash_option();
	if (!opt.dump_path.empty())
		return opt.dump_path;
	auto ts = format_local_time(std::chrono::system_clock::now());
	const auto& prog = crash_program();
	return std::format("{}_{}.dmp", prog.empty() ? "sus" : prog, ts);
}

static void on_platform_crash(const platform::crash_context& ctx) noexcept {
	if (!claim_crash_owner())
		return;

	const auto& opt = crash_option();

	if (contains_all(opt.flags, crash::init_option::flush_logs))
		logging::emergency_flush();

	logging::emergency_write("\n=== CRASH: ");
	logging::emergency_write(ctx.reason);
	logging::emergency_write(" ===\n");

	if (!ctx.stack_overflow && contains_all(opt.flags, crash::init_option::print_stacktrace)) {
		logging::emergency_write("Stacktrace:\n");
		platform::write_crash_stacktrace(detail::emergency_file_handle());
	}

	platform::sync_handle(detail::emergency_file_handle());

	if (ctx.needs_dump_file && contains_all(opt.flags, crash::init_option::generate_coredump)) {
		try { platform::write_crash_dump(make_dump_path(), ctx.native_info); }
		catch (...) {}
	}

	if (opt.on_crash) {
		try { opt.on_crash(crash_info{ ctx.reason, ctx.code }); }
		catch (...) {}
	}

	platform::sync_handle(detail::emergency_file_handle());
}

static void terminate_handler() noexcept {
	const auto& opt = crash_option();
	bool allow_core = contains_all(opt.flags, crash::init_option::generate_coredump);
	if (!claim_crash_owner())
		platform::abort_process(allow_core);

	if (contains_all(opt.flags, crash::init_option::flush_logs))
		logging::emergency_flush();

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

		if (contains_all(opt.flags, crash::init_option::print_stacktrace)) {
			auto trace = std::to_string(std::stacktrace::current());
			logging::emergency_write("Stacktrace:\n");
			logging::emergency_write(trace);
			logging::emergency_write("\n");
		}
	}
	catch (...) {}

	platform::sync_handle(detail::emergency_file_handle());

	if (allow_core) {
		try { platform::write_crash_dump(make_dump_path(), nullptr); }
		catch (...) {}
	}

	if (opt.on_crash) {
		try { opt.on_crash(crash_info{ "std::terminate", 0 }); }
		catch (...) {}
	}

	platform::sync_handle(detail::emergency_file_handle());
	platform::abort_process(allow_core);
}

}

void crash::init(std::string_view program, init_option option) {
	crash_program() = std::filesystem::path(program).filename().string();
	crash_option() = std::move(option);

	bool gen_coredump = contains_all(crash_option().flags, init_option::generate_coredump);
	if (gen_coredump)
		platform::enable_coredump();

	if (contains_all(crash_option().flags, init_option::catch_terminate))
		std::set_terminate(&terminate_handler);

	if (contains_all(crash_option().flags, init_option::catch_signals))
		platform::install_crash_handler(&on_platform_crash, gen_coredump);
}

}
