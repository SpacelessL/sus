#pragma once

#include <atomic>
#include <chrono>
#include <thread>
#include <source_location>
#include <vector>
#include <string>
#include <string_view>
#include <format>
#include <memory>
#include <iterator>
#include <charconv>
#include <utility>
#include <cstdint>
#include <ctime>

#include "debug.hpp"
#include "../time/rate_limit.hpp"
#include "../core/scope_guard.hpp"
#include "../core/enum.hpp"
#include "../time/time.hpp"
#include "../io/any_stream.hpp"
#include "../io/console.hpp"

namespace spaceless {

struct log_record;

enum class log_level : uint8_t {
	debug = 1,
	info = 2,
	warning = 3,
	error = 4,
	critical = 5,
};

class logger {
public:
	virtual void log(const log_record& record) noexcept = 0;
	virtual void flush() noexcept {}
	virtual void emergency_flush() noexcept {}
	void set_level(log_level l) noexcept { level_.store(l, std::memory_order_relaxed); }
	[[nodiscard]] log_level level() const noexcept { return level_.load(std::memory_order_relaxed); }
	[[nodiscard]] bool should_log(log_level l) const noexcept { return l >= level(); }
	virtual ~logger() = default;
private:
	std::atomic<log_level> level_ = log_level::debug;
};

namespace detail {
inline constexpr log_level log_level_debug = log_level::debug;
inline constexpr log_level log_level_info = log_level::info;
inline constexpr log_level log_level_warning = log_level::warning;
inline constexpr log_level log_level_error = log_level::error;
inline constexpr log_level log_level_critical = log_level::critical;
inline constexpr log_level log_level_DEBUG = log_level::debug;
inline constexpr log_level log_level_INFO = log_level::info;
inline constexpr log_level log_level_WARNING = log_level::warning;
inline constexpr log_level log_level_ERROR = log_level::error;
inline constexpr log_level log_level_CRITICAL = log_level::critical;
}

struct log_record {
	log_level level = log_level::info;
	std::chrono::time_point<std::chrono::system_clock> time;
	std::thread::id thread_id;
	std::source_location source_location;
	std::string message;
};

class logging {
public:
	struct init_option {
		enum class [[=bit_flags]] flag : uint8_t {
			none = 0,
			use_default_console_logger = 1 << 0,
			use_default_file_logger = 1 << 1,
			all = use_default_console_logger | use_default_file_logger,
		};
		using enum flag;
		flag flags = all;
		log_level level = log_level::info;
	};
	static void init(std::string_view program, init_option option);
	static void set_level(log_level l) noexcept;
	static log_level level() noexcept;
	static void register_logger(std::unique_ptr<logger> lg);
	static void register_sync_logger(std::unique_ptr<logger> lg);
	static void log(log_record record) noexcept;
	static void flush() noexcept;
	static void ensure_worker_started();
	static void emergency_flush() noexcept;
	static void emergency_write(std::string_view message) noexcept;
};

class log_dispatcher {
public:
	struct proxy {
		proxy(std::source_location loc, log_level l, bool active = true) noexcept
			: loc(std::move(loc)), level(l), active(active) {}
		proxy(proxy&& rhs) noexcept
			: loc(std::move(rhs.loc)), level(rhs.level), active(std::exchange(rhs.active, false)), message(std::move(rhs.message)) {}
		proxy& operator = (proxy&&) = delete;
		~proxy() { if (active) dispatch_record(loc, level, std::move(message)); }

		std::source_location loc;
		log_level level;
		bool active;
		std::string message;

		template<typename ...Args>
		proxy&& operator () (std::format_string<decltype(detail::format_arg(std::declval<const Args&>()))...> fmt, Args&&... vars) {
			if (!active || logging::level() > level) return std::move(*this);
			std::format_to(std::back_inserter(message), fmt, detail::format_arg(vars)...);
			return std::move(*this);
		}

		proxy&& operator << (auto&& arg) {
			return operator () ("{}", arg);
		}
	};

	log_dispatcher(std::source_location source_location) noexcept
		: source_location_(std::move(source_location)) {}

	proxy get_proxy(log_level level) noexcept { return { source_location_, level, true }; }

