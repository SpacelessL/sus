#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace spaceless::platform {

#if defined(_WIN32)
using native_handle_t = void*;
inline constexpr native_handle_t invalid_handle = nullptr;
#else
using native_handle_t = int;
inline constexpr native_handle_t invalid_handle = -1;
#endif

struct temp_file {
	native_handle_t handle = invalid_handle;
	std::filesystem::path path;
};

struct crash_context {
	std::string_view reason;
	int code = 0;
	bool stack_overflow = false;
	bool needs_dump_file = false;
	const void* native_info = nullptr;
};

using crash_callback_t = void(*)(const crash_context&) noexcept;

[[nodiscard]] bool handle_valid(native_handle_t handle) noexcept;
[[nodiscard]] native_handle_t open_file_write(const std::filesystem::path& path) noexcept;
[[nodiscard]] native_handle_t open_file_read(const std::filesystem::path& path) noexcept;
[[nodiscard]] temp_file create_temp_file(std::string_view prefix = "sus_", std::string_view suffix = "");
void close_handle(native_handle_t handle) noexcept;

[[nodiscard]] bool write_all(native_handle_t handle, const char* data, size_t size) noexcept;
[[nodiscard]] intptr_t read_some(native_handle_t handle, char* dst, size_t size) noexcept;
void write_stderr(const char* data, size_t size) noexcept;
void sync_handle(native_handle_t handle) noexcept;

[[nodiscard]] bool is_stdout_tty() noexcept;
[[nodiscard]] int stdout_width() noexcept;
[[nodiscard]] std::optional<std::string> get_env(std::string_view name);
[[nodiscard]] uint64_t current_thread_id() noexcept;

[[nodiscard]] std::tm* gmtime_safe(const time_t* timer) noexcept;
[[nodiscard]] std::tm* localtime_safe(const time_t* timer) noexcept;

void enable_coredump() noexcept;
void install_crash_handler(crash_callback_t callback, bool generate_coredump) noexcept;
void write_crash_stacktrace(native_handle_t log_handle) noexcept;
void write_crash_dump(const std::filesystem::path& path, const void* native_info) noexcept;
[[noreturn]] void park_crashing_thread() noexcept;
[[noreturn]] void abort_process(bool allow_coredump) noexcept;

}
