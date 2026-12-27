#include "sus.hpp"
#include "sus/test.hpp"
#include "sus/internal/mpsc_queue.hpp"

#include <array>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

std::string sus_test_format_from_log_tu(const std::vector<int>& v);

using namespace spaceless;

namespace {

enum class [[=bit_flags]] Perm : uint8_t { none = 0, read = 1, write = 2, exec = 4 };
using PermAlias = Perm;
enum class [[=bit_flags]] NoZeroFlags : uint8_t { a = 1, b = 2 };
enum SmallUnscoped { sm_zero = 0, sm_one = 1 };
enum class BoolEnum : bool { off = false, on = true };

struct Base {
	int base_id = 0;
	std::string tag;
	bool operator == (const Base&) const = default;
};

struct [[=ser::formattable]] Derived : Base {
	double score = 0.0;
	bool operator == (const Derived&) const = default;
};

struct Packed {
	uint32_t a = 0;
	uint32_t b = 0;
	bool operator == (const Packed&) const = default;
};

struct RefStruct {
	uint64_t& ref;
};

struct BitfieldStruct {
	uint32_t a : 4;
	uint32_t b : 28;
};

struct RichItem {
	int id = 0;
	std::string name;
	std::vector<std::byte> bytes;
	std::set<int> tags;
	std::map<int, std::string> labels;
	std::variant<int, std::string> payload{ 0 };
	std::optional<Packed> opt;
	bool operator == (const RichItem&) const = default;
};

struct MoveOnlyWire {
	int x = 0;
	MoveOnlyWire() = default;
	explicit MoveOnlyWire(int v) : x(v) {}
	MoveOnlyWire(const MoveOnlyWire&) = delete;
	MoveOnlyWire(MoveOnlyWire&&) noexcept = default;
	MoveOnlyWire& operator = (MoveOnlyWire&&) noexcept = default;
};

struct BuildCmd {
	[[=arg::short_name('j')]] int jobs = 4;
	[[=arg::positional]] std::string file;
	bool operator == (const BuildCmd&) const = default;
};

struct [[=ser::rename("run")]] RunCmd {
	std::string target;
	bool operator == (const RunCmd&) const = default;
};

struct CliCfg {
	std::variant<BuildCmd, RunCmd> cmd;
	bool color = true;
	[[=arg::short_name('p')]] int port = 8080;
	[[=arg::env("SUS_TEST_ENV_SECRET")]] std::string secret = "def";
	std::chrono::nanoseconds timeout{ 5000 };
	bool operator == (const CliCfg&) const = default;
};

struct ThrowOnZero {
	int v = 0;
	ThrowOnZero(int x) : v(x) {
		if (x == 0) throw std::runtime_error("ctor_boom");
	}
	ThrowOnZero(ThrowOnZero&&) noexcept = default;
	ThrowOnZero& operator = (ThrowOnZero&&) noexcept = default;
};

struct FlakyWriter {
	bool fail = true;
	std::string out;
	io::status write(std::span<const std::byte> b) {
		if (fail) return std::unexpected(io::errc::io_error);
		out.append(reinterpret_cast<const char*>(b.data()), b.size());
		return {};
	}
	io::status flush() noexcept { return {}; }
	io::status finish() noexcept { return {}; }
};

struct ReentrantSyncLogger : logger {
	int count = 0;
	int flushed = 0;
	void log(const log_record&) noexcept override {
		++count;
		LOG(info)("reentrant_sync_msg");
	}
	void flush() noexcept override { ++flushed; }
};

template<typename W>
struct XorWriter {
	W inner;
	std::byte key;
	io::status write(std::span<const std::byte> bytes) {
		std::vector<std::byte> tmp(bytes.size());
		for (size_t i = 0; i < bytes.size(); ++i) tmp[i] = bytes[i] ^ key;
		return inner.write(tmp);
	}
	io::status write(std::string_view sv) { return write(io::as_bytes(sv)); }
	io::status flush() { return inner.flush(); }
	io::status finish() { return inner.finish(); }
};

template<typename R>
struct XorReader {
	R inner;
	std::byte key;
	io::result<size_t> read_some(std::span<std::byte> buf) {
		auto got = inner.read_some(buf);
		if (!got) return got;
		for (size_t i = 0; i < *got; ++i) buf[i] ^= key;
		return got;
	}
	io::status read_exact(std::span<std::byte> buf) { return io::read_exact_from(*this, buf); }
};

auto xor_enc(uint8_t k) {
	return io::make_adaptor([k](auto&& w) {
		return XorWriter<io::stored_stream_t<decltype(w)>>{ std::forward<decltype(w)>(w), std::byte(k) };
	});
}

auto xor_dec(uint8_t k) {
	return io::make_adaptor([k](auto&& r) {
		return XorReader<io::stored_stream_t<decltype(r)>>{ std::forward<decltype(r)>(r), std::byte(k) };
	});
}

}

