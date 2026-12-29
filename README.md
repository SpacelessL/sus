# Sus

Sus (**Spaceless Utils Suite**, namespace `spaceless`) is a zero-dependency **C++26** utility library powered by **P2996 reflection** and **P3394 annotations**. Plain user structs and enums work out of the box with no external dependencies and no boilerplate registration macros.

> Requires a C++26 compiler with reflection support (tested on GCC 16.2+ with `-std=c++26 -freflection`).

## Integration (CMake)

**FetchContent:**
```cmake
include(FetchContent)
FetchContent_Declare(
	sus
	GIT_REPOSITORY https://github.com/SpacelessL/sus.git
	GIT_TAG main
)
FetchContent_MakeAvailable(sus)

target_link_libraries(my_app PRIVATE sus::sus)
```

**Install & `find_package`:**
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
cmake --install build --prefix /path/to/prefix
```
```cmake
find_package(sus CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE sus::sus)
```

Optional CMake flags:
- `SUS_ENABLE_AUTO_FORMATTER=ON` — enables automatic `std::formatter` for reflected structs.
- `SUS_BUILD_TESTS=ON/OFF` — defaults to `ON` only when `sus` is the top-level project.
- `SUS_INSTALL=ON/OFF` — defaults to `ON` only when `sus` is the top-level project.

---

## Components

### Reflection (`sus/core/reflect.hpp`)
Reusable P2996/P3394 compile-time utilities powering `enum`, `serialize`, `any`, `table`, `debug`, and `test`:
- Naming & predicates: `reflect::name_of<T>()`, `reflect::display_name_of<T>()`, `reflect::qualified_name_of<T>()`, `reflect::is_specialization_of<T, ^^std::optional>()`, `reflect::is_std_type<T>()`.
- Annotations: `reflect::has_annotation<T, Ann>()`, `reflect::annotation<T, Ann>()`, `reflect::for_each_annotation<T, Ann>(fn)`.
- Traversal: `reflect::for_each_field<T>`, `reflect::for_each_member(obj, fn)`, `reflect::for_each_member_pair(a, b, fn)`, `reflect::for_each_method<T>`, `reflect::for_each_enumerator<E>`, `reflect::struct_equal(a, b)`.

### Byte I/O & Pipelines (`sus/io/io.hpp`, `sus/io/any_stream.hpp`)
Composable `ByteWriter` / `ByteReader` streams unified by `io::adaptor` (`|`):
- `io::file_writer` / `io::file_reader` (configurable built-in buffer, default `32 KB`, `0` = unbuffered, `emergency_flush()`), `io::rotating_file_writer`.
- `io::vector_writer`, `io::string_writer`, `io::span_reader`, `io::buffered_writer` / `io::buffered_reader`, `io::any_writer`.
- Helpers: `io::read_all`, `io::read_all_string`, `io::read_line` (`std::memchr` fast path), `io::copy`.

```cpp
io::file_writer out("data.txt");
(void)out.write("hello\nworld\n");
(void)out.finish();

io::file_reader in("data.txt");
std::string line;
while (io::read_line(in, line).value_or(false))
	LOG(INFO)("{}", line);
```

### Reflection Serialization & CLI (`sus/serialize.hpp`, `sus/serialize/arguments.hpp`)
Zero-config P2996 serialization for plain structs (including non-virtual base classes, containers, `optional`, `variant`, `tuple`, enums) with optional P3394 annotations (`[[=ser::rename("...")]]`, `[[=ser::skip]]`, `[[=ser::omittable]]`, `[[=ser::type_id("...")]]`):
- **Binary:** `ser::to_binary(obj)` / `ser::from_binary<T>(bytes)` + schema fingerprinting (`ser/schema.hpp`).
- **JSON:** `ser::to_json(obj, { .pretty = true })` / `ser::from_json<T>(str)`.
- **Text:** `ser::to_text(obj)` / `ser::from_text<T>(str)`.
- **CLI Argument Parser (`arg::parse<Opts>`):** short flags, descriptions, defaults, env fallbacks, positional args, subcommands via `std::variant`, `--help` generation, and struct inheritance.

```cpp
struct CliOpts {
	[[=arg::short_name('j'), =arg::desc("Worker threads")]] size_t jobs = 4;
	[[=arg::short_name('v'), =arg::desc("Verbose output")]] bool verbose = false;
	[[=arg::positional, =arg::required, =arg::desc("Input path")]] std::string input;
};

auto opts = arg::parse<CliOpts>(argc, argv);
```

### Reflection Enums & Bit Flags (`sus/core/enum.hpp`)
Automatic enum-to-string, string-to-enum, iteration, and P3394 `[[=bit_flags]]` / `[[=enum_alias("...")]]` / `[[=enum_ignore]]`:
```cpp
enum class [[=bit_flags]] Perm : uint32_t {
	none  = 0,
	read  = 1 << 0,
	write = 1 << 1,
	exec  = 1 << 2,
};

