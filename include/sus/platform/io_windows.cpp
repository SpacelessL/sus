#include "../platform.hpp"

#include <atomic>
#include <format>
#include <random>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace spaceless::platform {

bool handle_valid(native_handle_t handle) noexcept {
	return handle != nullptr && handle != INVALID_HANDLE_VALUE;
}

native_handle_t open_file_write(const std::filesystem::path& path) noexcept {
	HANDLE h = ::CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	return h == INVALID_HANDLE_VALUE ? invalid_handle : h;
}

native_handle_t open_file_read(const std::filesystem::path& path) noexcept {
	HANDLE h = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	return h == INVALID_HANDLE_VALUE ? invalid_handle : h;
}

temp_file create_temp_file(std::string_view prefix, std::string_view suffix) {
	std::error_code ec;
	auto dir = std::filesystem::temp_directory_path(ec);
	if (ec) return {};

	static std::atomic<uint64_t> counter = 0;
	std::random_device rd;
	uint32_t pid = static_cast<uint32_t>(::GetCurrentProcessId());

	for (int attempt = 0; attempt < 64; ++attempt) {
		uint64_t r = (static_cast<uint64_t>(rd()) << 32) ^ static_cast<uint64_t>(rd()) ^ counter.fetch_add(1, std::memory_order_relaxed);
		auto path = dir / std::format("{}{:08x}{:08x}{}", prefix, pid, static_cast<uint32_t>(r), suffix);
		HANDLE h = ::CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr);
		if (h != INVALID_HANDLE_VALUE)
			return { unique_handle(h), std::move(path) };
		if (::GetLastError() != ERROR_FILE_EXISTS)
			return {};
	}
	return {};
}

void close_handle(native_handle_t handle) noexcept {
	if (handle_valid(handle))
		::CloseHandle(handle);
}

bool write_all(native_handle_t handle, const char* data, size_t size) noexcept {
	if (!handle_valid(handle)) return false;
	while (size > 0) {
		DWORD chunk = size > 0x7FFFFFFF ? 0x7FFFFFFF : static_cast<DWORD>(size);
		DWORD written = 0;
		if (!::WriteFile(handle, data, chunk, &written, nullptr) || written == 0)
			return false;
		data += written;
		size -= written;
	}
	return true;
}

intptr_t read_some(native_handle_t handle, char* dst, size_t size) noexcept {
	if (!handle_valid(handle)) return -1;
	DWORD chunk = size > 0x7FFFFFFF ? 0x7FFFFFFF : static_cast<DWORD>(size);
	DWORD got = 0;
	if (!::ReadFile(handle, dst, chunk, &got, nullptr)) {
		if (::GetLastError() == ERROR_BROKEN_PIPE)
			return 0;
		return -1;
	}
	return static_cast<intptr_t>(got);
}

void write_stderr(const char* data, size_t size) noexcept {
	(void)write_all(::GetStdHandle(STD_ERROR_HANDLE), data, size);
}

void write_stdout(const char* data, size_t size) noexcept {
	(void)write_all(::GetStdHandle(STD_OUTPUT_HANDLE), data, size);
}

void sync_handle(native_handle_t handle) noexcept {
	if (handle_valid(handle))
		(void)::FlushFileBuffers(handle);
}

}