namespace ns_alpha {
struct State { int x = 0; bool operator == (const State&) const = default; };
}
namespace ns_beta {
struct State { std::string s; bool operator == (const State&) const = default; };
}
struct [[=ser::type_id("sus.test.custom.v1")]] CustomWireId {
	int v = 0;
	bool operator == (const CustomWireId&) const = default;
};

template<>
struct spaceless::ser::codec<MoveOnlyWire> {
	using wire_type = int;
	static int to_wire(const MoveOnlyWire& m) { return m.x; }
	static MoveOnlyWire from_wire(int v) { return MoveOnlyWire(v); }
};

namespace {

struct [[=ut::tag("core")]] enum_and_core_tests : ut::suite<enum_and_core_tests> {
	int setup_value = 0;

	void setup() { setup_value = 42; }
	void teardown() { setup_value = -1; }

	void helper(int v) { setup_value = v; }

	void test_enum_reflection() {
		static_assert(is_bit_flags_v<PermAlias>);
		static_assert(is_bit_flags_v<const Perm>);
		static_assert(enum_type_name<PermAlias>() == "Perm");
		CHECK(setup_value == 42);
		CHECK(!enum_flags_cast<Perm>("read |").has_value());
		CHECK(!enum_flags_cast<Perm>("| read").has_value());
		CHECK(enum_flags_cast<Perm>("read | write").value() == (Perm::read | Perm::write));
		CHECK(!enum_cast<SmallUnscoped>(100).has_value());
		CHECK(enum_cast<SmallUnscoped>(1).value() == sm_one);
		CHECK(enum_flags_name(NoZeroFlags(0)) == "0");
		CHECK(enum_flags_cast<NoZeroFlags>("0").value() == NoZeroFlags(0));
	}

	void test_scope_guard_and_math() {
		int sg_hits = 0;
		auto fn = [&] { ++sg_hits; };
		{
			auto g1 = scope_guard(fn);
			auto g2 = std::move(g1);
		}
		CHECK(sg_hits == 1);

		accumulator<double> acc;
		acc += 1e16;
		acc += 1.0;
		acc += -1e16;
		CHECK(static_cast<double>(acc) == approx(1.0));
		acc += std::numeric_limits<double>::infinity();
		CHECK(std::isinf(static_cast<double>(acc)));

		rate_limited_counter rc;
		CHECK(rc.update(std::numeric_limits<int64_t>::lowest(), 10).value().index == 1);
		CHECK(!rc.update(std::numeric_limits<int64_t>::lowest() + 5, 10).has_value());
		CHECK(rc.update(std::numeric_limits<int64_t>::lowest() + 10, 10).value().index == 2);

		int r1 = 10, r2 = 20;
		for (int& r : make_reference_range(r1, r2)) r += 1;
		CHECK(r1 == 11);
		CHECK(r2 == 21);
	}

	void test_time_and_formatting() {
		auto ts = format_local_time(std::chrono::system_clock::now());
		CHECK(ts.size() == 15);
		CHECK(ts[8] == '-');
		std::string huge_fmt(200, 'X');
		CHECK(format_local_time(std::chrono::system_clock::now(), huge_fmt.c_str()).empty());
		CHECK(format_bytes(1536) == "1.50 KB");
		CHECK(format_si(2500) == "2.50k");
		CHECK(format_duration(std::chrono::duration<double>(125.0), 2, true) == "2m05s");
		CHECK(format_duration(std::chrono::duration<double>(1e20), 2, true) == "1.00e+20s");
	}

	void test_mpsc_queue_safety() {
		mpsc_queue<ThrowOnZero> q(4);
		CHECK_THROWS_AS(q.enqueue(0), std::runtime_error);
		q.enqueue(42);
		CHECK(q.try_dequeue().value().v == 42);
		CHECK_THROWS_AS(mpsc_queue<int>(1), assert_error);

		mpsc_queue<int> fq(2);
		CHECK(fq.try_enqueue(1));
		CHECK(fq.try_enqueue(2));
		CHECK(!fq.try_enqueue(3));
		CHECK(fq.try_dequeue().value() == 1);
		CHECK(fq.try_enqueue(3));
	}

