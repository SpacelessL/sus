#include "../platform.hpp"

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <stacktrace>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>

namespace spaceless::platform {

namespace {

static std::atomic<crash_callback_t> g_callback = nullptr;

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

struct dump_request {
	const std::filesystem::path* path;
	EXCEPTION_POINTERS* ep;
	DWORD tid;
};

static DWORD WINAPI write_minidump_worker(LPVOID param) noexcept {
	auto* req = static_cast<dump_request*>(param);
	HANDLE file = ::CreateFileW(req->path->c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) return 0;

	MINIDUMP_EXCEPTION_INFORMATION mei{};
	mei.ThreadId = req->tid;
	mei.ExceptionPointers = req->ep;
	mei.ClientPointers = FALSE;
	(void)::MiniDumpWriteDump(::GetCurrentProcess(), ::GetCurrentProcessId(), file, MiniDumpNormal, req->ep ? &mei : nullptr, nullptr, nullptr);
	::CloseHandle(file);
	return 0;
}

static LONG WINAPI seh_handler(EXCEPTION_POINTERS* ep) noexcept {
	if (auto cb = g_callback.load(std::memory_order_acquire)) {
		DWORD code = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionCode : 0;
		cb(crash_context{
			exception_name(code),
			static_cast<int>(code),
			code == EXCEPTION_STACK_OVERFLOW,
			true,
			ep,
		});
	}
	return EXCEPTION_EXECUTE_HANDLER;
}

static void abort_signal_handler(int sig) noexcept {
	if (auto cb = g_callback.load(std::memory_order_acquire))
		cb(crash_context{ "SIGABRT", sig, false, true, nullptr });
	::_exit(3);
}

}

void enable_coredump() noexcept {}

void install_crash_handler(crash_callback_t callback, bool) noexcept {
	g_callback.store(callback, std::memory_order_release);
	ULONG guarantee = 32768;
	(void)::SetThreadStackGuarantee(&guarantee);
	::SetUnhandledExceptionFilter(&seh_handler);
	std::signal(SIGABRT, &abort_signal_handler);
}

void write_crash_stacktrace(native_handle_t log_handle) noexcept {
	try {
		auto trace = std::to_string(std::stacktrace::current());
		write_stderr(trace.data(), trace.size());
		write_stderr("\n", 1);
		if (handle_valid(log_handle)) {
			(void)write_all(log_handle, trace.data(), trace.size());
			(void)write_all(log_handle, "\n", 1);
		}
	}
	catch (...) {}
}

void write_crash_dump(const std::filesystem::path& path, const void* native_info) noexcept {
	try {
		dump_request req{
			&path,
			const_cast<EXCEPTION_POINTERS*>(static_cast<const EXCEPTION_POINTERS*>(native_info)),
			::GetCurrentThreadId(),
		};
		HANDLE worker = ::CreateThread(nullptr, 0, &write_minidump_worker, &req, 0, nullptr);
		if (worker) {
			::WaitForSingleObject(worker, 5000);
			::CloseHandle(worker);
		}
		else
			(void)write_minidump_worker(&req);
	}
	catch (...) {}
}

[[noreturn]] void park_crashing_thread() noexcept {
	for (;;)
		::Sleep(INFINITE);
}

[[noreturn]] void abort_process(bool allow_coredump) noexcept {
	if (allow_coredump)
		std::abort();
	::_exit(3);
}

}
