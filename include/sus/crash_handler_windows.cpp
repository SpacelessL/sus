#include "crash_handler.hpp"

#include <chrono>
#include <filesystem>
#include <format>
#include <stacktrace>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>

#include "logging.hpp"
#include "time.hpp"

namespace spaceless {

namespace detail {
crash_handler::init_option& crash_handler_option() noexcept;
std::string& crash_handler_program() noexcept;
bool crash_handler_begin_crash() noexcept;
}

namespace {

static std::string_view exception_name(DWORD code) noexcept {
	switch (code) {
	case EXCEPTION_ACCESS_VIOLATION: return "EXCEPTION_ACCESS_VIOLATION";
	case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "EXCEPTION_ARRAY_BOUNDS_EXCEEDED";
	case EXCEPTION_BREAKPOINT: return "EXCEPTION_BREAKPOINT";
	case EXCEPTION_DATATYPE_MISALIGNMENT: return "EXCEPTION_DATATYPE_MISALIGNMENT";
	case EXCEPTION_FLT_DIVIDE_BY_ZERO: return "EXCEPTION_FLT_DIVIDE_BY_ZERO";
	case EXCEPTION_FLT_OVERFLOW: return "EXCEPTION_FLT_OVERFLOW";
	case EXCEPTION_ILLEGAL_INSTRUCTION: return "EXCEPTION_ILLEGAL_INSTRUCTION";
	case EXCEPTION_IN_PAGE_ERROR: return "EXCEPTION_IN_PAGE_ERROR";
	case EXCEPTION_INT_DIVIDE_BY_ZERO: return "EXCEPTION_INT_DIVIDE_BY_ZERO";
	case EXCEPTION_INT_OVERFLOW: return "EXCEPTION_INT_OVERFLOW";
	case EXCEPTION_PRIV_INSTRUCTION: return "EXCEPTION_PRIV_INSTRUCTION";
	case EXCEPTION_STACK_OVERFLOW: return "EXCEPTION_STACK_OVERFLOW";
	default: return "UNKNOWN_SEH_EXCEPTION";
	}
}

static void write_minidump(EXCEPTION_POINTERS* ep) noexcept {
	try {
		const auto& opt = detail::crash_handler_option();
		const auto& prog = detail::crash_handler_program();
		std::filesystem::path path;
		if (!opt.dump_path.empty())
			path = opt.dump_path;
		else {
			using namespace std::chrono;
			auto now = floor<seconds>(system_clock::now());
			auto in_time_t = system_clock::to_time_t(now);
			char buffer[32] = "";
			if (auto local = localtime_safe(&in_time_t))
				(void)std::strftime(buffer, sizeof(buffer), "%Y%m%d-%H%M%S", local);
			path = std::format("{}_{}.dmp", prog.empty() ? "sus" : prog, buffer);
		}
		HANDLE file = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file == INVALID_HANDLE_VALUE) return;

		MINIDUMP_EXCEPTION_INFORMATION mei{};
		mei.ThreadId = ::GetCurrentThreadId();
		mei.ExceptionPointers = ep;
		mei.ClientPointers = FALSE;
		(void)::MiniDumpWriteDump(::GetCurrentProcess(), ::GetCurrentProcessId(), file, MiniDumpNormal, ep ? &mei : nullptr, nullptr, nullptr);
		::CloseHandle(file);
	}
	catch (...) {}
}

static LONG WINAPI seh_handler(EXCEPTION_POINTERS* ep) noexcept {
	if (!detail::crash_handler_begin_crash())
		return EXCEPTION_CONTINUE_SEARCH;

	const auto& opt = detail::crash_handler_option();
	DWORD code = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionCode : 0;
	std::string_view reason = exception_name(code);

	logging::emergency_write("\n=== CRASH: ");
	logging::emergency_write(reason);
	logging::emergency_write(" ===\n");

	if (code != EXCEPTION_STACK_OVERFLOW && contains_all(opt.flags, crash_handler::init_option::print_stacktrace)) {
		try {
			auto trace = std::to_string(std::stacktrace::current());
			logging::emergency_write("Stacktrace:\n");
			logging::emergency_write(trace);
			logging::emergency_write("\n");
		}
		catch (...) {}
	}

	if (contains_all(opt.flags, crash_handler::init_option::flush_logs))
		logging::emergency_flush();

	if (contains_all(opt.flags, crash_handler::init_option::generate_coredump))
		write_minidump(ep);

	if (opt.on_crash) {
		try { opt.on_crash(crash_info{ reason, static_cast<int>(code) }); }
		catch (...) {}
	}

	return EXCEPTION_EXECUTE_HANDLER;
}

}

namespace detail {

void crash_handler_init_platform() {
	if (contains_all(crash_handler_option().flags, crash_handler::init_option::catch_signals))
		::SetUnhandledExceptionFilter(&seh_handler);
}

void crash_handler_on_terminate_platform() noexcept {
	if (contains_all(crash_handler_option().flags, crash_handler::init_option::generate_coredump))
		write_minidump(nullptr);
}

}

}
