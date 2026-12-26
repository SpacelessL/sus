#include "progress_bar.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>

namespace spaceless {

namespace {

double compute_fraction(double v, double lo, double hi) noexcept {
	if (!std::isfinite(v) || !std::isfinite(lo) || !std::isfinite(hi)) return 0.0;
	double span = hi - lo;
	if (!std::isfinite(span) || span == 0.0) return 0.0;
	double frac = (v - lo) / span;
	if (!std::isfinite(frac)) return 0.0;
	return std::clamp(frac, 0.0, 1.0);
}

std::string format_amount(double v, progress_unit unit, std::string_view unit_name) {
	if (unit == progress_unit::bytes) return format_bytes(v);
	std::string s = format_si(v);
	if (unit == progress_unit::custom && !unit_name.empty()) {
		s.push_back(' ');
		s.append(unit_name);
	}
	return s;
}

std::string format_rate(double speed, progress_unit unit, std::string_view unit_name) {
	if (!std::isfinite(speed) || speed <= 0.0) return "--/s";
	if (unit == progress_unit::bytes) return format_bytes(speed) + "/s";
	std::string s = format_si(speed);
	if (unit == progress_unit::custom && !unit_name.empty()) {
		s.push_back(' ');
		s.append(unit_name);
	}
	s += "/s";
	return s;
}

void append_bar_glyphs(std::string& out, double frac, int bar_width, const progress_theme& theme, bool use_color, bool use_unicode) {
	bar_width = std::clamp(bar_width, 4, 256);
	double clamped = std::isfinite(frac) ? std::clamp(frac, 0.0, 1.0) : 0.0;
	auto cmode = use_color ? console::mode::always : console::mode::never;

	if (!use_unicode) {
		int filled = std::clamp(static_cast<int>(std::round(clamped * bar_width)), 0, bar_width);
		out.push_back('[');
		console::append_styled(out, std::string(static_cast<size_t>(filled), '#'), theme.filled_style, cmode);
		console::append_styled(out, std::string(static_cast<size_t>(bar_width - filled), '-'), theme.empty_style, cmode);
		out.push_back(']');
		return;
	}

	static constexpr std::string_view kPartials[8] = { "", "▏", "▎", "▍", "▌", "▋", "▊", "▉" };
	int eighths = std::clamp(static_cast<int>(std::round(clamped * bar_width * 8.0)), 0, bar_width * 8);
	int full = eighths / 8;
	int rem = eighths % 8;
	int empty = std::max(0, bar_width - full - (rem > 0 ? 1 : 0));

	std::string filled_str;
	filled_str.reserve(static_cast<size_t>(full + 1) * 3);
	for (int i = 0; i < full; ++i) filled_str += "█";
	if (rem > 0) filled_str += kPartials[rem];

	std::string empty_str;
	empty_str.reserve(static_cast<size_t>(empty) * 3);
	for (int i = 0; i < empty; ++i) empty_str += "░";

	out.push_back('[');
	console::append_styled(out, filled_str, theme.filled_style, cmode);
	console::append_styled(out, empty_str, theme.empty_style, cmode);
	out.push_back(']');
}

std::string_view spinner_frame(size_t tick, bool use_unicode) noexcept {
	if (!use_unicode) {
		static constexpr std::string_view kAscii[4] = { "|", "/", "-", "\\" };
		return kAscii[tick % 4];
	}
	static constexpr std::string_view kBraille[10] = { "⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏" };
	return kBraille[tick % 10];
}

void render_children_lines(const std::vector<progress_snapshot>& children, const progress_theme& theme, int width, size_t tick
	, bool use_color, bool use_unicode, const std::string& indent, std::vector<std::string>& out) {
	std::vector<const progress_snapshot*> active;
	active.reserve(children.size());
	for (const auto& c : children)
		if (c.state == progress_state::running || c.state == progress_state::paused)
			active.push_back(&c);

	for (size_t i = 0; i < active.size(); ++i) {
		bool last = (i + 1 == active.size());
		std::string branch = indent + (use_unicode ? (last ? "└─ " : "├─ ") : (last ? "`- " : "|- "));
		int child_w = width > 0 ? std::max(20, width - static_cast<int>(console::visible_width(branch))) : 0;
		progress_theme child_theme = theme;
		child_theme.bar_width = std::clamp(theme.bar_width - 6, 12, 256);
		out.push_back(branch + format_progress_line(*active[i], child_theme, child_w, tick, use_color, use_unicode));
		if (!active[i]->children.empty()) {
			std::string next_indent = indent + (use_unicode ? (last ? "   " : "│  ") : (last ? "   " : "|  "));
			render_children_lines(active[i]->children, child_theme, width, tick, use_color, use_unicode, next_indent, out);
		}
	}
}

class sub_progress_bar : public progress_bar {
public:
	sub_progress_bar(std::shared_ptr<progress_bar> parent, double weight, std::string prefix)
		: parent_(std::move(parent)), weight_(weight) {
		set_unit(parent_->unit(), parent_->unit_name());
		if (!prefix.empty()) set_prefix(std::move(prefix));
	}

