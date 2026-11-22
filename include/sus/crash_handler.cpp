#include "crash_handler.hpp"

#include <atomic>
#include <cstdlib>
#include <exception>
#include <stacktrace>

#if defined(_WIN32)
#include <chrono>
#include <filesystem>
#include <format>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#include "time.hpp"
#else
#include <csignal>
#include <vector>
#include <unistd.h>
#include <sys/resource.h>
#if defined(__GLIBC__) || defined(__APPLE__)
#include <execinfo.h>
#endif
#endif

#include "logging.hpp"

namespace spaceless {

#if !defined(_WIN32)
namespace detail {
int emergency_file_fd() noexcept;
}
#endif

namespace {

static crash_handler::init_option g_option;
static std::string g_program;
static std::atomic_flag g_crashing = ATOMIC_FLAG_INIT;

#if defined(_WIN32)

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
		std::filesystem::path path;
		if (!g_option.dump_path.empty())
			path = g_option.dump_path;
		else {
			using namespace std::chrono;
			auto now = floor<seconds>(system_clock::now());
			auto in_time_t = system_clock::to_time_t(now);
			char buffer[32] = "";
			if (auto local = localtime_safe(&in_time_t))
				(void)std::strftime(buffer, sizeof(buffer), "%Y%m%d-%H%M%S", local);
			path = std::format("{}_{}.dmp", g_program.empty() ? "sus" : g_program, buffer);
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
	if (g_crashing.test_and_set(std::memory_order_acq_rel))
		return EXCEPTION_CONTINUE_SEARCH;

	DWORD code = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionCode : 0;
	std::string_view reason = exception_name(code);

	logging::emergency_write("\n=== CRASH: ");
	logging::emergency_write(reason);
	logging::emergency_write(" ===\n");

	if (code != EXCEPTION_STACK_OVERFLOW && contains_all(g_option.flags, crash_handler::init_option::print_stacktrace)) {
		try {
			auto trace = std::to_string(std::stacktrace::current());
			logging::emergency_write("Stacktrace:\n");
			logging::emergency_write(trace);
			logging::emergency_write("\n");
		}
		catch (...) {}
	}

	if (contains_all(g_option.flags, crash_handler::init_option::flush_logs))
		logging::emergency_flush();

	if (contains_all(g_option.flags, crash_handler::init_option::generate_coredump))
		write_minidump(ep);

	if (g_option.on_crash) {
		try { g_option.on_crash(crash_info{ reason, static_cast<int>(code) }); }
		catch (...) {}
	}

	return EXCEPTION_EXECUTE_HANDLER;
}

#else

static std::vector<char> g_alt_stack;

static std::string_view signal_name(int sig) noexcept {
	switch (sig) {
	case SIGSEGV: return "SIGSEGV";
	case SIGABRT: return "SIGABRT";
	case SIGFPE: return "SIGFPE";
	case SIGILL: return "SIGILL";
	case SIGBUS: return "SIGBUS";
	default: return "UNKNOWN_SIGNAL";
	}
}

static void reraise_default(int sig) noexcept {
	std::signal(sig, SIG_DFL);
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, sig);
	(void)::sigprocmask(SIG_UNBLOCK, &set, nullptr);
	::raise(sig);
}

static void signal_handler(int sig) noexcept {
	if (g_crashing.test_and_set(std::memory_order_acq_rel)) {
		if (contains_all(g_option.flags, crash_handler::init_option::generate_coredump))
			reraise_default(sig);
		::_exit(128 + sig);
	}

	std::string_view reason = signal_name(sig);
	logging::emergency_write("\n=== CRASH: ");
	logging::emergency_write(reason);
	logging::emergency_write(" ===\n");

	if (contains_all(g_option.flags, crash_handler::init_option::print_stacktrace)) {
#if defined(__GLIBC__) || defined(__APPLE__)
		logging::emergency_write("Stacktrace:\n");
		void* frames[64];
		int count = ::backtrace(frames, 64);
		::backtrace_symbols_fd(frames, count, STDERR_FILENO);
		if (int fd = detail::emergency_file_fd(); fd >= 0)
			::backtrace_symbols_fd(frames, count, fd);
#endif
	}

	if (contains_all(g_option.flags, crash_handler::init_option::flush_logs))
		logging::emergency_flush();

	if (g_option.on_crash) {
		try { g_option.on_crash(crash_info{ reason, sig }); }
		catch (...) {}
	}

	if (contains_all(g_option.flags, crash_handler::init_option::generate_coredump))
		reraise_default(sig);
	::_exit(128 + sig);
}

#endif

static void terminate_handler() noexcept {
	if (g_crashing.test_and_set(std::memory_order_acq_rel))
		std::abort();

	std::string detail;
	if (auto eptr = std::current_exception()) {
		try { std::rethrow_exception(eptr); }
		catch (const std::exception& e) { detail = e.what(); }
		catch (...) { detail = "unknown exception"; }
	}

	try {
		logging::emergency_write("\n=== CRASH: std::terminate");
		if (!detail.empty()) {
			logging::emergency_write(": ");
			logging::emergency_write(detail);
		}
		logging::emergency_write(" ===\n");

		if (contains_all(g_option.flags, crash_handler::init_option::print_stacktrace)) {
			auto trace = std::to_string(std::stacktrace::current());
			logging::emergency_write("Stacktrace:\n");
			logging::emergency_write(trace);
			logging::emergency_write("\n");
		}
	}
	catch (...) {}

	if (contains_all(g_option.flags, crash_handler::init_option::flush_logs)) {
		logging::flush();
		logging::emergency_flush();
	}

#if defined(_WIN32)
	if (contains_all(g_option.flags, crash_handler::init_option::generate_coredump))
		write_minidump(nullptr);
#endif

	if (g_option.on_crash) {
		try { g_option.on_crash(crash_info{ "std::terminate", 0 }); }
		catch (...) {}
	}

#if !defined(_WIN32)
	if (!contains_all(g_option.flags, crash_handler::init_option::generate_coredump))
		::_exit(128 + SIGABRT);
#endif
	std::abort();
}

}