	template<typename ...Args>
	void log(log_level level, std::format_string<decltype(detail::format_arg(std::declval<const Args&>()))...> fmt, Args&&... vars) {
		if (logging::level() > level) return;
		dispatch_record(source_location_, level, std::format(fmt, detail::format_arg(vars)...));
	}

private:
	static void dispatch_record(const std::source_location& loc, log_level level, std::string message) {
		if (logging::level() > level) return;
		log_record record;
		record.level = level;
		record.time = std::chrono::system_clock::now();
		record.thread_id = std::this_thread::get_id();
		record.source_location = loc;
		record.message = std::move(message);
		logging::log(std::move(record));
	}

	std::source_location source_location_;
};

#define SUS_DETAIL_LOG_ADD_DOT(...) .__VA_ARGS__

#ifndef SUS_LOG_LEVEL
#define SUS_LOG_LEVEL 1
#endif

#define SUS_DETAIL_LOG_IF_IMPL(lvl, cond, ...) \
for (bool sus_detail_log_ = !(uint8_t(lvl) < SUS_LOG_LEVEL || (lvl) < ::spaceless::logging::level() || !(cond) \
	__VA_OPT__(|| ![] noexcept { \
		static ::spaceless::time_rate_limited_counter<> log_guard; \
		return ::spaceless::rate_limit_guard(&log_guard); \
	}() FOR_EACH(SUS_DETAIL_LOG_ADD_DOT, __VA_ARGS__).tick())); sus_detail_log_; sus_detail_log_ = false) \
	::spaceless::log_dispatcher(std::source_location::current()).get_proxy(lvl)

#define LOG_IF(lvl, cond, ...) SUS_DETAIL_LOG_IF_IMPL(::spaceless::detail::log_level_##lvl, cond, __VA_ARGS__)
#define LOG(lvl, ...) SUS_DETAIL_LOG_IF_IMPL(::spaceless::detail::log_level_##lvl, true, __VA_ARGS__)

#ifdef SUS_DISABLE_DEBUG_MACROS
#define DLOG_IF(lvl, ...) for (; false; ) ::spaceless::log_dispatcher::proxy(std::source_location::current(), ::spaceless::log_level::critical, false)
#define DLOG(lvl, ...) for (; false; ) ::spaceless::log_dispatcher::proxy(std::source_location::current(), ::spaceless::log_level::critical, false)
#else
#define DLOG_IF(lvl, cond, ...) SUS_DETAIL_LOG_IF_IMPL(::spaceless::detail::log_level_##lvl, cond, __VA_ARGS__)
#define DLOG(lvl, ...) SUS_DETAIL_LOG_IF_IMPL(::spaceless::detail::log_level_##lvl, true, __VA_ARGS__)
#endif

namespace detail {

template<typename T>
std::conditional_t<std::is_lvalue_reference_v<T>, T, std::remove_cvref_t<T>>
dbg_log(const char* expr, T&& value, std::source_location loc = std::source_location::current()) {
	if (logging::level() <= log_level::debug)
		log_dispatcher(loc).get_proxy(log_level::debug)("{} = {}", expr, format_arg(value));
	return std::forward<T>(value);
}

}

#define DBG(expr) ::spaceless::detail::dbg_log(#expr, (expr))

}