	bool cancelled() const override { return progress_bar::cancelled() || parent_->cancelled(); }
	void cancel() override { progress_bar::cancel(); parent_->cancel(); }

	void add(double value) override {
		progress_bar::add(value);
		double span = max() - min();
		if (std::isfinite(span) && span != 0.0) parent_->add(value / span * weight_);
	}

	void set(double value) override {
		double prev = exchange_value(value);
		double span = max() - min();
		if (std::isfinite(span) && span != 0.0) parent_->add((value - prev) / span * weight_);
	}

private:
	std::shared_ptr<progress_bar> parent_;
	double weight_ = 1.0;
};

class live_progress_bar : public progress_bar {
public:
	live_progress_bar(std::string prefix, progress_option opt, std::source_location loc, bool attach_slot)
		: progress_bar(opt.log_interval), opt_(std::move(opt)), loc_(std::move(loc)), attach_slot_(attach_slot) {
		set_prefix(std::move(prefix));
		set_unit(opt_.unit, opt_.unit_name);
		set_indeterminate(opt_.indeterminate);
	}

	~live_progress_bar() override {
		slot_.close(false);
	}

	void attach_live() {
		if (!attach_slot_) return;
		std::weak_ptr<live_progress_bar> weak = std::static_pointer_cast<live_progress_bar>(shared_from_this());
		slot_ = console::create_live_slot([weak](int width, std::vector<std::string>& lines) {
			auto self = weak.lock();
			if (!self || self->done()) return;
			self->render_to(width, lines);
		});
		if (console::live_enabled()) {
			logging::ensure_worker_started();
			console::refresh_live();
		}
	}

	void render_to(int width, std::vector<std::string>& lines) {
		if (done()) return;
		size_t t = tick_.fetch_add(1, std::memory_order_relaxed);
		auto snap = snapshot();
		if (opt_.renderer)
			opt_.renderer(snap, width, t, lines);
		else
			render_progress_snapshot(snap, opt_.theme, width, t, opt_.show_children, lines);
	}