void crash_handler::init(std::string_view program, init_option option) {
	g_program = std::string(program);
	g_option = std::move(option);

	if (contains_all(g_option.flags, init_option::catch_terminate))
		std::set_terminate(&terminate_handler);

#if defined(_WIN32)
	if (contains_all(g_option.flags, init_option::catch_signals))
		::SetUnhandledExceptionFilter(&seh_handler);
#else
	if (contains_all(g_option.flags, init_option::generate_coredump)) {
		rlimit rl{};
		if (::getrlimit(RLIMIT_CORE, &rl) == 0) {
			rl.rlim_cur = rl.rlim_max;
			(void)::setrlimit(RLIMIT_CORE, &rl);
		}
	}

	if (contains_all(g_option.flags, init_option::catch_signals)) {
		if (g_alt_stack.empty()) {
			size_t stack_size = static_cast<size_t>(SIGSTKSZ) < 65536 ? 65536 : static_cast<size_t>(SIGSTKSZ);
			g_alt_stack.resize(stack_size);
			stack_t ss{};
			ss.ss_sp = g_alt_stack.data();
			ss.ss_size = g_alt_stack.size();
			ss.ss_flags = 0;
			(void)::sigaltstack(&ss, nullptr);
		}

		struct sigaction sa{};
		sa.sa_handler = &signal_handler;
		sigemptyset(&sa.sa_mask);
		sa.sa_flags = SA_ONSTACK;

		constexpr int signals[] = { SIGSEGV, SIGABRT, SIGFPE, SIGILL, SIGBUS };
		for (int sig : signals)
			(void)::sigaction(sig, &sa, nullptr);
	}
#endif
}

}
