#pragma once

#include <atomic>
#include <chrono>
#include <exception>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <source_location>
#include <string>
#include <utility>
#include <vector>

#include "console.hpp"
#include "logging.hpp"
#include "stop_watch.hpp"
#include "time.hpp"

namespace spaceless {

class progress_ptr;

enum class progress_state : uint8_t {
	running,
	paused,
	finished,
	failed,
	cancelled,
};

enum class progress_unit : uint8_t {
	count,
	bytes,
	custom,
};

struct progress_snapshot {
	std::string prefix;
	std::string text;
	double min = 0.0;
	double max = 1.0;
	double value = 0.0;
	double fraction = 0.0;
	double speed = 0.0;
	double elapsed_sec = 0.0;
	double eta_sec = 0.0;
	progress_state state = progress_state::running;
	bool indeterminate = false;
	progress_unit unit = progress_unit::count;
	std::string unit_name;
	std::vector<progress_snapshot> children;
};

struct progress_theme {
	int bar_width = 28;
	console::style prefix_style = console::style{}.fg(console::color::cyan).bold();
	console::style filled_style = console::style{}.fg(console::color::bright_green);
	console::style empty_style = console::style{}.fg(console::color::bright_black);
	console::style percent_style = console::style{}.bold();
	console::style meta_style = console::style{}.dim();
};

using progress_renderer = std::function<void(const progress_snapshot& snap, int width, size_t tick, std::vector<std::string>& out)>;

struct progress_option {
	progress_unit unit = progress_unit::count;
	std::string unit_name = {};
	double log_interval = 3.0;
	log_level level = log_level::info;
	bool indeterminate = false;
	bool show_children = true;
	bool log_on_finish = true;
	progress_theme theme = {};
	progress_renderer renderer = {};
};

[[nodiscard]] std::string format_progress_line(const progress_snapshot& snap, const progress_theme& theme = {}, int width = 0, size_t tick = 0, bool use_color = false, bool use_unicode = true);
[[nodiscard]] std::string format_progress_summary(const progress_snapshot& snap);
void render_progress_snapshot(const progress_snapshot& snap, const progress_theme& theme, int width, size_t tick, bool show_children, std::vector<std::string>& out);

class progress_bar : public std::enable_shared_from_this<progress_bar> {
public:
	static constexpr double kDefaultUpdateInterval = 3.0;

	template<typename Duration>
	progress_bar(const Duration& update_interval) requires(!std::convertible_to<Duration, double>)
		: progress_bar(std::chrono::duration_cast<std::chrono::duration<double>>(update_interval).count()) {}
	progress_bar(double update_interval = kDefaultUpdateInterval) : timer_(true), interval_(update_interval) { set_range(1); }

	[[nodiscard]] virtual bool cancelled() const { return state_.load(std::memory_order_acquire) == progress_state::cancelled; }
	[[nodiscard]] virtual progress_state state() const noexcept { return state_.load(std::memory_order_acquire); }
	[[nodiscard]] bool done() const noexcept {
		auto s = state();
		return s == progress_state::finished || s == progress_state::failed || s == progress_state::cancelled;
	}

	virtual void cancel();
	virtual void finish(std::string message = {});
	virtual void fail(std::string message = {});

	virtual void pause();
	virtual void resume();
	[[nodiscard]] bool paused() const noexcept { return state_.load(std::memory_order_acquire) == progress_state::paused; }

	void set_range(double max) { set_range(0, max); }
	virtual void set_range(double min, double max);
	[[nodiscard]] virtual std::pair<double, double> range() const { return { min(), max() }; }
	[[nodiscard]] virtual double min() const { return min_.load(std::memory_order_acquire); }
	[[nodiscard]] virtual double max() const { return max_.load(std::memory_order_acquire); }

	virtual void add(double x);
	virtual void set(double x);
	[[nodiscard]] virtual double value() const { return value_.load(std::memory_order_acquire); }
	[[nodiscard]] double fraction() const noexcept;

	virtual void on_update(double v, const time_rate_limited_counter<>::result& res);

	[[nodiscard]] double speed() const noexcept { return speed_.load(std::memory_order_acquire); }
	[[nodiscard]] stop_watch<>::duration elapsed() const noexcept;
	[[nodiscard]] std::optional<std::chrono::duration<double>> eta() const noexcept;