	void on_update(double v, const time_rate_limited_counter<>::result& res) override {
		progress_bar::on_update(v, res);
		if (!console::live_enabled() && !done()) {
			auto snap = snapshot();
			log_dispatcher(loc_).log(opt_.level, "{}", format_progress_summary(snap));
		}
	}

protected:
	void on_state_change(progress_state s) override {
		if (s != progress_state::finished && s != progress_state::failed && s != progress_state::cancelled)
			return;
		slot_.close(false);
		if (opt_.log_on_finish && !logged_finish_.exchange(true, std::memory_order_acq_rel)) {
			auto snap = snapshot();
			log_level lvl = (s == progress_state::failed) ? log_level::error : opt_.level;
			log_dispatcher(loc_).log(lvl, "{}", format_progress_summary(snap));
		}
	}

private:
	progress_option opt_;
	std::source_location loc_;
	bool attach_slot_ = true;
	console::live_slot slot_;
	std::atomic_size_t tick_ = 0;
	std::atomic_bool logged_finish_ = false;
};

}

std::string format_progress_line(const progress_snapshot& snap, const progress_theme& theme, int width, size_t tick, bool use_color, bool use_unicode) {
	auto cmode = use_color ? console::mode::always : console::mode::never;
	std::string out;
	out.reserve(160);

	if (snap.indeterminate) {
		console::append_styled(out, spinner_frame(tick, use_unicode), theme.prefix_style, cmode);
		out.push_back(' ');
	}
	else if (snap.state == progress_state::paused) {
		console::append_styled(out, use_unicode ? "⏸ " : "|| ", theme.meta_style, cmode);
	}

	if (!snap.prefix.empty()) {
		console::append_styled(out, snap.prefix, theme.prefix_style, cmode);
		out += "  ";
	}

	int bw = std::clamp(theme.bar_width, 4, 256);
	if (width > 0 && width < 70)
		bw = std::max(8, bw - (70 - width) / 2);

	double safe_frac = std::isfinite(snap.fraction) ? std::clamp(snap.fraction, 0.0, 1.0) : 0.0;
	if (!snap.indeterminate) {
		append_bar_glyphs(out, safe_frac, bw, theme, use_color, use_unicode);
		out.push_back(' ');
		console::append_styled(out, std::format("{:5.1f}%", safe_frac * 100.0), theme.percent_style, cmode);
		double done_v = snap.value - snap.min;
		double total_v = snap.max - snap.min;
		out += "  ";
		out += format_amount(done_v, snap.unit, snap.unit_name);
		out += " / ";
		out += format_amount(total_v, snap.unit, snap.unit_name);
	}
	else {
		double done_v = snap.value - snap.min;
		if (std::isfinite(done_v) && done_v > 0.0) {
			out += format_amount(done_v, snap.unit, snap.unit_name);
			out += "  ";
		}
	}

	std::string meta;
	if (snap.speed > 0.0 && std::isfinite(snap.speed)) {
		meta += "  ";
		meta += format_rate(snap.speed, snap.unit, snap.unit_name);
	}
	meta += "  ";
	meta += format_duration(std::chrono::duration<double>(snap.elapsed_sec), 2, true);
	if (!snap.indeterminate && std::isfinite(snap.eta_sec) && snap.eta_sec > 0.0) {
		meta += "  ETA ";
		meta += format_duration(std::chrono::duration<double>(snap.eta_sec), 2, true);
	}
	console::append_styled(out, meta, theme.meta_style, cmode);

	if (!snap.text.empty()) {
		out += "  ";
		out += snap.text;
	}

	if (width > 1 && console::visible_width(out) > static_cast<size_t>(width - 1))
		return console::truncate(out, static_cast<size_t>(width - 1), use_unicode ? "…" : "...");
	return out;
}

std::string format_progress_summary(const progress_snapshot& snap) {
	std::string label = !snap.prefix.empty() ? snap.prefix : (!snap.text.empty() ? snap.text : "progress");
	std::string status_tag;
	switch (snap.state) {
		case progress_state::finished: status_tag = "finished"; break;
		case progress_state::failed: status_tag = "failed"; break;
		case progress_state::cancelled: status_tag = "cancelled"; break;
		case progress_state::paused: status_tag = "paused"; break;
		case progress_state::running: break;
	}

	std::string out = label;
	if (!status_tag.empty()) {
		out += " (";
		out += status_tag;
		out.push_back(')');
	}
	out += ": ";

	double done_v = snap.value - snap.min;
	double total_v = snap.max - snap.min;
	double safe_frac = std::isfinite(snap.fraction) ? std::clamp(snap.fraction, 0.0, 1.0) : 0.0;
	if (!snap.indeterminate && std::isfinite(total_v) && total_v != 0.0) {
		out += std::format("{} / {} ({:.1f}%)", format_amount(done_v, snap.unit, snap.unit_name)
			, format_amount(total_v, snap.unit, snap.unit_name), safe_frac * 100.0);
	}
	else
		out += format_amount(done_v, snap.unit, snap.unit_name);

	if (snap.speed > 0.0 && std::isfinite(snap.speed)) {
		out += ", ";
		out += format_rate(snap.speed, snap.unit, snap.unit_name);
	}
	out += ", elapsed ";
	out += format_duration(std::chrono::duration<double>(snap.elapsed_sec), 2, true);
	if (snap.state == progress_state::running && !snap.indeterminate && std::isfinite(snap.eta_sec) && snap.eta_sec > 0.0) {
		out += ", remaining ";
		out += format_duration(std::chrono::duration<double>(snap.eta_sec), 2, true);
	}
	if (!snap.text.empty() && snap.text != label) {
		out += " - ";
		out += snap.text;
	}
	return out;
}

void render_progress_snapshot(const progress_snapshot& snap, const progress_theme& theme, int width, size_t tick, bool show_children, std::vector<std::string>& out) {
	bool use_color = console::color_enabled();
	bool use_unicode = console::unicode_enabled();
	out.push_back(format_progress_line(snap, theme, width, tick, use_color, use_unicode));
	if (show_children && !snap.children.empty())
		render_children_lines(snap.children, theme, width, tick, use_color, use_unicode, "", out);
}

void progress_bar::set_range(double min, double max) {
	min_.store(min, std::memory_order_release);
	max_.store(max, std::memory_order_release);
	value_.store(min, std::memory_order_release);
	last_value_.store(min, std::memory_order_release);
	speed_.store(0.0, std::memory_order_release);
	last_sample_ns_.store(0, std::memory_order_release);
	indeterminate_.store(false, std::memory_order_release);
	counter_.force_update();
	{
		std::lock_guard guard(meta_mutex_);
		paused_total_ = stop_watch<>::duration{ 0 };
		pause_start_.reset();
		final_elapsed_.reset();
		timer_.reset(false);
	}
}

void progress_bar::add(double x) {
	double v = value_.fetch_add(x, std::memory_order_release) + x;
	try_update(v);
}

void progress_bar::set(double x) {
	value_.store(x, std::memory_order_release);
	try_update(x);
}

double progress_bar::exchange_value(double x) {
	double prev = value_.exchange(x, std::memory_order_acq_rel);
	try_update(x);
	return prev;
}

double progress_bar::fraction() const noexcept {
	return compute_fraction(value_.load(std::memory_order_acquire), min_.load(std::memory_order_acquire), max_.load(std::memory_order_acquire));
}

stop_watch<>::duration progress_bar::elapsed() const noexcept {
	std::lock_guard guard(meta_mutex_);
	if (final_elapsed_) return *final_elapsed_;
	auto raw = timer_.elapsed();
	auto extra_paused = pause_start_ ? (stop_watch<>::clock::now() - *pause_start_) : stop_watch<>::duration{ 0 };
	auto total_paused = paused_total_ + extra_paused;
	return raw > total_paused ? (raw - total_paused) : stop_watch<>::duration{ 0 };
}

std::optional<std::chrono::duration<double>> progress_bar::eta() const noexcept {
	if (indeterminate()) return std::nullopt;
	double s = speed();
	if (!std::isfinite(s) || s <= 0.0) return std::nullopt;
	double rem = max() - value();
	if (!std::isfinite(rem)) return std::nullopt;
	if (rem <= 0.0) return std::chrono::duration<double>(0.0);
	return std::chrono::duration<double>(rem / s);
}

void progress_bar::set_unit(progress_unit unit, std::string unit_name) {
	unit_.store(unit, std::memory_order_release);
	std::lock_guard guard(meta_mutex_);
	unit_name_ = std::move(unit_name);
}

std::string progress_bar::unit_name() const {
	std::lock_guard guard(meta_mutex_);
	return unit_name_;
}

void progress_bar::set_prefix(std::string prefix) {
	std::lock_guard guard(meta_mutex_);
	prefix_ = std::move(prefix);
}

std::string progress_bar::prefix() const {
	std::lock_guard guard(meta_mutex_);
	return prefix_;
}

void progress_bar::set_text(std::string text) {
	std::lock_guard guard(meta_mutex_);
	name_ = std::move(text);
}

std::string progress_bar::text() const {
	std::lock_guard guard(meta_mutex_);
	return name_;
}

void progress_bar::pause() {
	bool changed = false;
	{
		std::lock_guard guard(meta_mutex_);
		if (state_.load(std::memory_order_acquire) == progress_state::running) {
			pause_start_ = stop_watch<>::clock::now();
			state_.store(progress_state::paused, std::memory_order_release);
			changed = true;
		}
	}
	if (changed) on_state_change(progress_state::paused);
}

void progress_bar::resume() {
	bool changed = false;
	{
		std::lock_guard guard(meta_mutex_);
		if (state_.load(std::memory_order_acquire) == progress_state::paused) {
			if (pause_start_) {
				paused_total_ += stop_watch<>::clock::now() - *pause_start_;
				pause_start_.reset();
			}
			state_.store(progress_state::running, std::memory_order_release);
			changed = true;
		}
	}
	if (changed) on_state_change(progress_state::running);
}

void progress_bar::transition_terminal(progress_state target, std::string message) {
	bool changed = false;
	{
		std::lock_guard guard(meta_mutex_);
		progress_state cur = state_.load(std::memory_order_acquire);
		if (cur != progress_state::finished && cur != progress_state::failed && cur != progress_state::cancelled) {
			if (!message.empty()) name_ = std::move(message);
			if (pause_start_) {
				paused_total_ += stop_watch<>::clock::now() - *pause_start_;
				pause_start_.reset();
			}
			auto raw = timer_.elapsed();
			auto el = raw > paused_total_ ? (raw - paused_total_) : stop_watch<>::duration{ 0 };
			final_elapsed_ = el;
			double elapsed_s = std::chrono::duration<double>(el).count();
			if (elapsed_s > 0.0) {
				double avg = (value() - min()) / elapsed_s;
				if (std::isfinite(avg) && avg > 0.0)
					speed_.store(avg, std::memory_order_release);
			}
			state_.store(target, std::memory_order_release);
			changed = true;
		}
	}
	if (changed) on_state_change(target);
}

void progress_bar::finish(std::string message) {
	transition_terminal(progress_state::finished, std::move(message));
}

void progress_bar::fail(std::string message) {
	transition_terminal(progress_state::failed, std::move(message));
}

void progress_bar::cancel() {
	transition_terminal(progress_state::cancelled, {});
}

void progress_bar::try_update(double v) {
	if (auto res = counter_.update(interval_); res) on_update(v, *res);
}

void progress_bar::sample_speed(double v, int64_t cur_ns, bool force) const noexcept {
	constexpr int64_t kMinWindowNs = 100'000'000;
	int64_t prev_ns = last_sample_ns_.load(std::memory_order_acquire);
	while (true) {
		int64_t diff = cur_ns - prev_ns;
		if (diff <= 0) return;
		if (!force && diff < kMinWindowNs) return;
		if (last_sample_ns_.compare_exchange_weak(prev_ns, cur_ns, std::memory_order_acq_rel, std::memory_order_acquire)) {
			double dt = static_cast<double>(diff) * 1e-9;
			double d = last_value_.exchange(v, std::memory_order_acq_rel);
			double last_speed = speed(), cur_speed = (v - d) / dt, alpha = last_speed == 0.0 ? 0.0 : std::pow(0.5, dt);
			double new_speed;
			if (std::isnan(last_speed)) new_speed = cur_speed;
			else if (std::isnan(cur_speed)) new_speed = last_speed;
			else if (!std::isfinite(last_speed)) new_speed = cur_speed;
			else if (!std::isfinite(cur_speed)) new_speed = last_speed;
			else new_speed = std::lerp(cur_speed, last_speed, alpha);
			speed_.store(new_speed, std::memory_order_release);
			return;
		}
	}
}

void progress_bar::on_update(double v, const time_rate_limited_counter<>::result&) {
	auto cur_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed()).count();
	sample_speed(v, cur_ns, true);
}