	void test_debug_macros_and_structural_diff() {
		int x = -1, y = 2;
		try {
			spaceless::detail::scoped_expect_throw et;
			ASSERT(x > y);
			CHECK(false);
		}
		catch (const assert_error& e) {
			CHECK(std::string_view(e.what()).find("-1 > 2") != std::string_view::npos);
		}

		Derived d1{ { 7, "alpha" }, 1.5 };
		Derived d2{ { 7, "beta" }, 2.5 };
		try {
			spaceless::detail::scoped_expect_throw et;
			ASSERT(d1 == d2);
			CHECK(false);
		}
		catch (const assert_error& e) {
			std::string_view msg = e.what();
			CHECK(msg.find(".tag:") != std::string_view::npos);
			CHECK(msg.find(".score:") != std::string_view::npos);
			CHECK(msg.find(".base_id:") == std::string_view::npos);
		}

		int calls = 0;
		auto bump = [&] { return ++calls; };
		ASSERT(bump() == 1);
		CHECK(calls == 1);
		ASSERT(x < 0 && bump() == 2);
		CHECK(calls == 2);

		std::vector<int> v{ 1, 2, 3 };
		CHECK(sus_test_format_from_log_tu(v) == SHOW(v));
		static_assert(type_name<Packed>().ends_with("Packed"));
		CHECK(SHOW_TYPE(x) == "type(x):\tint");
		CHECK(DBG(std::string("temp_dbg_val")) == "temp_dbg_val");
	}
};

struct [[=ut::tag("io")]] io_tests : ut::suite<io_tests> {
	void test_buffer_and_flaky_writer() {
		static_assert(io::BufferedByteWriter<io::buffered_writer<io::file_writer>>);
		static_assert(io::ContiguousByteReader<io::buffered_reader<io::file_reader>>);
		static_assert(!std::constructible_from<io::any_writer, io::string_writer&>);
		static_assert(!std::constructible_from<io::any_reader, io::span_reader&>);
		static_assert(std::constructible_from<io::any_writer, io::writer_ref>);
		static_assert(std::constructible_from<io::any_reader, io::reader_ref>);

		io::buffer_writer bw;
		REQUIRE(bw.write("abcdefgh").has_value());
		for (int i = 0; i < 5; ++i)
			REQUIRE(bw.write(bw.data()).has_value());
		CHECK(bw.size() == 8 * 32);

		FlakyWriter fw;
		{
			io::buffered_writer bfw(fw, 32);
			REQUIRE(bfw.write("retry_me").has_value());
			CHECK(!bfw.flush().has_value());
			CHECK(bfw.pending().size() == 8);
			fw.fail = false;
			REQUIRE(bfw.flush().has_value());
			CHECK(fw.out == "retry_me");
		}
	}

	void test_files_and_pipelines() {
		static_assert(io::BufferedByteWriter<io::file_writer>);
		static_assert(io::ContiguousByteReader<io::file_reader>);

		auto tmp = platform::create_temp_file("sus_unit_", ".bin");
		REQUIRE(tmp.handle.valid());
		SCOPE_EXIT([&] { std::filesystem::remove(tmp.path); });

		{
			auto w = io::file_writer::adopt(std::move(tmp.handle), 16);
			REQUIRE(w.write("line1\nline2\r\nline3").has_value());
		}
		CHECK(io::read_file_string(tmp.path).value() == "line1\nline2\r\nline3");

		{
			io::file_reader fin(tmp.path, 8);
			std::string line;
			CHECK(io::read_line(fin, line).value() && line == "line1");
			CHECK(io::read_line(fin, line).value() && line == "line2");
			CHECK(io::read_line(fin, line).value() && line == "line3");
			CHECK(!io::read_line(fin, line).value());
		}

		{
			io::file_writer unbuf_w(tmp.path, 0);
			REQUIRE(unbuf_w.write("unbuffered_ok\nsecond").has_value());
			unbuf_w.close();
			io::file_reader unbuf_r(tmp.path, 0);
			std::string line;
			CHECK(io::read_line(unbuf_r, line).value() && line == "unbuffered_ok");
			CHECK(io::read_line(unbuf_r, line).value() && line == "second");
			CHECK(!io::read_line(unbuf_r, line).value());
		}

		{
			auto fout = xor_enc(0x5A) | io::file_writer(tmp.path, 16);
			REQUIRE(fout.write("standalone_io_pipe").has_value());
			REQUIRE(fout.finish().has_value());

			auto fin = io::file_reader(tmp.path, 16) | xor_dec(0x5A);
			CHECK(io::read_all_string(fin).value() == "standalone_io_pipe");
		}

		io::string_writer sw;
		auto& sw_ref = (io::identity_adaptor() | sw);
		CHECK(&sw_ref == &sw);
		io::any_writer aw{ io::writer_ref(sw) };
		REQUIRE(aw.write("via_ref").has_value());
		CHECK(sw.str() == "via_ref");
	}
};

struct [[=ut::tag("ser")]] serialize_tests : ut::suite<serialize_tests> {
	RichItem make_rich() {
		return RichItem{ 42, "hi", { std::byte(1), std::byte(2) }, { 3, 4 }, { { 10, "ten" } }, std::string("ok"), Packed{ 5, 6 } };
	}