template<>
struct std::formatter<spaceless::log_record> {
	bool color = false, line_break = true, source = true, message = true;
	template<class ParseContext>
	[[nodiscard]] constexpr auto parse(ParseContext& ctx) {
		auto it = ctx.begin();
		for (; it != ctx.end() && *it != '}'; ++it) {
			switch (*it) {
				case 'c': color = true; break;
				case 's': source = true; message = false; break;
				case 'm': source = false; message = true; break;
				case 'f': line_break = false; break;
				default: throw std::format_error("Invalid format specifier for log_record");
			}
		}
		return it;
	}
	template<class FmtContext>
	FmtContext::iterator format(const spaceless::log_record& record, FmtContext& ctx) const {
		std::string_view level;
		std::string_view color_begin, color_end = "\033[0m", loc_color_begin = "\033[90m";
		switch (record.level) {
			case spaceless::log_level::debug: level = "D"; color_begin = "\033[90m"; break;
			case spaceless::log_level::info: level = "I"; color_begin = "\033[97m" ; break;
			case spaceless::log_level::warning: level = "W"; color_begin = "\033[93m"; break;
			case spaceless::log_level::error: level = "E"; color_begin = "\033[31;100m"; break;
			case spaceless::log_level::critical: level = "C"; color_begin = "\033[97;41m"; break;
			default: level = "U";
		}
		if (!color) color_begin = loc_color_begin = color_end = "";
		const auto& loc = record.source_location;

		auto out = ctx.out();

		auto write_sv = [&](std::string_view s) { for (char c : s) *out++ = c; };
		auto write_ch = [&](char c) { *out++ = c; };
		auto write_int = [&](auto v) {
			char buf[32];
			auto [p, ec] = std::to_chars(std::begin(buf), std::end(buf), v);
			if (ec == std::errc{}) write_sv({buf, static_cast<size_t>(p - buf)});
		};
		auto get_filename = [](std::string_view path) {
			size_t i = path.find_last_of("/\\");
			return i == std::string_view::npos ? path : path.substr(i + 1);
		};

		auto get_scope = [&](std::string_view begin, std::string_view end) {
			write_sv(begin);
			return spaceless::scope_guard(write_sv, std::move(end));
		};

		if (source) {
			std::string_view file = get_filename(std::string_view(loc.file_name()));

			{
				auto bracket_scope = get_scope("[", "]");
				ANON(scope) = get_scope(loc_color_begin, color_end);
				{
					ANON(scope) = get_scope("`", "`");
					write_sv(loc.function_name());
				}

				if (line_break) write_ch('\n'); else write_ch(' ');

				{
					ANON(scope) = get_scope(color_begin, color_end);
					write_sv(level);
				}

				{
					ANON(scope) = get_scope(loc_color_begin, color_end);
					out = std::format_to(out, "{}", record.thread_id);
					write_ch(' ');

					{
						char buffer[256];

						using namespace std::chrono;
						auto tp_sec = floor<seconds>(record.time);
						auto in_time_t = system_clock::to_time_t(tp_sec);
						auto ms = static_cast<int>(duration_cast<milliseconds>(record.time - tp_sec).count());

						auto local = ::spaceless::localtime_safe(&in_time_t);

						if (local && std::strftime(buffer, sizeof(buffer), ":%F %T", local))
							write_sv(buffer);

						write_ch('.');
						out = std::format_to(out, "{:03}", ms);

						if (local && std::strftime(buffer, sizeof(buffer), " %z", local))
							write_sv(buffer);
					}
					write_ch(' ');

					write_sv(file);

					{
						ANON(scope) = get_scope("(", ")");
						write_int(loc.line()); write_ch(':'); write_int(loc.column());
					}
				}
			}

			if (message) write_sv(": ");
		}

		if (message) {
			ANON(scope) = get_scope(color_begin, color_end);
			write_sv(record.message);
		}

		return out;
	}
};

namespace spaceless {

namespace detail {
void publish_emergency_handle(io::native_handle_t& tracked, io::native_handle_t current) noexcept;
void unpublish_emergency_handle(io::native_handle_t& tracked) noexcept;
}

template<typename Pred>
struct log_filter_adaptor {
	Pred pred;
};

template<typename Pred>
[[nodiscard]] auto log_filter(Pred pred) {
	return log_filter_adaptor<Pred>{ std::move(pred) };
}

[[nodiscard]] inline auto log_level_filter(log_level min_level) {
	return log_filter([min_level](const log_record& r) noexcept { return r.level >= min_level; });
}

template<typename Fmt>
struct log_format_adaptor {
	Fmt fmt;
};

template<typename Fmt>
[[nodiscard]] auto log_format(Fmt fmt) {
	return log_format_adaptor<Fmt>{ std::move(fmt) };
}

[[nodiscard]] inline auto log_format_plain() {
	return log_format([](const log_record& r, std::string& out) { std::format_to(std::back_inserter(out), "{}\n", r); });
}

[[nodiscard]] inline auto log_format_color() {
	return log_format([](const log_record& r, std::string& out) { std::format_to(std::back_inserter(out), "{:c}\n", r); });
}

[[nodiscard]] inline auto log_format_single_line() {
	return log_format([](const log_record& r, std::string& out) {
		if (r.message.find('\033') == std::string::npos)
			std::format_to(std::back_inserter(out), "{:f}\n", r);
		else {
			log_record clean = r;
			clean.message = console::strip_ansi(r.message);
			std::format_to(std::back_inserter(out), "{:f}\n", clean);
		}
	});
}

template<typename Filter, typename Formatter>
class writer_logger : public logger {
public:
	writer_logger(Filter filter, Formatter formatter, io::any_writer writer)
		: filter_(std::move(filter)), formatter_(std::move(formatter)), writer_(std::move(writer)) {
		buf_.reserve(4096);
		detail::publish_emergency_handle(last_handle_, writer_.native_handle());
	}