progress_snapshot progress_bar::snapshot() const {
	auto el = elapsed();
	double v = value();
	if (state() == progress_state::running) {
		auto cur_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(el).count();
		sample_speed(v, cur_ns, false);
	}

	progress_snapshot snap;
	snap.min = min();
	snap.max = max();
	snap.value = v;
	snap.fraction = compute_fraction(snap.value, snap.min, snap.max);
	snap.speed = speed();
	snap.elapsed_sec = std::chrono::duration<double>(el).count();
	snap.state = state();
	snap.indeterminate = indeterminate();
	snap.unit = unit();
	if (!snap.indeterminate && std::isfinite(snap.speed) && snap.speed > 0.0) {
		double rem = snap.max - snap.value;
		snap.eta_sec = (std::isfinite(rem) && rem > 0.0) ? rem / snap.speed : 0.0;
	}
	else
		snap.eta_sec = std::numeric_limits<double>::quiet_NaN();

	std::vector<std::shared_ptr<progress_bar>> live_children;
	{
		std::lock_guard guard(meta_mutex_);
		snap.prefix = prefix_;
		snap.text = name_;
		snap.unit_name = unit_name_;
		live_children.reserve(children_.size());
		for (const auto& w : children_)
			if (auto c = w.lock()) live_children.push_back(std::move(c));
	}
	snap.children.reserve(live_children.size());
	for (const auto& c : live_children)
		snap.children.push_back(c->snapshot());
	return snap;
}