	void test_binary_and_reflection() {
		static_assert(!ser::is_bitwise_serializable<RefStruct>());
		static_assert(!ser::is_bitwise_serializable<BitfieldStruct>());
		static_assert(!ser::is_bitwise_serializable<long double>());
		static_assert(!ser::is_bitwise_serializable<SmallUnscoped>());
		static_assert(!ser::is_bitwise_serializable<BoolEnum>());
		static_assert(!ser::is_bitwise_serializable<std::array<int, 0>>());
		static_assert(ser::is_bitwise_serializable<Packed>());

		std::array<int, 0> zarr{};
		(void)ser::from_binary<std::array<int, 0>>(ser::to_binary(zarr).value()).value();

		std::vector<long double> ldv{ 1.5L, 2.25L };
		auto ldl = ser::from_binary<std::list<long double>>(ser::to_binary(ldv).value()).value();
		CHECK(ldl.size() == 2);
		CHECK(ldl.front() == 1.5L);
		CHECK(ldl.back() == 2.25L);

		CHECK(ser::from_binary<BoolEnum>(ser::to_binary(BoolEnum::on).value()).value() == BoolEnum::on);

		Derived d{ { 7, "base_ok" }, 9.5 };
		auto db = ser::to_binary(d, { .embed_schema = true }).value();
		CHECK(ser::from_binary<Derived>(db).value() == d);
		CHECK(ser::read_binary_schema(db).has_value());
		CHECK(ser::from_json<Derived>(ser::to_json(d).value()).value() == d);
		CHECK(std::format("{}", d).find("base_id: 7") != std::string::npos);

		auto ri = make_rich();
		CHECK(ser::from_binary<RichItem>(ser::to_binary(ri, { .embed_schema = true }).value()).value() == ri);
		CHECK(ser::from_json<RichItem>(ser::to_json(ri, { .pretty = true }).value()).value() == ri);

		std::vector<std::byte> trunc_pkt = {
			std::byte('S'), std::byte('U'), std::byte('S'), std::byte('B'),
			std::byte(1), std::byte(0),
			std::byte(0x80), std::byte(0x80), std::byte(0x80), std::byte(0x60),
		};
		CHECK(ser::from_binary<std::string>(trunc_pkt).error().code == ser::errc::eof);

		std::pair<std::string, std::string> bigp{ std::string(100, 'a'), std::string(100, 'b') };
		auto bigp_bin = ser::to_binary(bigp).value();
		CHECK(ser::from_binary<decltype(bigp)>(bigp_bin, { .max_allocation_bytes = 150 }).error().code == ser::errc::limit_exceeded);
	}

	void test_json_and_text_strictness() {
		using Var = std::variant<int, std::string>;
		CHECK(std::get<std::string>(ser::from_json<Var>(R"({"value":"rev","index":1})").value()) == "rev");
		CHECK(!ser::from_json<int>("01").has_value());
		CHECK(!ser::from_json<double>("1.").has_value());
		CHECK(!ser::from_json<double>(".5").has_value());
		CHECK(!ser::from_json<Packed>(R"({"a":1,"b":2,"ignored":+})").has_value());
		CHECK(!ser::from_json<Var>(R"({"index":0,"value":1,})").has_value());
		CHECK(!ser::from_json<std::string>(R"("\uDC00")").has_value());
		CHECK(ser::from_json<NoZeroFlags>(ser::to_json(NoZeroFlags(0)).value()).value() == NoZeroFlags(0));

		CHECK_THROWS_AS((void)std::format("{}", ser::as_json(std::numeric_limits<double>::quiet_NaN())), std::format_error);
		CHECK(ser::to_text(std::string("a\x1b""b")) == R"("a\x1bb")");

		auto saved_pipe = ser::write(std::string("owned_temp_for_pipe")) | ser::json();
		CHECK((std::move(saved_pipe) | ser::to_string()).value() == "\"owned_temp_for_pipe\"");
	}