	~writer_logger() override {
		try { (void)writer_.finish(); }
		catch (...) {}
		detail::unpublish_emergency_handle(last_handle_);
	}

	void log(const log_record& record) noexcept override {
		try {
			if (!filter_(record)) return;
			buf_.clear();
			if constexpr (std::invocable<Formatter&, const log_record&, std::string&>)
				formatter_(record, buf_);
			else
				buf_ = formatter_(record);
			auto r = writer_.write(io::as_bytes(buf_));
			detail::publish_emergency_handle(last_handle_, writer_.native_handle());
			if (!r)
				io::raw_write_stderr(record.message.data(), record.message.size());
		}
		catch (...) {
			io::raw_write_stderr(record.message.data(), record.message.size());
		}
	}

	void flush() noexcept override {
		try { (void)writer_.flush(); }
		catch (...) {}
		detail::publish_emergency_handle(last_handle_, writer_.native_handle());
	}

	void emergency_flush() noexcept override {
		writer_.emergency_flush();
	}

private:
	Filter filter_;
	Formatter formatter_;
	io::any_writer writer_;
	std::string buf_;
	io::native_handle_t last_handle_ = io::invalid_handle;
};

template<typename Filter, typename Formatter, typename Adaptor>
struct log_pipeline {
	Filter filter;
	Formatter formatter;
	Adaptor adaptor;

	template<typename Pred>
	[[nodiscard]] auto operator | (log_filter_adaptor<Pred> stage) && {
		auto next_filter = [prev = std::move(filter), cur = std::move(stage.pred)](const log_record& r) {
			return prev(r) && cur(r);
		};
		return log_pipeline<decltype(next_filter), Formatter, Adaptor>{
			std::move(next_filter), std::move(formatter), std::move(adaptor)
		};
	}

	template<typename Fmt>
	[[nodiscard]] auto operator | (log_format_adaptor<Fmt> stage) && {
		return log_pipeline<Filter, Fmt, Adaptor>{
			std::move(filter), std::move(stage.fmt), std::move(adaptor)
		};
	}

	template<typename Fn>
	[[nodiscard]] auto operator | (io::adaptor<Fn> next) && {
		auto composed = std::move(adaptor) | std::move(next);
		return log_pipeline<Filter, Formatter, decltype(composed)>{
			std::move(filter), std::move(formatter), std::move(composed)
		};
	}

	template<io::ByteWriter Writer>
	[[nodiscard]] std::unique_ptr<logger> operator | (Writer&& writer) && {
		auto&& composed = std::move(adaptor)(std::forward<Writer>(writer));
		io::any_writer erased = [&]() -> io::any_writer {
			if constexpr (std::is_lvalue_reference_v<decltype(composed)>)
				return io::writer_ref(composed);
			else
				return std::move(composed);
		}();
		return std::make_unique<writer_logger<Filter, Formatter>>(
			std::move(filter), std::move(formatter), std::move(erased));
	}

	template<typename NextTransform>
	requires (!io::ByteWriter<NextTransform>)
	[[nodiscard]] auto operator | (NextTransform next) && {
		auto composed = std::move(adaptor) | io::make_adaptor(std::move(next));
		return log_pipeline<Filter, Formatter, decltype(composed)>{
			std::move(filter), std::move(formatter), std::move(composed)
		};
	}
};

[[nodiscard]] inline auto log_sink() {
	auto default_filter = [](const log_record&) noexcept { return true; };
	auto default_formatter = log_format_single_line().fmt;
	auto id = io::identity_adaptor();
	return log_pipeline<decltype(default_filter), decltype(default_formatter), decltype(id)>{
		std::move(default_filter), std::move(default_formatter), std::move(id)
	};
}

}
