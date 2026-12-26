#include "crash_handler.hpp"

#include <csignal>
#include <vector>
#include <unistd.h>
#include <sys/resource.h>
#if defined(__GLIBC__) || defined(__APPLE__)
#include <execinfo.h>
#endif

#include "logging.hpp"
#include "platform.hpp"

namespace spaceless {

namespace detail {
crash_handler::init_option& crash_handler_option() noexcept;
bool crash_handler_begin_crash() noexcept;
platform::native_handle_t emergency_file_handle() noexcept;
}

namespace {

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
	const auto& opt = detail::crash_handler_option();
	if (!detail::crash_handler_begin_crash()) {
		if (contains_all(opt.flags, crash_handler::init_option::generate_coredump))
			reraise_default(sig);
		::_exit(128 + sig);
	}

	std::string_view reason = signal_name(sig);
	logging::emergency_write("\n=== CRASH: ");
	logging::emergency_write(reason);
	logging::emergency_write(" ===\n");

	if (contains_all(opt.flags, crash_handler::init_option::print_stacktrace)) {
#if defined(__GLIBC__) || defined(__APPLE__)
		logging::emergency_write("Stacktrace:\n");
		void* frames[64];
		int count = ::backtrace(frames, 64);
		::backtrace_symbols_fd(frames, count, STDERR_FILENO);
		if (int fd = detail::emergency_file_handle(); fd >= 0)
			::backtrace_symbols_fd(frames, count, fd);
#endif
	}

	if (contains_all(opt.flags, crash_handler::init_option::flush_logs))
		logging::emergency_flush();

	if (opt.on_crash) {
		try { opt.on_crash(crash_info{ reason, sig }); }
		catch (...) {}
	}

	if (contains_all(opt.flags, crash_handler::init_option::generate_coredump))
		reraise_default(sig);
	::_exit(128 + sig);
}

}

namespace detail {

void crash_handler_init_platform() {
	const auto& opt = crash_handler_option();
	if (contains_all(opt.flags, crash_handler::init_option::generate_coredump)) {
		rlimit rl{};
		if (::getrlimit(RLIMIT_CORE, &rl) == 0) {
			rl.rlim_cur = rl.rlim_max;
			(void)::setrlimit(RLIMIT_CORE, &rl);
		}
	}

	if (contains_all(opt.flags, crash_handler::init_option::catch_signals)) {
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
}

void crash_handler_on_terminate_platform() noexcept {
	if (!contains_all(crash_handler_option().flags, crash_handler::init_option::generate_coredump))
		::_exit(128 + SIGABRT);
}

}

}