	void set_indeterminate(bool v) noexcept { indeterminate_.store(v, std::memory_order_release); }
	[[nodiscard]] bool indeterminate() const noexcept { return indeterminate_.load(std::memory_order_acquire); }

	void set_unit(progress_unit unit, std::string unit_name = {});
	[[nodiscard]] progress_unit unit() const noexcept { return unit_.load(std::memory_order_acquire); }
	[[nodiscard]] std::string unit_name() const;

	virtual void set_prefix(std::string prefix);
	[[nodiscard]] virtual std::string prefix() const;

	virtual void set_text(std::string text);
	[[nodiscard]] virtual std::string text() const;

	[[nodiscard]] virtual progress_snapshot snapshot() const;
	[[nodiscard]] progress_ptr sub(double weight, std::string prefix = {}, bool visible = true);

	virtual ~progress_bar() = default;

protected:
	virtual void on_state_change(progress_state) {}
	double exchange_value(double x);
	void sample_speed(double v, int64_t cur_ns, bool force) const noexcept;
	void transition_terminal(progress_state target, std::string message);

private:
	void try_update(double v);

	std::atomic<progress_state> state_ = progress_state::running;
	std::atomic_bool indeterminate_ = false;
	std::atomic<progress_unit> unit_ = progress_unit::count;
	std::atomic<double> min_ = 0.0, max_ = 1.0;
	std::atomic<double> value_ = 0.0;
	stop_watch<> timer_;
	mutable std::mutex meta_mutex_;
	std::string prefix_;
	std::string name_;
	std::string unit_name_;
	stop_watch<>::duration paused_total_{ 0 };
	std::optional<stop_watch<>::clock::time_point> pause_start_;
	std::optional<stop_watch<>::duration> final_elapsed_;
	std::vector<std::weak_ptr<progress_bar>> children_;

	mutable std::atomic<double> last_value_ = 0.0, speed_ = 0.0;
	mutable std::atomic<int64_t> last_sample_ns_ = 0;
	time_rate_limited_counter<> counter_;
	const double interval_;
};

class logging_progress_bar : public progress_bar {
public:
	[[nodiscard]] static progress_ptr create(std::string text = "progress", double interval = kDefaultUpdateInterval, log_level level = log_level::info
		, std::source_location loc = std::source_location::current());

	logging_progress_bar(std::string text, double interval, log_level level, std::source_location loc)
		: progress_bar(interval), loc_(std::move(loc)), level_(level) { progress_bar::set_text(std::move(text)); }

	virtual void on_update(double v, const time_rate_limited_counter<>::result& res) override;

private:
	std::source_location loc_;
	log_level level_;
};

class progress_ptr {
public:
	progress_ptr() : p_(std::make_shared<progress_bar>()) {}
	progress_ptr(std::nullopt_t) : progress_ptr() {}
	progress_ptr(std::shared_ptr<progress_bar> p) : p_(std::move(p)) {}
	progress_ptr(const progress_ptr&) = default;
	progress_ptr(progress_ptr&&) noexcept = default;
	progress_ptr& operator = (const progress_ptr&) = default;
	progress_ptr& operator = (progress_ptr&&) noexcept = default;

	const progress_bar* operator -> () const noexcept { return p_.get(); }
	progress_bar* operator -> () noexcept { return p_.get(); }
	const progress_bar& operator * () const noexcept { return *p_; }
	progress_bar& operator * () noexcept { return *p_; }
	[[nodiscard]] const std::shared_ptr<progress_bar>& shared() const noexcept { return p_; }
	[[nodiscard]] explicit operator bool () const noexcept { return static_cast<bool>(p_); }

private:
	std::shared_ptr<progress_bar> p_;
};

[[nodiscard]] progress_ptr make_progress(std::string prefix, double total, progress_option opt = {}
	, std::source_location loc = std::source_location::current());
[[nodiscard]] progress_ptr make_spinner(std::string prefix, progress_option opt = {}
	, std::source_location loc = std::source_location::current());

class progress_group {
public:
	explicit progress_group(progress_option defaults = {});
	~progress_group();

	progress_group(const progress_group&) = delete;
	progress_group& operator = (const progress_group&) = delete;