	void test_stream_pipelines_and_any() {
		auto ri = make_rich();
		auto tmp = platform::create_temp_file("sus_ser_", ".bin");
		tmp.handle.reset();
		SCOPE_EXIT([&] { std::filesystem::remove(tmp.path); });

		REQUIRE((ser::write(ri) | ser::binary() | xor_enc(0x33) | io::buffered(32) | io::file_writer(tmp.path)).has_value());
		auto ri2 = (io::file_reader(tmp.path) | io::buffered(32) | xor_dec(0x33) | ser::binary() | ser::read<RichItem>()).value();
		CHECK(ri == ri2);

		for (ser::any_format fmt : { ser::any_format(ser::binary()), ser::any_format(ser::json()) }) {
			{
				ser::any_serializer s(fmt, io::file_writer(tmp.path));
				REQUIRE(s.write(ri).has_value());
				REQUIRE(s.finish().has_value());
			}
			{
				ser::any_deserializer dec(fmt, io::file_reader(tmp.path));
				CHECK(dec.read<RichItem>().value() == ri);
			}
		}

		spaceless::any sa = ns_alpha::State{ 11 };
		spaceless::any sb = ns_beta::State{ "beta" };
		CHECK(sa.type_name() == "ns_alpha::State");
		CHECK(sb.type_name() == "ns_beta::State");
		CHECK(ser::from_binary<spaceless::any>(ser::to_binary(sa).value()).value() == sa);
		CHECK(ser::from_json<spaceless::any>(ser::to_json(sb).value()).value() == sb);

		register_any_type<CustomWireId>();
		CHECK(ser::from_json<spaceless::any>(R"({"$type":"sus.test.custom.v1","$value":{"v":55}})").value().as<CustomWireId>() == CustomWireId{ 55 });

		spaceless::any self = std::string("self_assign_long_string_payload_for_heap");
		self = self.as<std::string>();
		CHECK(self.as<std::string>() == "self_assign_long_string_payload_for_heap");

		unique_any ua;
		ua.emplace<MoveOnlyWire>(88);
		auto ua_bin = ser::to_binary(ua).value();
		CHECK(ser::from_binary<unique_any>(ua_bin).value().as<MoveOnlyWire>().x == 88);
		CHECK(!ser::from_binary<spaceless::any>(ua_bin).has_value());
	}

	void test_cli_roundtrip() {
		CliCfg cfg;
		cfg.cmd = BuildCmd{ 8, "-weird.cpp" };
		cfg.color = false;
		cfg.port = 9090;
		cfg.secret = "my_secret";
		cfg.timeout = std::chrono::nanoseconds(15000);
		auto argv = ser::to_argv(cfg);
		std::vector<std::string_view> sv(argv.begin(), argv.end());
		CHECK(arg::parse<CliCfg>(sv).value() == cfg);

		CliCfg ov = cfg;
		std::vector<std::string_view> ov_args = { "-p=7777", "BuildCmd", "-j=16" };
		REQUIRE(arg::parse_overlay(ov, ov_args).has_value());
		CHECK(ov.port == 7777);
		CHECK(std::get<BuildCmd>(ov.cmd).jobs == 16);
		CHECK(std::get<BuildCmd>(ov.cmd).file == "-weird.cpp");
		std::vector<std::string_view> huge_dur = { "--timeout=10000000000s", "run" };
		CHECK(!arg::parse<CliCfg>(huge_dur).has_value());
	}

	void bench_binary_rich_item() {
		auto ri = make_rich();
		auto encoded = ser::to_binary(ri).value();
		measure([&] { do_not_optimize(ser::to_binary(ri)); }, { .warmup_time = 0.01, .min_time = 0.05, .samples = 8, .bytes_per_iter = encoded.size() }, "encode");
		measure([&] { do_not_optimize(ser::from_binary<RichItem>(encoded)); }, { .warmup_time = 0.01, .min_time = 0.05, .samples = 8, .bytes_per_iter = encoded.size() }, "decode");
	}
};

struct [[=ut::tag("console"), =ut::serial]] console_and_progress_tests : ut::suite<console_and_progress_tests> {
	console::init_option prev_opts;

	void setup() { prev_opts = console::options(); }
	void teardown() { console::set_options(prev_opts); }

