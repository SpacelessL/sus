#include "../platform.hpp"

#include <atomic>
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

}

void enable_coredump() noexcept {}

void install_crash_handler(crash_callback_t callback, bool) noexcept {
	g_callback.store(callback, std::memory_order_release);
	::SetUnhandledExceptionFilter(&seh_handler);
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
		HANDLE file = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file == INVALID_HANDLE_VALUE) return;

		auto* ep = const_cast<EXCEPTION_POINTERS*>(static_cast<const EXCEPTION_POINTERS*>(native_info));
		MINIDUMP_EXCEPTION_INFORMATION mei{};
		mei.ThreadId = ::GetCurrentThreadId();
		mei.ExceptionPointers = ep;
		mei.ClientPointers = FALSE;
		(void)::MiniDumpWriteDump(::GetCurrentProcess(), ::GetCurrentProcessId(), file, MiniDumpNormal, ep ? &mei : nullptr, nullptr, nullptr);
		::CloseHandle(file);
	}
	catch (...) {}
}

[[noreturn]] void abort_process(bool allow_coredump) noexcept {
	if (allow_coredump)
		std::abort();
	::_exit(3);
}

}
