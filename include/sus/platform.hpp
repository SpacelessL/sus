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

[[nodiscard]] bool handle_valid(native_handle_t handle) noexcept;
[[nodiscard]] native_handle_t open_file_write(const std::filesystem::path& path) noexcept;
[[nodiscard]] native_handle_t open_file_read(const std::filesystem::path& path) noexcept;
void close_handle(native_handle_t handle) noexcept;

[[nodiscard]] bool write_all(native_handle_t handle, const char* data, size_t size) noexcept;
[[nodiscard]] intptr_t read_some(native_handle_t handle, char* dst, size_t size) noexcept;
void write_stderr(const char* data, size_t size) noexcept;
void sync_handle(native_handle_t handle) noexcept;

[[nodiscard]] bool is_stdout_tty() noexcept;
[[nodiscard]] int stdout_width() noexcept;
[[nodiscard]] std::optional<std::string> get_env(std::string_view name);

[[nodiscard]] std::tm* gmtime_safe(const time_t* timer) noexcept;
[[nodiscard]] std::tm* localtime_safe(const time_t* timer) noexcept;

}