progress_ptr progress_bar::sub(double weight, std::string prefix, bool visible) {
	auto parent = shared_from_this();
	auto child = std::make_shared<sub_progress_bar>(std::move(parent), weight, std::move(prefix));
	if (visible) {
		std::lock_guard guard(meta_mutex_);
		children_.erase(std::remove_if(children_.begin(), children_.end(), [](const auto& w) { return w.expired(); }), children_.end());
		children_.push_back(child);
	}
	return { std::move(child) };
}

progress_ptr logging_progress_bar::create(std::string text, double interval, log_level level, std::source_location loc) {
	return { std::make_shared<logging_progress_bar>(std::move(text), interval, level, std::move(loc)) };
}

void logging_progress_bar::on_update(double v, const time_rate_limited_counter<>::result& res) {
	progress_bar::on_update(v, res);

	log_dispatcher ld(loc_);
	double eta = (max() - v) / speed();
	double r = max() - min();
	ld.log(level_, "{} :\n\t{:g} / {:g} ({:.2f}%), {:.2e}/s\n"
		"\tElapsed:   {}\n\tRemaining: {}"
		, text(), v - min(), r, (v - min()) / r * 100, speed()
		, format_duration(elapsed()), format_duration(std::chrono::duration<double>(eta)));
}

progress_ptr make_progress(std::string prefix, double total, progress_option opt, std::source_location loc) {
	bool indet = opt.indeterminate;
	auto bar = std::make_shared<live_progress_bar>(std::move(prefix), std::move(opt), std::move(loc), true);
	bar->set_range(0.0, total);
	if (indet) bar->set_indeterminate(true);
	bar->attach_live();
	return { std::move(bar) };
}

