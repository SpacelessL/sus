#include "../platform.hpp"

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <vector>
#include <sys/resource.h>
#include <unistd.h>
#if defined(__GLIBC__) || defined(__APPLE__)
#include <execinfo.h>
#endif

namespace spaceless::platform {

namespace {

static std::vector<char> g_alt_stack;
static std::atomic<crash_callback_t> g_callback = nullptr;
static std::atomic<bool> g_generate_coredump = true;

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

[[noreturn]] static void reraise_default(int sig) noexcept {
	std::signal(sig, SIG_DFL);
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, sig);
	(void)::sigprocmask(SIG_UNBLOCK, &set, nullptr);
	::raise(sig);
	::_exit(128 + sig);
}

static void signal_handler(int sig) noexcept {
	if (auto cb = g_callback.load(std::memory_order_acquire))
		cb(crash_context{ signal_name(sig), sig, false, false, nullptr });

	if (g_generate_coredump.load(std::memory_order_acquire))
		reraise_default(sig);
	::_exit(128 + sig);
}

}

void enable_coredump() noexcept {
	rlimit rl{};
	if (::getrlimit(RLIMIT_CORE, &rl) == 0) {
		rl.rlim_cur = rl.rlim_max;
		(void)::setrlimit(RLIMIT_CORE, &rl);
	}
}

void install_crash_handler(crash_callback_t callback, bool generate_coredump) noexcept {
	g_callback.store(callback, std::memory_order_release);
	g_generate_coredump.store(generate_coredump, std::memory_order_release);

	try {
		if (g_alt_stack.empty()) {
			size_t stack_size = static_cast<size_t>(SIGSTKSZ) < 65536 ? 65536 : static_cast<size_t>(SIGSTKSZ);
			g_alt_stack.resize(stack_size);
			stack_t ss{};
			ss.ss_sp = g_alt_stack.data();
			ss.ss_size = g_alt_stack.size();
			ss.ss_flags = 0;
			(void)::sigaltstack(&ss, nullptr);
		}
	}
	catch (...) {}

	struct sigaction sa{};
	sa.sa_handler = &signal_handler;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = SA_ONSTACK;

	constexpr int signals[] = { SIGSEGV, SIGABRT, SIGFPE, SIGILL, SIGBUS };
	for (int sig : signals)
		(void)::sigaction(sig, &sa, nullptr);
}

void write_crash_stacktrace(native_handle_t log_handle) noexcept {
#if defined(__GLIBC__) || defined(__APPLE__)
	void* frames[64];
	int count = ::backtrace(frames, 64);
	::backtrace_symbols_fd(frames, count, STDERR_FILENO);
	if (handle_valid(log_handle))
		::backtrace_symbols_fd(frames, count, log_handle);
#else
	(void)log_handle;
#endif
}

void write_crash_dump(const std::filesystem::path&, const void*) noexcept {}

[[noreturn]] void abort_process(bool allow_coredump) noexcept {
	if (allow_coredump)
		std::abort();
	::_exit(128 + SIGABRT);
}

}
