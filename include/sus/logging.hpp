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
#include "rate_limit.hpp"
#include "scope_guard.hpp"
#include "enum.hpp"
#include "time.hpp"
#include "io.hpp"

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
		enum class flag : uint8_t {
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
	static void emergency_flush() noexcept;
	static void emergency_write(std::string_view message) noexcept;
};

template<>
struct is_bit_flags<logging::init_option::flag> : std::true_type {};

class log_dispatcher {
public:
	struct proxy {
		proxy(log_dispatcher* d, log_level l) noexcept : dispatcher(d), level(l) {}
		proxy(proxy&& rhs) noexcept
			: dispatcher(std::exchange(rhs.dispatcher, nullptr)), level(rhs.level), message(std::move(rhs.message)) {}
		proxy& operator = (proxy&&) = delete;
		~proxy() { if (dispatcher) dispatcher->dispatch(level, std::move(message)); }

		log_dispatcher* dispatcher;
		log_level level;
		std::string message;

		template<typename ...Args>
		proxy&& operator () (std::format_string<decltype(detail::format_arg(std::declval<const Args&>()))...> fmt, Args&&... vars) {
			if (!dispatcher || logging::level() > level) return std::move(*this);
			std::format_to(std::back_inserter(message), fmt, detail::format_arg(vars)...);
			return std::move(*this);
		}

		proxy&& operator << (auto&& arg) {
			return operator () ("{}", arg);
		}
	};

	log_dispatcher(std::source_location source_location) noexcept
		: source_location_(std::move(source_location)) {}

	proxy get_proxy(log_level level) noexcept { return { this, level }; }

	template<typename ...Args>
	void log(log_level level, std::format_string<decltype(detail::format_arg(std::declval<const Args&>()))...> fmt, Args&&... vars) {
		if (logging::level() > level) return;
		dispatch(level, std::format(fmt, detail::format_arg(vars)...));
	}

private:
	void dispatch(log_level level, std::string message) {
		if (logging::level() > level) return;
		log_record record;
		record.level = level;
		record.time = std::chrono::system_clock::now();
		record.thread_id = std::this_thread::get_id();
		record.source_location = source_location_;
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
	|| ![] noexcept { \
		static ::spaceless::time_rate_limited_counter<> log_guard; \
		return ::spaceless::rate_limit_guard(&log_guard); \
	}() FOR_EACH(SUS_DETAIL_LOG_ADD_DOT, __VA_ARGS__).tick()); sus_detail_log_; sus_detail_log_ = false) \
	::spaceless::log_dispatcher(std::source_location::current()).get_proxy(lvl)

#define LOG_IF(lvl, cond, ...) SUS_DETAIL_LOG_IF_IMPL(::spaceless::detail::log_level_##lvl, cond, __VA_ARGS__)
#define LOG(lvl, ...) SUS_DETAIL_LOG_IF_IMPL(::spaceless::detail::log_level_##lvl, true, __VA_ARGS__)

#ifdef SUS_DISABLE_DEBUG_MACROS
#define DLOG_IF(lvl, ...) for (; false; ) ::spaceless::log_dispatcher::proxy(nullptr, ::spaceless::log_level::critical)
#define DLOG(lvl, ...) for (; false; ) ::spaceless::log_dispatcher::proxy(nullptr, ::spaceless::log_level::critical)
#else
#define DLOG_IF(lvl, cond, ...) SUS_DETAIL_LOG_IF_IMPL(::spaceless::detail::log_level_##lvl, cond, __VA_ARGS__)
#define DLOG(lvl, ...) SUS_DETAIL_LOG_IF_IMPL(::spaceless::detail::log_level_##lvl, true, __VA_ARGS__)
#endif