progress_ptr make_spinner(std::string prefix, progress_option opt, std::source_location loc) {
	opt.indeterminate = true;
	auto bar = std::make_shared<live_progress_bar>(std::move(prefix), std::move(opt), std::move(loc), true);
	bar->attach_live();
	return { std::move(bar) };
}

struct progress_group::state_t {
	explicit state_t(progress_option d) : defaults(std::move(d)) {}
	std::mutex mutex;
	progress_option defaults;
	std::vector<std::shared_ptr<live_progress_bar>> bars;
};

progress_group::progress_group(progress_option defaults)
	: state_(std::make_shared<state_t>(std::move(defaults))) {
	std::weak_ptr<state_t> weak = state_;
	slot_ = console::create_live_slot([weak](int width, std::vector<std::string>& lines) {
		auto st = weak.lock();
		if (!st) return;
		std::vector<std::shared_ptr<live_progress_bar>> active;
		{
			std::lock_guard guard(st->mutex);
			st->bars.erase(std::remove_if(st->bars.begin(), st->bars.end(), [](const auto& p) {
				return !p || p->done();
			}), st->bars.end());
			active = st->bars;
		}
		for (const auto& b : active)
			b->render_to(width, lines);
	});
	if (console::live_enabled())
		logging::ensure_worker_started();
}

progress_group::~progress_group() {
	finish_all();
	slot_.close(false);
}

progress_ptr progress_group::add(std::string prefix, double total, std::source_location loc) {
	return add(std::move(prefix), total, state_->defaults, std::move(loc));
}

progress_ptr progress_group::add(std::string prefix, double total, progress_option opt, std::source_location loc) {
	bool indet = opt.indeterminate;
	auto bar = std::make_shared<live_progress_bar>(std::move(prefix), std::move(opt), std::move(loc), false);
	bar->set_range(0.0, total);
	if (indet) bar->set_indeterminate(true);
	{
		std::lock_guard guard(state_->mutex);
		state_->bars.push_back(bar);
	}
	if (console::live_enabled()) console::refresh_live();
	return { std::move(bar) };
}

progress_ptr progress_group::add_spinner(std::string prefix, std::source_location loc) {
	return add_spinner(std::move(prefix), state_->defaults, std::move(loc));
}

progress_ptr progress_group::add_spinner(std::string prefix, progress_option opt, std::source_location loc) {
	opt.indeterminate = true;
	auto bar = std::make_shared<live_progress_bar>(std::move(prefix), std::move(opt), std::move(loc), false);
	{
		std::lock_guard guard(state_->mutex);
		state_->bars.push_back(bar);
	}
	if (console::live_enabled()) console::refresh_live();
	return { std::move(bar) };
}

void progress_group::finish_all() {
	std::vector<std::shared_ptr<live_progress_bar>> active;
	{
		std::lock_guard guard(state_->mutex);
		active.swap(state_->bars);
	}
	for (auto& b : active)
		if (b && !b->done()) b->finish();
}

}