	void test_ansi_styling_and_truncation() {
		console::style st = console::style{}.fg(console::color::cyan).bold();
		std::string styled_str = std::format("{}", console::styled("hello", st, console::mode::always));
		CHECK(console::strip_ansi(styled_str) == "hello");
		CHECK(console::visible_width(styled_str) == 5);
		CHECK(console::visible_width("├─ ████░") == 8);
		std::string trunc = console::truncate(styled_str, 3);
		CHECK(console::strip_ansi(trunc) == "hel");
		CHECK(trunc.ends_with(console::reset_sgr));

		auto saved_styled = console::styled(std::string("owned_temp_styled_string_payload"), st, console::mode::always);
		CHECK(console::strip_ansi(std::format("{}", saved_styled)) == "owned_temp_styled_string_payload");
		std::string self_alias = "alias_me";
		console::append_styled(self_alias, self_alias, st, console::mode::always);
		CHECK(console::strip_ansi(self_alias) == "alias_mealias_me");

		std::string osc8 = "\033]8;;https://example.com\033\\abcdef\033]8;;\033\\";
		std::string osc8_trunc = console::truncate(osc8, 3);
		CHECK(console::strip_ansi(osc8_trunc) == "abc");
		CHECK(osc8_trunc.find("\033]8;;\033\\") != std::string::npos);
	}

	void test_progress_hierarchy_and_safety() {
		console::set_options({ .color = console::mode::never, .unicode = console::mode::always, .live = console::mode::never });

		auto pb = std::make_shared<progress_bar>(100.0);
		pb->set_range(0, 100);
		auto sp = pb->sub(50);
		sp->set_range(0, 10);
		sp->set(5);
		CHECK(sp->value() == 5.0);
		CHECK(pb->value() == 25.0);
		sp->set_range(3, 3);
		sp->add(1);
		CHECK(std::isfinite(pb->value()));
		pb->set_text("job");
		CHECK(pb->text() == "job");

		auto prog = make_progress("Download", 100.0, { .unit = progress_unit::bytes, .log_on_finish = false });
		auto sub1 = prog->sub(50.0, "shard-0");
		auto sub2 = prog->sub(50.0, "shard-1");
		sub1->set_range(0.0, 50.0);
		sub2->set_range(0.0, 50.0);
		sub1->add(25.0);
		sub2->add(50.0);
		auto snap = prog->snapshot();
		CHECK(snap.value == 75.0);
		CHECK(snap.children.size() == 2);

		std::vector<std::string> rendered;
		render_progress_snapshot(snap, {}, 100, 0, true, rendered);
		CHECK(rendered.size() == 3);
		CHECK(rendered[0].find("Download") != std::string::npos);
		CHECK(rendered[1].find("shard-0") != std::string::npos);
		CHECK(rendered[2].find("shard-1") != std::string::npos);

		sub2->finish();
		rendered.clear();
		render_progress_snapshot(prog->snapshot(), {}, 100, 1, true, rendered);
		CHECK(rendered.size() == 2);

		prog->pause();
		CHECK(prog->paused());
		prog->resume();
		CHECK(!prog->paused());
		prog->finish("all done");
		CHECK(prog->state() == progress_state::finished);
		CHECK(format_progress_summary(prog->snapshot()).find("finished") != std::string::npos);

		std::vector<int> nums = { 1, 2, 3, 4 };
		int sum = 0;
		for (int n : progress_range(nums, "sum", { .log_on_finish = false }))
			sum += n;
		CHECK(sum == 10);

		progress_ptr moved_bar;
		{
			auto v1 = progress_range(nums, "moved", { .log_on_finish = false });
			auto v2 = std::move(v1);
			moved_bar = v2.bar();
			for (int n : v2) {
				if (n == 2) break;
			}
		}
		CHECK(moved_bar->state() == progress_state::cancelled);

		progress_bar stack_parent;
		CHECK_THROWS_AS((void)stack_parent.sub(1.0), std::bad_weak_ptr);

		const progress_bar const_pb;
		CHECK(const_pb.snapshot().fraction == 0.0);

		progress_snapshot weird;
		weird.value = std::numeric_limits<double>::quiet_NaN();
		weird.fraction = std::numeric_limits<double>::quiet_NaN();
		progress_theme huge_theme;
		huge_theme.bar_width = 1'000'000;
		CHECK(!format_progress_line(weird, huge_theme, 80, 0, false, true).empty());

		auto indet = make_progress("indet", 10.0, { .indeterminate = true, .log_on_finish = false });
		CHECK(indet->indeterminate());
		indet->finish();

		auto conc_parent = std::make_shared<progress_bar>();
		conc_parent->set_range(0.0, 100.0);
		auto conc_child = conc_parent->sub(100.0, "c");
		conc_child->set_range(0.0, 100.0);
		{
			std::jthread t1([&] { for (int i = 1; i <= 100; ++i) conc_child->set(static_cast<double>(i)); });
			std::jthread t2([&] { for (int i = 100; i >= 1; --i) conc_child->set(static_cast<double>(i)); });
			std::jthread t3([&] {
				for (int i = 0; i < 50; ++i) {
					conc_parent->pause();
					conc_parent->resume();
				}
			});
		}
		CHECK(conc_parent->value() == approx(conc_child->value()));

		progress_group grp({ .unit = progress_unit::bytes, .log_on_finish = false });
		auto g1 = grp.add("task-a", 10.0);
		auto g2 = grp.add_spinner("task-b");
		CHECK(g1->unit() == progress_unit::bytes);
		CHECK(g2->indeterminate());
		std::weak_ptr<progress_bar> w1 = g1.shared();
		g1 = progress_ptr();
		CHECK(!w1.expired());
		grp.finish_all();
		CHECK(w1.expired());
		CHECK(g2->done());
	}