namespace detail {

template<typename T>
decltype(auto) dbg_log(const char* expr, T&& value, std::source_location loc = std::source_location::current()) {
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

template<typename Pred>
struct log_filter_stage {
	Pred pred;
};

template<typename Pred>
[[nodiscard]] auto log_filter(Pred pred) {
	return log_filter_stage<Pred>{ std::move(pred) };
}

[[nodiscard]] inline auto log_level_filter(log_level min_level) {
	return log_filter([min_level](const log_record& r) noexcept { return r.level >= min_level; });
}

template<typename Fmt>
struct log_format_stage {
	Fmt fmt;
};

template<typename Fmt>
[[nodiscard]] auto log_format(Fmt fmt) {
	return log_format_stage<Fmt>{ std::move(fmt) };
}

[[nodiscard]] inline auto log_format_plain() {
	return log_format([](const log_record& r) { return std::format("{}\n", r); });
}

[[nodiscard]] inline auto log_format_color() {
	return log_format([](const log_record& r) { return std::format("{:c}\n", r); });
}

[[nodiscard]] inline auto log_format_single_line() {
	return log_format([](const log_record& r) { return std::format("{:f}\n", r); });
}

template<typename Filter, typename Formatter, typename Writer>
class pipeline_logger : public logger {
public:
	pipeline_logger(Filter filter, Formatter formatter, Writer&& writer)
		: filter_(std::move(filter)), formatter_(std::move(formatter)), writer_(std::forward<Writer>(writer)) {}

	~pipeline_logger() override {
		(void)writer_.finish();
	}

	void log(const log_record& record) noexcept override {
		try {
			if (!filter_(record)) return;
			auto s = formatter_(record);
			if (auto r = writer_.write(io::as_bytes(s)); !r)
				io::raw_write_stderr(record.message.data(), record.message.size());
		}
		catch (...) {
			io::raw_write_stderr(record.message.data(), record.message.size());
		}
	}

	void flush() noexcept override {
		(void)writer_.flush();
	}

private:
	Filter filter_;
	Formatter formatter_;
	Writer writer_;
};

template<typename Filter, typename Formatter, typename Transform>
struct log_pipeline {
	Filter filter;
	Formatter formatter;
	Transform transform;

	template<typename Pred>
	[[nodiscard]] auto operator | (log_filter_stage<Pred> stage) && {
		auto next_filter = [prev = std::move(filter), cur = std::move(stage.pred)](const log_record& r) {
			return prev(r) && cur(r);
		};
		return log_pipeline<decltype(next_filter), Formatter, Transform>{
			std::move(next_filter), std::move(formatter), std::move(transform)
		};
	}

	template<typename Fmt>
	[[nodiscard]] auto operator | (log_format_stage<Fmt> stage) && {
		return log_pipeline<Filter, Fmt, Transform>{
			std::move(filter), std::move(stage.fmt), std::move(transform)
		};
	}

	template<io::ByteWriter Writer>
	[[nodiscard]] std::unique_ptr<logger> operator | (Writer&& writer) && {
		auto&& composed = std::move(transform)(std::forward<Writer>(writer));
		using StoredWriter = std::conditional_t<std::is_lvalue_reference_v<decltype(composed)>, decltype(composed), std::remove_reference_t<decltype(composed)>>;
		return std::make_unique<pipeline_logger<Filter, Formatter, StoredWriter>>(
			std::move(filter), std::move(formatter), std::forward<decltype(composed)>(composed));
	}

	template<typename NextTransform>
	requires (!io::ByteWriter<NextTransform>)
	[[nodiscard]] auto operator | (NextTransform next) && {
		auto composed = [prev = std::move(transform), cur = std::move(next)](auto&& w) mutable {
			return std::move(prev)(std::move(cur)(std::forward<decltype(w)>(w)));
		};
		return log_pipeline<Filter, Formatter, decltype(composed)>{
			std::move(filter), std::move(formatter), std::move(composed)
		};
	}
};

[[nodiscard]] inline auto log_sink() {
	auto default_filter = [](const log_record&) noexcept { return true; };
	auto default_formatter = [](const log_record& r) { return std::format("{:f}\n", r); };
	auto identity = [](auto&& w) -> decltype(auto) { return std::forward<decltype(w)>(w); };
	return log_pipeline<decltype(default_filter), decltype(default_formatter), decltype(identity)>{
		std::move(default_filter), std::move(default_formatter), std::move(identity)
	};
}

}