	[[nodiscard]] progress_ptr add(std::string prefix, double total, std::source_location loc = std::source_location::current());
	[[nodiscard]] progress_ptr add(std::string prefix, double total, progress_option opt, std::source_location loc = std::source_location::current());
	[[nodiscard]] progress_ptr add_spinner(std::string prefix, std::source_location loc = std::source_location::current());
	[[nodiscard]] progress_ptr add_spinner(std::string prefix, progress_option opt, std::source_location loc = std::source_location::current());
	void finish_all();

private:
	struct state_t;
	std::shared_ptr<state_t> state_;
	console::live_slot slot_;
};

namespace detail {
template<typename T>
inline constexpr bool is_initializer_list_v = false;
template<typename T>
inline constexpr bool is_initializer_list_v<std::initializer_list<T>> = true;
}

template<std::ranges::input_range R>
class progress_range_view {
public:
	using stored_t = std::conditional_t<std::is_lvalue_reference_v<R>, R, std::remove_cvref_t<R>>;
	using iter_t = std::ranges::iterator_t<stored_t>;
	using sent_t = std::ranges::sentinel_t<stored_t>;

	struct iterator {
		iter_t it;
		sent_t end;
		progress_bar* bar = nullptr;
		bool* exhausted = nullptr;

		using difference_type = std::iter_difference_t<iter_t>;
		using value_type = std::iter_value_t<iter_t>;

		decltype(auto) operator * () const { return *it; }
		iterator& operator ++ () {
			++it;
			if (bar) bar->add(1.0);
			if (it == end && exhausted) *exhausted = true;
			return *this;
		}
		void operator ++ (int) { ++(*this); }
		bool operator == (const sent_t& s) const {
			if (it == s) {
				if (exhausted) *exhausted = true;
				return true;
			}
			return false;
		}
		bool operator == (const iterator& rhs) const requires std::equality_comparable<iter_t> { return it == rhs.it; }
	};

	progress_range_view(R&& range, progress_ptr bar)
		: range_(std::forward<R>(range)), bar_(std::move(bar)), active_(true) {}

	~progress_range_view() {
		finalize();
	}

	progress_range_view(const progress_range_view&) = delete;
	progress_range_view& operator = (const progress_range_view&) = delete;

	progress_range_view(progress_range_view&& rhs) noexcept(std::is_nothrow_move_constructible_v<stored_t>)
		: range_(std::forward<stored_t>(rhs.range_))
		, bar_(std::move(rhs.bar_))
		, active_(std::exchange(rhs.active_, false))
		, exhausted_(std::exchange(rhs.exhausted_, false)) {}

	progress_range_view& operator = (progress_range_view&& rhs) noexcept(std::is_nothrow_move_assignable_v<stored_t>)
		requires (!std::is_lvalue_reference_v<R>) {
		if (this != &rhs) {
			finalize();
			range_ = std::move(rhs.range_);
			bar_ = std::move(rhs.bar_);
			active_ = std::exchange(rhs.active_, false);
			exhausted_ = std::exchange(rhs.exhausted_, false);
		}
		return *this;
	}

	[[nodiscard]] iterator begin() {
		auto it = std::ranges::begin(range_);
		auto end = std::ranges::end(range_);
		if (it == end) exhausted_ = true;
		return { std::move(it), std::move(end), bar_.shared().get(), &exhausted_ };
	}
	[[nodiscard]] sent_t end() { return std::ranges::end(range_); }
	[[nodiscard]] const progress_ptr& bar() const noexcept { return bar_; }

private:
	void finalize() noexcept {
		if (!std::exchange(active_, false)) return;
		auto sp = bar_.shared();
		if (!sp || sp->done()) return;
		try {
			if (exhausted_ && std::uncaught_exceptions() == 0)
				sp->finish();
			else
				sp->cancel();
		}
		catch (...) {}
	}

	stored_t range_;
	progress_ptr bar_;
	bool active_ = false;
	bool exhausted_ = false;
};

template<std::ranges::input_range R>
requires (std::is_lvalue_reference_v<R> || !detail::is_initializer_list_v<std::remove_cvref_t<R>>)
[[nodiscard]] auto progress_range(R&& range, std::string prefix = "progress", progress_option opt = {}
	, std::source_location loc = std::source_location::current()) {
	progress_ptr bar = [&] {
		if constexpr (std::ranges::sized_range<R>)
			return make_progress(std::move(prefix), static_cast<double>(std::ranges::size(range)), std::move(opt), loc);
		else
			return make_spinner(std::move(prefix), std::move(opt), loc);
	}();
	return progress_range_view<R>(std::forward<R>(range), std::move(bar));
}

}