Perm p = Perm::read | Perm::write;
ASSERT(contains_all(p, Perm::read));
auto s = enum_to_string(p);            // "read|write"
auto parsed = enum_from_string<Perm>("read|exec");
```

### Type-Erased `any<Spec>` (`sus/core/any.hpp`)
One unified P2996 type-erased template covering value erasure, interface erasure (`std::meta::define_aggregate`), move-only ownership, and non-owning views:
- `any<>` / `any<move_only>` / `any<immovable>`: SBO value erasure (immovable types live inline in SBO with zero heap allocation via `std::in_place_type<T>` or `emplace<T>()`).
- `any<Spec>`: Owning SBO interface erasure — copyability and movability come directly from `Spec` (inherit `move_only` / `immovable` or `= delete` special members).
- `any<Spec&>` / `any<const Spec&>`: 16-byte non-owning view (`const Spec&` exposes only `const` methods).

```cpp
struct WriterSpec : move_only {
	io::status write(std::span<const std::byte>);
	io::status write(std::string_view);
	io::status flush();
};

io::string_writer sw;
any<WriterSpec&> w = sw;
(void)w->write("hello");
(void)w->flush();
```

### Crash-Durable Logging & Crash Handler (`sus/diag/logging.hpp`, `sus/diag/crash.hpp`)
Async MPSC polling logger with composable sink pipelines, per-callsite rate limiting, zero evaluation when filtered/blocked, and signal/terminate emergency flushing:
```cpp
using namespace std::chrono_literals;
crash::install();
logging::register_logger(log_sink() | log_format_single_line() | console::stdout_writer());

while (running)
	LOG(INFO, interval(500ms))("{:.2f}", x);         // at most once per 500 ms

LOG(ERROR, every(10)) << x;                          // every 10th call
LOG_IF(WARNING, x == y, first(3))("{}, {}", SHOW(x), SHOW(y));
DLOG(DEBUG, interval(2s), first(10))("tick");        // stripped in Release
```

### Inline Console, Progress Bars & Tables (`sus/io/console.hpp`, `sus/io/progress_bar.hpp`, `sus/io/table.hpp`)
- **Console:** ANSI RGB/16-color styling, UTF-8 visible width & truncation, synchronized redraw (`DEC 2026`), and multi-line `live_slot`s that coordinate cleanly with `LOG(...)`.
- **Progress bars:** Live inline progress bars with hierarchical `.sub(...)` bars, EWMA rate/ETA, and clean finish-to-log summary (`make_progress`, `logging_progress_bar`).
- **Tables:** Unicode/ASCII/Markdown/CSV rendering, `r["Col"] = val` row builder, P2996 `table::from_rows(items)`, `std::format("{:c}" / "{:m}" / "{:csv}", tbl)`, and column-name `color_scale` gradients (`green_to_red`, `red_to_green`, `diverging`).

```cpp
table tbl({ "Metric", "Delta (%)" });
auto r = tbl.add_row();
r["Metric"] = "decode";
r["Delta (%)"] = -12.5;
tbl.set_column_precision("Delta (%)", 1);
tbl.add_color_scale({ "Delta (%)" }, color_scale::diverging(0.0));
std::print("{}\n", tbl);
```

### Debug & Assertions (`sus/diag/debug.hpp`)
- Expression-decomposing `ASSERT` / `DASSERT` with recursive P2996 structural diffs for structs, ranges, maps, `optional`, `variant`, and tuples.
- P2996 exception assertions: `assert_throws(fn)`, `assert_throws<ExType>(fn)`, `assert_nothrow(fn)`.
- `SHOW(x)`, `SHOW_TYPE(x)`, `DBG(x)`, `UNREACHABLE(...)`, `UNIMPLEMENTED(...)`.

### Unit Testing (`sus/testing/test.hpp`)
Zero-registration CRTP `ut::suite<Derived>` discovering `test_*` and `bench_*` methods via P2996 reflection, with `setup()`/`teardown()`, P3394 `[[=ut::tag(...)]]`, `[[=ut::name(...)]]`, `[[=ut::skip(...)]]`, `[[=ut::serial]]`, RAII `ut::case_guard`, `ut::approx`, parallel `--jobs`, `--filter`, `--tag`, `--exclude`, `--shuffle`, `--repeat`, `--bail`, `--json`, and `--bench` / `--save-baseline` / `--compare`:
```cpp
struct [[=ut::tag("math")]] math_tests : ut::suite<math_tests> {
	void test_addition() {
		ut::case_guard _("basic");
		ASSERT(1 + 2 == 3);
		assert_throws<std::out_of_range>([] { std::vector<int>{}.at(1); });
	}
};

