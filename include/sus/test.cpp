#include "test.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <random>
#include <thread>

#include "logging.hpp"
#include "table.hpp"

namespace spaceless::ut {

namespace {

std::vector<detail::test_case_entry>& registry() {
	static std::vector<detail::test_case_entry> cases;
	return cases;
}

struct active_run_ctx {
	case_result* res = nullptr;
	bool break_on_failure = false;
	std::vector<std::string> scopes;
	std::vector<std::string> notes;
	bool last_failure_fatal = false;
};

thread_local active_run_ctx* t_active_ctx = nullptr;

std::string format_short_trace(const std::stacktrace& trace) {
	std::string out;
	size_t shown = 0;
	for (const auto& frame : trace) {
		std::string file = frame.source_file();
		std::string desc = frame.description();
		if (desc.find("spaceless::detail::report_") != std::string::npos
			|| desc.find("spaceless::ut::") != std::string::npos
			|| file.ends_with("debug.cpp"))
			continue;
		if (shown >= 8) {
			out += "\t\t...\n";
			break;
		}
		if (!file.empty()) {
			size_t slash = file.find_last_of("/\\");
			std::string_view fname = slash == std::string_view::npos ? std::string_view(file) : std::string_view(file).substr(slash + 1);
			out += std::format("\t\t#{} {} ({}:{})\n", shown, desc, fname, frame.source_line());
		}
		else
			out += std::format("\t\t#{} {}\n", shown, desc);
		++shown;
	}
	return out;
}

void hook_on_pass(void* raw) noexcept {
	auto* ctx = static_cast<active_run_ctx*>(raw);
	if (ctx && ctx->res) ++ctx->res->assertions;
}

bool hook_on_failure(void* raw, bool fatal, std::string_view assertion, std::string_view reason
	, const std::stacktrace& trace, const std::source_location& loc) {
	auto* ctx = static_cast<active_run_ctx*>(raw);
	if (ctx && ctx->res) {
		++ctx->res->assertions;
		failure_record f;
		f.assertion = std::string(assertion);
		f.reason = std::string(reason);
		std::string_view file = loc.file_name();
		size_t slash = file.find_last_of("/\\");
		f.file = std::string(slash == std::string_view::npos ? file : file.substr(slash + 1));
		f.line = loc.line();
		f.scopes = ctx->scopes;
		f.notes = ctx->notes;
		f.stacktrace = format_short_trace(trace);
		ctx->res->failures.push_back(std::move(f));
		if (fatal) ctx->last_failure_fatal = true;
		return ctx->break_on_failure;
	}
	return false;
}

void hook_bench_result(void* raw, const bench::result& res, bool is_baseline) {
	auto* ctx = static_cast<active_run_ctx*>(raw);
	if (ctx && ctx->res) {
		if (is_baseline)
			ctx->res->baseline_index = ctx->res->benchmarks.size();
		ctx->res->benchmarks.push_back(res);
	}
}

bool has_tag(const detail::test_case_entry& entry, std::string_view t) {
	for (const auto& x : entry.tags)
		if (x == t) return true;
	return false;
}

bool matches_filter(const detail::test_case_entry& entry, const cli_option& opt) {
	if (entry.is_bench && !opt.bench) return false;
	if (!opt.filter.empty() && entry.full_name.find(opt.filter) == std::string::npos)
		return false;
	if (!opt.tag.empty() && !has_tag(entry, opt.tag))
		return false;
	if (!opt.exclude.empty() && (has_tag(entry, opt.exclude) || entry.full_name.find(opt.exclude) != std::string::npos))
		return false;
	return true;
}

case_result execute_one(const detail::test_case_entry& entry, bool break_on_failure) {
	case_result res;
	res.suite_name = entry.suite_name;
	res.test_name = entry.test_name;
	res.full_name = entry.full_name;
	res.is_bench = entry.is_bench;

	if (entry.is_skipped) {
		res.skipped = true;
		res.skip_reason = entry.skip_reason;
		return res;
	}

	active_run_ctx ctx;
	ctx.res = &res;
	ctx.break_on_failure = break_on_failure;
	active_run_ctx* prev_ctx = std::exchange(t_active_ctx, &ctx);
	SCOPE_EXIT([&] { t_active_ctx = prev_ctx; });

	spaceless::detail::scoped_assert_hook ah({ &hook_on_pass, &hook_on_failure, &ctx });
	bench::detail::scoped_result_hook bh({ &hook_bench_result, &ctx });

	stop_watch<> sw;
	try {
		entry.fn();
	}
	catch (const detail::skip_exception& s) {
		res.skipped = true;
		res.skip_reason = s.reason;
	}
	catch (const assert_error& e) {
		if (!ctx.last_failure_fatal) {
			failure_record f;
			f.assertion = "uncaught assert_error";
			f.reason = e.what();
			std::string_view file = e.loc.file_name();
			size_t slash = file.find_last_of("/\\");
			f.file = std::string(slash == std::string_view::npos ? file : file.substr(slash + 1));
			f.line = e.loc.line();
			f.scopes = ctx.scopes;
			f.notes = ctx.notes;
			f.stacktrace = format_short_trace(e.trace);
			res.failures.push_back(std::move(f));
		}
	}
	catch (const std::exception& e) {
		failure_record f;
		f.assertion = "uncaught std::exception";
		f.reason = e.what();
		f.scopes = ctx.scopes;
		f.notes = ctx.notes;
		res.failures.push_back(std::move(f));
	}
	catch (...) {
		failure_record f;
		f.assertion = "uncaught unknown exception";
		f.scopes = ctx.scopes;
		f.notes = ctx.notes;
		res.failures.push_back(std::move(f));
	}

	res.elapsed = sw.elapsed();
	res.passed = !res.skipped && res.failures.empty();
	return res;
}

void print_case_report(const case_result& r, bool verbose, console::mode cmode) {
	auto st_pass = console::style{}.fg(console::color::bright_green).bold();
	auto st_fail = console::style{}.fg(console::color::bright_red).bold();
	auto st_skip = console::style{}.fg(console::color::yellow).bold();
	auto st_dim = console::style{}.dim();

	if (r.passed) {
		if (verbose || !r.benchmarks.empty()) {
			std::string line = std::format("{} {} {}\n"
				, console::styled("[PASS]", st_pass, cmode)
				, r.full_name
				, console::styled(std::format("({})", format_duration_short(r.elapsed)), st_dim, cmode));
			if (!r.benchmarks.empty()) {
				auto tbl = bench::results_to_table(r.benchmarks, r.full_name, r.baseline_index);
				line += tbl.render({ .border = table_border::rounded, .color = cmode });
				line.push_back('\n');
			}
			(void)console::write_output(line);
		}
		return;
	}

	if (r.skipped) {
		if (verbose) {
			std::string line = std::format("{} {} {}\n"
				, console::styled("[SKIP]", st_skip, cmode)
				, r.full_name
				, r.skip_reason.empty() ? std::string{} : ("(" + r.skip_reason + ")"));
			(void)console::write_output(line);
		}
		return;
	}

	std::string out = std::format("{} {} {}\n"
		, console::styled("[FAIL]", st_fail, cmode)
		, console::styled(r.full_name, console::style{}.bold(), cmode)
		, console::styled(std::format("({})", format_duration_short(r.elapsed)), st_dim, cmode));
	for (const auto& f : r.failures) {
		if (!f.scopes.empty()) {
			out += "  scope: ";
			for (size_t i = 0; i < f.scopes.size(); ++i) {
				if (i > 0) out += " / ";
				out += f.scopes[i];
			}
			out.push_back('\n');
		}
		if (!f.file.empty())
			out += std::format("  at {}:{}\n", f.file, f.line);
		out += std::format("  {}\n", console::styled(f.assertion, st_fail, cmode));
		if (!f.reason.empty())
			out += std::format("  {}\n", f.reason);
		for (const auto& note : f.notes)
			out += std::format("  note: {}\n", note);
		if (!f.stacktrace.empty())
			out += std::format("  stacktrace:\n{}", f.stacktrace);
	}
	(void)console::write_output(out);
}

std::vector<bench::result> collect_all_benchmarks(const run_summary& summary) {
	std::vector<bench::result> out;
	for (const auto& c : summary.cases) {
		for (const auto& b : c.benchmarks) {
			bench::result copy = b;
			if (copy.name.empty()) copy.name = c.full_name;
			else copy.name = c.full_name + " / " + copy.name;
			out.push_back(std::move(copy));
		}
	}
	return out;
}

}

namespace detail {

void register_case(test_case_entry entry) {
	registry().push_back(std::move(entry));
}

void add_note(std::string note) {
	if (t_active_ctx)
		t_active_ctx->notes.push_back(std::move(note));
}

bool push_scope(std::string label) {
	if (!t_active_ctx) return false;
	t_active_ctx->scopes.push_back(std::move(label));
	return true;
}

void pop_scope() noexcept {
	if (t_active_ctx && !t_active_ctx->scopes.empty())
		t_active_ctx->scopes.pop_back();
}

bool in_active_case() noexcept {
	return t_active_ctx != nullptr;
}

void record_unexpected_exception(std::string_view assertion, std::string_view reason) {
	if (t_active_ctx && t_active_ctx->res) {
		failure_record f;
		f.assertion = std::string(assertion);
		f.reason = std::string(reason);
		f.scopes = t_active_ctx->scopes;
		f.notes = t_active_ctx->notes;
		t_active_ctx->res->failures.push_back(std::move(f));
	}
}

void consume_fatal_failure() noexcept {
	if (t_active_ctx)
		t_active_ctx->last_failure_fatal = false;
}

}

run_summary run(const cli_option& opt) {
	console::mode cmode = opt.no_color ? console::mode::never : console::mode::auto_detect;

	std::vector<const detail::test_case_entry*> selected;
	for (const auto& entry : registry())
		if (matches_filter(entry, opt))
			selected.push_back(&entry);

	uint64_t seed = opt.seed;
	if (opt.shuffle && seed == 0)
		seed = std::random_device{}();
	if (opt.shuffle) {
		std::mt19937_64 rng(seed);
		std::shuffle(selected.begin(), selected.end(), rng);
	}

	run_summary summary;
	summary.seed = seed;

	if (opt.list) {
		for (const auto* e : selected) {
			std::string line = e->full_name;
			if (e->is_bench) line += " [bench]";
			for (const auto& t : e->tags) line += " [" + t + "]";
			line.push_back('\n');
			(void)console::write_output(line);
		}
		summary.total = selected.size();
		return summary;
	}

	size_t repeats = std::max<size_t>(1, opt.repeat);
	size_t total_runs = selected.size() * repeats;
	summary.total = total_runs;
	summary.cases.reserve(total_runs);

	size_t workers = opt.jobs;
	if (workers == 0)
		workers = std::max<size_t>(1, std::thread::hardware_concurrency());

	bool use_bar = !opt.json && !opt.no_progress && console::live_enabled() && total_runs > 0;
	progress_ptr bar;
	if (use_bar)
		bar = make_progress("Testing", static_cast<double>(total_runs), { .log_on_finish = false });

	std::atomic_bool stop_requested{ false };
	std::mutex out_mutex;
	stop_watch<> total_sw;

	auto record_result = [&](case_result res) {
		std::lock_guard guard(out_mutex);
		summary.assertions += res.assertions;
		if (res.skipped) ++summary.skipped;
		else if (res.passed) ++summary.passed;
		else {
			++summary.failed;
			if (opt.bail) stop_requested.store(true, std::memory_order_release);
		}
		if (!opt.json)
			print_case_report(res, opt.verbose, cmode);
		summary.cases.push_back(std::move(res));
		if (use_bar) bar->add(1.0);
	};

	for (size_t rep = 0; rep < repeats && !stop_requested.load(std::memory_order_acquire); ++rep) {
		std::vector<const detail::test_case_entry*> parallel_cases;
		std::vector<const detail::test_case_entry*> serial_cases;
		for (const auto* e : selected) {
			if (workers > 1 && !e->is_serial && !e->is_bench)
				parallel_cases.push_back(e);
			else
				serial_cases.push_back(e);
		}

		if (!parallel_cases.empty()) {
			std::atomic_size_t next_idx{ 0 };
			size_t nthreads = std::min(workers, parallel_cases.size());
			std::vector<std::jthread> pool;
			pool.reserve(nthreads);
			for (size_t t = 0; t < nthreads; ++t) {
				pool.emplace_back([&] {
					while (!stop_requested.load(std::memory_order_acquire)) {
						size_t i = next_idx.fetch_add(1, std::memory_order_relaxed);
						if (i >= parallel_cases.size()) break;
						record_result(execute_one(*parallel_cases[i], opt.break_on_failure));
					}
				});
			}
		}

		for (const auto* e : serial_cases) {
			if (stop_requested.load(std::memory_order_acquire)) break;
			record_result(execute_one(*e, opt.break_on_failure));
		}
	}

	if (use_bar) bar->finish();
	summary.elapsed = total_sw.elapsed();

	auto all_benches = collect_all_benchmarks(summary);
	if (!opt.save_baseline.empty() && !all_benches.empty()) {
		if (auto sr = bench::save_baseline(opt.save_baseline, all_benches); !sr && !opt.json)
			(void)console::write_output(std::format("Failed to save baseline '{}': {}\n", opt.save_baseline, sr.error().message));
	}
	if (!opt.compare.empty() && !all_benches.empty() && !opt.json) {
		if (auto br = bench::load_baseline(opt.compare); br) {
			auto dtbl = bench::diff_table(all_benches, *br);
			(void)console::write_output("\nBaseline comparison:\n");
			(void)console::write_output(dtbl.render({ .border = table_border::rounded, .color = cmode }));
			(void)console::write_output("\n");
		}
		else
			(void)console::write_output(std::format("Failed to load baseline '{}': {}\n", opt.compare, br.error().message));
	}

	if (opt.json) {
		auto j = ser::to_json(summary, { .pretty = true });
		if (j) {
			(void)console::write_output(*j);
			(void)console::write_output("\n");
		}
	}
	else {
		auto st_ok = console::style{}.fg(console::color::bright_green).bold();
		auto st_bad = console::style{}.fg(console::color::bright_red).bold();
		auto st_dim = console::style{}.dim();
		std::string line = std::format("{}  passed={} failed={} skipped={} assertions={} {}\n"
			, summary.failed == 0
				? console::styled("ALL TESTS PASSED", st_ok, cmode)
				: console::styled("TESTS FAILED", st_bad, cmode)
			, summary.passed, summary.failed, summary.skipped, summary.assertions
			, console::styled(std::format("({}{})", format_duration_short(summary.elapsed)
				, opt.shuffle ? std::format(", seed={}", seed) : std::string{}), st_dim, cmode));
		(void)console::write_output(line);
	}
	(void)console::flush_output();
	return summary;
}

int run(int argc, char** argv) {
	auto parsed = arg::parse<cli_option>(argc, argv);
	if (!parsed) {
		if (parsed.error().code == arg::errc::help_requested) {
			(void)console::write_output(parsed.error().message);
			(void)console::flush_output();
			return 0;
		}
		std::string err = std::format("Argument error: {}\n", parsed.error().message);
		(void)console::write_output(err);
		(void)console::flush_output();
		return 2;
	}
	auto summary = run(*parsed);
	return summary.failed == 0 ? 0 : 1;
}

}