	void test_live_slot_reentrancy_and_state() {
		auto inner_slot = std::make_shared<console::live_slot>(console::create_live_slot());
		auto outer_slot = console::create_live_slot([inner_slot](int, std::vector<std::string>&) {});
		inner_slot.reset();
		outer_slot.close();

		console::set_options({ .color = console::mode::never, .unicode = console::mode::never, .live = console::mode::always, .synchronized_output = false, .width_override = 80 });
		int last_tick = 0;
		auto mut_slot = console::create_live_slot([tick = 0, &last_tick](int, std::vector<std::string>& lines) mutable {
			last_tick = ++tick;
			lines.push_back(std::to_string(last_tick));
		});
		console::refresh_live();
		console::refresh_live();
		CHECK(last_tick == 2);
		mut_slot.close();
	}
};

struct [[=ut::tag("table")]] table_tests : ut::suite<table_tests> {
	void test_cells_borders_and_color_scales() {
		table tbl;
		auto r0 = tbl.add_row();
		r0["Metric"] = "fast";
		r0["Delta (%)"] = -10.0;
		r0["Score"] = 95.0;

		auto r1 = tbl.add_row();
		r1["Metric"] = io::as_bytes("same");
		r1["Delta (%)"] = 0.0;

		auto r2 = tbl.add_row();
		r2["Metric"] = "slow";
		r2["Delta (%)"] = 20.0;
		r2["Score"] = 10.0;

		tbl.set_column_precision("Delta (%)", 1);
		tbl.add_color_scale({ "Delta (%)" }, color_scale::diverging(0.0));
		tbl.add_color_scale({ "Score" }, color_scale::red_to_green());

		std::string colored = std::format("{:c}", tbl);
		std::string plain = std::format("{:p}", tbl);
		CHECK(colored.find("\033[38;2;80;220;120m") != std::string::npos);
		CHECK(colored.find("\033[38;2;245;245;245m") != std::string::npos);
		CHECK(colored.find("\033[38;2;240;85;85m") != std::string::npos);
		CHECK(console::strip_ansi(colored) == plain);
		CHECK(plain.find("-10.0") != std::string::npos);
		CHECK(plain.find("same") != std::string::npos);

		std::string md = std::format("{:m}", tbl);
		CHECK(md.find("| Metric") != std::string::npos);
		CHECK(md.find("|---") != std::string::npos);
	}