int main(int argc, char** argv) { return spaceless::ut::run(argc, argv); }
```

### Benchmarking (`sus/testing/benchmark.hpp`)
Fluent `"name"_bench` API (works standalone or inside `ut::suite::bench_*`) with median/mean/MAD/IQR/RSD statistics, register-friendly `do_not_optimize` (automatic on non-void return values), custom `items_per_iter`/`unit`, L1/L2 `cold_cache` eviction, automatic `[short]`/`[timer-bias]` warnings, `Speedup` baseline column, and JSON baseline save/diff:
```cpp
using namespace spaceless::bench::literals;
using namespace std::chrono_literals;

"encode"_bench([&] { return ser::to_binary(item); })
	.warmup(10ms).min_time(50ms).samples(16).bytes_per_iter(encoded.size())
	.baseline();

"decode"_bench([&] { return ser::from_binary<Item>(encoded); })
	.warmup(10ms).min_time(50ms).samples(16).bytes_per_iter(encoded.size())
	.run();

auto sort_b = "sort"_bench = [](size_t n) {
	auto v = make_unsorted(n);
	bench::resume_timing();
	std::sort(v.begin(), v.end());
	bench::pause_timing();
	return v.front();
};
sort_b.samples(16).items_per_iter(1000).unit("elem").run_paused(1000uz);
```

### Core Utilities
- `sus/time/time.hpp` — unified `spaceless::duration` (`std::chrono::duration<double>`) + `format_duration`, `format_duration_short`, `format_bytes`, `format_si`, `format_local_time`.
- `sus/core/scope_guard.hpp` — `SCOPE_EXIT`, `SCOPE_SUCC`, `SCOPE_FAIL`.
- `sus/time/stop_watch.hpp` — `stop_watch` / logging `timer` with RAII `pause_scope()` / `run_scope()`.
- `sus/time/rate_limit.hpp` — lock-free `rate_limited_counter`, `time_rate_limited_counter`, `exponential_rate_limiter`.
- `sus/math/math.hpp` — Neumaier compensated `accumulator`, `squared`, `cubed`.
- `sus/math/random.hpp` — `seed_seq`-seeded thread-local `mt19937` / `mt19937_64` and `get_random<T>(min, max)`.

---

## Small talk

This is my personal "missing from the STL" library. I want a single place with the parts I need so I can write toy projects without hunting down a bunch of extra libs. Even with modern import management, pulling in new deps can still be... not fun. This is also a way for me to learn and maybe give something back to open source.

It started in my other projects ([dicer](https://github.com/SpacelessL/dicer) and [big_rat](https://github.com/SpacelessL/big_rat)). Across my stuff I follow a simple rule: aim for the best code-performance / code-joy ratio. I decide what's necessary and what's not. A lot of great open source projects ship 10-50x more code (and sometimes 10x more hacks) to cover edge cases or squeeze a bit more perf that only a small slice of users will ever need. That is awesome and why they are great, but it takes a lot of time. On top of that, big open source libs carry historical baggage and wide compiler support needs, so they rarely get to rewrite or redesign APIs around newer C++ features (like `std::format`, ranges, `string_view`, and C++26 reflection). Since this is a personal project, I don't need to cover everything or support old/uncommon compilers. I can lean on modern C++ and break APIs when it helps.

I know myself: I lose interest quickly when things get tedious. If you're someone who can push projects to the limit, I'm jealous. This one is for me, so I do what makes me feel comfortable. Still, I think others might benefit: the code should stay relatively short and (hopefully) clean, so it's easier to read than the big popular ones. New learners might pick up a few ideas.

If I have time, I'll write a few notes on what I learned while building it -- both as a record for me and maybe a small learning resource for someone else.

## Roadmap

- [x] Reflection utilities (`sus/core/reflect.hpp`) & reflection enums (`sus/core/enum.hpp`)
- [x] Composable byte I/O pipelines (`sus/io/io.hpp`, `sus/io/any_stream.hpp`)
- [x] Reflection serialization (binary, JSON, text, CLI arguments) & unified `any<Spec>` (`sus/core/any.hpp`)
- [x] Crash handler & crash-durable async logging (`sus/diag/crash.hpp`, `sus/diag/logging.hpp`)
- [x] Inline live console, progress bars & color-scaled tables (`sus/io/console.hpp`, `sus/io/progress_bar.hpp`, `sus/io/table.hpp`)
- [x] Unit test framework (`sus/testing/test.hpp`) & benchmark framework (`sus/testing/benchmark.hpp`)
- [ ] Parallel computing (`sus::parallel`)
- [ ] Windows native build & test verification
- [ ] Optional Linux `perf_events` hardware counters in `sus/testing/benchmark.hpp`

## License

MIT License - see LICENSE file for details.
