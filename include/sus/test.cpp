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
		f.notes = ctx->notes;
		f.stacktrace = format_short_trace(trace);
		ctx->res->failures.push_back(std::move(f));
		if (fatal) ctx->last_failure_fatal = true;
		return ctx->break_on_failure;
	}
	return false;
}

void hook_bench_result(void* raw, const bench::result& res) {
	auto* ctx = static_cast<active_run_ctx*>(raw);
	if (ctx && ctx->res)
		ctx->res->benchmarks.push_back(res);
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
			f.notes = ctx.notes;
			f.stacktrace = format_short_trace(e.trace);
			res.failures.push_back(std::move(f));
		}
	}
	catch (const std::exception& e) {
		failure_record f;
		f.assertion = "uncaught std::exception";
		f.reason = e.what();
		f.notes = ctx.notes;
		res.failures.push_back(std::move(f));
	}
	catch (...) {
		failure_record f;
		f.assertion = "uncaught unknown exception";
		f.notes = ctx.notes;
		res.failures.push_back(std::move(f));
	}

	res.elapsed_ms = std::chrono::duration<double, std::milli>(sw.elapsed()).count();
	res.passed = !res.skipped && res.failures.empty();
	return res;
}

std::string format_ns(double ns) {
	if (ns < 1e3) return std::format("{:.1f} ns", ns);
	if (ns < 1e6) return std::format("{:.2f} us", ns * 1e-3);
	if (ns < 1e9) return std::format("{:.2f} ms", ns * 1e-6);
	return std::format("{:.3f} s", ns * 1e-9);
}

void print_case_report(const case_result& r, bool verbose, console::mode cmode) {
	auto st_pass = console::style{}.fg(console::color::bright_green).bold();
	auto st_fail = console::style{}.fg(console::color::bright_red).bold();
	auto st_skip = console::style{}.fg(console::color::yellow).bold();
	auto st_dim = console::style{}.dim();
	auto st_cyan = console::style{}.fg(console::color::cyan).bold();

	if (r.passed) {
		if (verbose || !r.benchmarks.empty()) {
			std::string line = std::format("{} {} {}\n"
				, console::styled("[PASS]", st_pass, cmode)
				, r.full_name
				, console::styled(std::format("({:.2f} ms)", r.elapsed_ms), st_dim, cmode));
			if (!r.benchmarks.empty()) {
				bool has_throughput = false;
				for (const auto& b : r.benchmarks)
					if (b.bytes_per_sec > 0.0) has_throughput = true;

				std::vector<std::string> hdrs = { "Benchmark", "Median", "Mean", "Min", "P99", "Ops/s" };
				if (has_throughput) hdrs.push_back("Throughput");
				table tbl(std::move(hdrs));
				for (size_t c = 1; c < tbl.headers().size(); ++c)
					tbl.set_column_align(c, table_align::right);

				for (const auto& b : r.benchmarks) {
					std::string bname = b.name.empty() ? r.full_name : (r.full_name + " / " + b.name);
					std::vector<table::cell> row;
					row.emplace_back(table::cell(bname).with_style(st_cyan));
					row.emplace_back(format_ns(b.median_ns));
					row.emplace_back(format_ns(b.mean_ns));
					row.emplace_back(format_ns(b.min_ns));
					row.emplace_back(format_ns(b.p99_ns));
					row.emplace_back(format_si(b.ops_per_sec) + "/s");
					if (has_throughput)
						row.emplace_back(b.bytes_per_sec > 0.0 ? (format_bytes(b.bytes_per_sec) + "/s") : std::string("--"));
					tbl.add_row(std::move(row));
				}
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
		, console::styled(std::format("({:.2f} ms)", r.elapsed_ms), st_dim, cmode));
	for (const auto& f : r.failures) {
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

}

namespace detail {

void register_case(test_case_entry entry) {
	registry().push_back(std::move(entry));
}

void add_note(std::string note) {
	if (t_active_ctx)
		t_active_ctx->notes.push_back(std::move(note));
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

	int repeats = std::max(1, opt.repeat);
	size_t total_runs = selected.size() * static_cast<size_t>(repeats);
	summary.total = total_runs;
	summary.cases.reserve(total_runs);

	int workers = opt.jobs;
	if (workers == 0)
		workers = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
	if (workers < 1) workers = 1;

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

	for (int rep = 0; rep < repeats && !stop_requested.load(std::memory_order_acquire); ++rep) {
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
			int nthreads = std::min(workers, static_cast<int>(parallel_cases.size()));
			std::vector<std::jthread> pool;
			pool.reserve(static_cast<size_t>(nthreads));
			for (int t = 0; t < nthreads; ++t) {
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
	summary.elapsed_ms = std::chrono::duration<double, std::milli>(total_sw.elapsed()).count();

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
			, console::styled(std::format("({:.2f} ms{})", summary.elapsed_ms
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