	void test_csv_roundtrip_and_reflection() {
		table t({ "name", "val", "note" });
		t.add_row("a,b", table::cell(12.5), "say \"hi\"");
		t.add_row("plain", table::cell(-4.0), "ok");

		io::string_writer sw;
		REQUIRE(t.write_csv(sw).has_value());
		CHECK(sw.str() == std::format("{:csv}", t));
		CHECK(sw.str().find("\"a,b\"") != std::string::npos);
		CHECK(sw.str().find("\"say \"\"hi\"\"\"") != std::string::npos);

		io::span_reader sr(io::as_bytes(sw.str()));
		auto parsed = table::from_csv(sr).value();
		REQUIRE(parsed.headers().size() == 3);
		REQUIRE(parsed.row_count() == 2);
		CHECK(parsed.at(0, 0).text == "a,b");
		CHECK(parsed.at(0, 1).value.value() == approx(12.5));
		CHECK(parsed.at(0, 2).text == "say \"hi\"");
		CHECK(parsed.at(1, 1).value.value() == approx(-4.0));

		std::vector<Derived> items = {
			Derived{ { 1, "one" }, 9.5 },
			Derived{ { 2, "two" }, 4.25 },
		};
		auto reflected = table::from_rows(items);
		REQUIRE(reflected.headers().size() == 3);
		CHECK(reflected.headers()[0] == "base_id");
		CHECK(reflected.headers()[1] == "tag");
		CHECK(reflected.headers()[2] == "score");
		CHECK(reflected.at(0, 0).value.value() == approx(1.0));
		CHECK(reflected.at(1, 1).text == "two");
		CHECK(reflected.at(1, 2).value.value() == approx(4.25));
	}
};

struct [[=ut::tag("logging"), =ut::serial]] logging_tests : ut::suite<logging_tests> {
	void test_multithreaded_and_rate_limit() {
		auto sl = std::make_unique<ReentrantSyncLogger>();
		auto* sl_ptr = sl.get();
		logging::register_sync_logger(std::move(sl));

		static io::string_writer sw;
		logging::register_logger(log_sink() | log_format_single_line() | io::buffered() | sw);

		std::vector<std::jthread> threads;
		for (int t = 0; t < 4; ++t) {
			threads.emplace_back([t] {
				for (int i = 0; i < 100; ++i)
					LOG(info)("mt_{}_{}", t, i);
			});
		}
		threads.clear();

		for (int i = 0; i < 10; ++i)
			LOG(info, every(2), first(3))("rl_{}", i);

		logging::flush();
		CHECK(sl_ptr->flushed >= 1);
		CHECK(sl_ptr->count >= 400);
		CHECK(sw.str().find("mt_3_99") != std::string::npos);
		CHECK(sw.str().find("rl_0") != std::string::npos);
		CHECK(sw.str().find("rl_1") == std::string::npos);
		CHECK(sw.str().find("rl_4") != std::string::npos);
		CHECK(sw.str().find("rl_6") == std::string::npos);
	}
};

}

#if !defined(_WIN32)
static int run_crash_subtest(const char* exe, const char* child_flag, const char* expected_banner) {
	auto dir = std::filesystem::temp_directory_path() / ("sus_ctest_" + std::to_string(::getpid()));
	std::filesystem::remove_all(dir);
	std::filesystem::create_directories(dir);

	pid_t pid = ::fork();
	if (pid == 0) {
		(void)::freopen("/dev/null", "w", stderr);
		::execl(exe, exe, child_flag, dir.c_str(), nullptr);
		::_exit(127);
	}
	int status = 0;
	(void)::waitpid(pid, &status, 0);

	std::string log_content;
	for (const auto& entry : std::filesystem::directory_iterator(dir)) {
		if (entry.path().extension() == ".log")
			log_content = io::read_file_string(entry.path()).value_or("");
	}
	std::filesystem::remove_all(dir);

	size_t p_pre = log_content.find("pre_crash_9");
	size_t p_ban = log_content.find(expected_banner);
	size_t p_cb = log_content.find("on_crash_cb_ok");
	if (p_pre == std::string::npos || p_ban == std::string::npos || p_cb == std::string::npos || !(p_pre < p_ban && p_ban < p_cb)) {
		std::fprintf(stderr, "Crash test failed for %s:\n%s\n", expected_banner, log_content.c_str());
		return 1;
	}
	return 0;
}
#endif

int main(int argc, char** argv) {
	if (argc == 3 && (std::string_view(argv[1]) == "--child-segv" || std::string_view(argv[1]) == "--child-term")) {
		bool is_segv = std::string_view(argv[1]) == "--child-segv";
		std::filesystem::current_path(argv[2]);
		init(argc, argv, {
			.logging_option = { .flags = logging::init_option::use_default_file_logger, .level = log_level::info },
			.crash_option = {
				.flags = crash::init_option::catch_signals | crash::init_option::catch_terminate | crash::init_option::flush_logs | crash::init_option::print_stacktrace,
				.dump_path = {},
				.on_crash = [](const crash_info&) {
					LOG(error)("on_crash_cb_ok");
					logging::flush();
				},
			},
		});
		for (int i = 0; i < 10; ++i)
			LOG(info)("pre_crash_{}", i);
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
		if (is_segv) ::raise(SIGSEGV);
		else throw std::runtime_error("terminate_boom");
		return 0;
	}

#if !defined(_WIN32)
	if (argc == 2 && std::string_view(argv[1]) == "--run-crash-segv")
		return run_crash_subtest(argv[0], "--child-segv", "=== CRASH: SIGSEGV ===");
	if (argc == 2 && std::string_view(argv[1]) == "--run-crash-terminate")
		return run_crash_subtest(argv[0], "--child-term", "terminate_boom");
#endif

	init(argc, argv, {
		.logging_option = { .flags = logging::init_option::none, .level = log_level::info },
		.crash_option = { .flags = crash::init_option::none, .dump_path = {}, .on_crash = {} },
	});

	return ut::run(argc, argv);
}
