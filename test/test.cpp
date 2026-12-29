#include "sus.hpp"
#include "sus/testing/test.hpp"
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
		ASSERT(setup_value == 42);
		ASSERT(!enum_flags_cast<Perm>("read |").has_value());
		ASSERT(!enum_flags_cast<Perm>("| read").has_value());
		ASSERT(enum_flags_cast<Perm>("read | write").value() == (Perm::read | Perm::write));
		ASSERT(!enum_cast<SmallUnscoped>(100).has_value());
		ASSERT(enum_cast<SmallUnscoped>(1).value() == sm_one);
		ASSERT(enum_flags_name(NoZeroFlags(0)) == "0");
		ASSERT(enum_flags_cast<NoZeroFlags>("0").value() == NoZeroFlags(0));
	}

	void test_scope_guard_and_math() {
		int sg_hits = 0;
		auto fn = [&] { ++sg_hits; };
		{
			auto g1 = scope_guard(fn);
			auto g2 = std::move(g1);
		}
		ASSERT(sg_hits == 1);

		accumulator<double> acc;
		acc += 1e16;
		acc += 1.0;
		acc += -1e16;
		ASSERT(static_cast<double>(acc) == approx(1.0));
		acc += std::numeric_limits<double>::infinity();
		ASSERT(std::isinf(static_cast<double>(acc)));

		rate_limited_counter rc;
		ASSERT(rc.update(std::numeric_limits<int64_t>::lowest(), 10).value().index == 1);
		ASSERT(!rc.update(std::numeric_limits<int64_t>::lowest() + 5, 10).has_value());
		ASSERT(rc.update(std::numeric_limits<int64_t>::lowest() + 10, 10).value().index == 2);

		int r1 = 10, r2 = 20;
		for (int& r : make_reference_range(r1, r2)) r += 1;
		ASSERT(r1 == 11);
		ASSERT(r2 == 21);

		static_assert(RangeOf<std::vector<int>, int>);
		static_assert(std::is_same_v<head_of_t<int, double>, int>);
		static_assert(std::is_same_v<tail_of_t<int, double>, double>);

		std::vector<int> iv = { 1, 2, 3, 4 };
		accumulator iacc(iv);
		static_assert(std::is_same_v<decltype(iacc), accumulator<double>>);
		ASSERT(static_cast<double>(iacc) == approx(10.0));

		auto sg_fn = [] {};
		using SG = decltype(scope_guard(sg_fn));
		static_assert(!std::is_copy_constructible_v<SG>);
		static_assert(std::is_move_constructible_v<SG>);
		using SGE = decltype(scope_guard_without_exception(sg_fn));
		static_assert(!std::is_copy_constructible_v<SGE>);

		auto rb = get_random<bool>(false, true);
		ASSERT(rb == false || rb == true);
		ASSERT(get_random<bool>(true, true) == true);
		auto rc_ch = get_random<char>('a', 'z');
		ASSERT(rc_ch >= 'a' && rc_ch <= 'z');
		auto rc16 = get_random<char16_t>(u'A', u'Z');
		ASSERT(rc16 >= u'A' && rc16 <= u'Z');
		auto rc32 = get_random<char32_t>(U'0', U'9');
		ASSERT(rc32 >= U'0' && rc32 <= U'9');
		auto r64 = get_random<uint64_t>(100, 200);
		ASSERT(r64 >= 100 && r64 <= 200);
		auto rd = get_random<double>(1.0, 2.0);
		ASSERT(rd >= 1.0 && rd <= 2.0);

		rate_limited_counter concurrent_rc;
		std::atomic_int wins{ 0 };
		std::atomic_bool go{ false };
		{
			std::vector<std::jthread> ths;
			for (int t = 0; t < 8; ++t) {
				ths.emplace_back([&] {
					while (!go.load(std::memory_order_acquire)) {}
					if (concurrent_rc.update(1000, 500).has_value())
						wins.fetch_add(1, std::memory_order_relaxed);
				});
			}
			go.store(true, std::memory_order_release);
		}
		ASSERT(wins.load() == 1);
	}

	void test_time_and_formatting() {
		auto ts = format_local_time(std::chrono::system_clock::now());
		ASSERT(ts.size() == 15);
		ASSERT(ts[8] == '-');
		std::string huge_fmt(200, 'X');
		ASSERT(format_local_time(std::chrono::system_clock::now(), huge_fmt.c_str()).empty());
		ASSERT(format_bytes(1536) == "1.50 KB");
		ASSERT(format_si(2500) == "2.50k");
		ASSERT(format_duration(std::chrono::duration<double>(125.0), 2, true) == "2m05s");
		ASSERT(format_duration(std::chrono::duration<double>(1e20), 2, true) == "1.00e+20s");
	}

	void test_mpsc_queue_safety() {
		mpsc_queue<ThrowOnZero> q(4);
		assert_throws<std::runtime_error>([&] { q.enqueue(0); });
		q.enqueue(42);
		ASSERT(q.try_dequeue().value().v == 42);
		assert_throws<assert_error>([] { (void)mpsc_queue<int>(1); });

		mpsc_queue<int> fq(2);
		ASSERT(fq.try_enqueue(1));
		ASSERT(fq.try_enqueue(2));
		ASSERT(!fq.try_enqueue(3));
		ASSERT(fq.try_dequeue().value() == 1);
		ASSERT(fq.try_enqueue(3));
	}

	void test_debug_macros_and_structural_diff() {
		int x = -1, y = 2;
		try {
			spaceless::detail::scoped_expect_throw et;
			ASSERT(x > y);
			ASSERT(false);
		}
		catch (const assert_error& e) {
			ASSERT(std::string_view(e.what()).find("-1 > 2") != std::string_view::npos);
		}

		Derived d1{ { 7, "alpha" }, 1.5 };
		Derived d2{ { 7, "beta" }, 2.5 };
		try {
			spaceless::detail::scoped_expect_throw et;
			ASSERT(d1 == d2);
			ASSERT(false);
		}
		catch (const assert_error& e) {
			std::string_view msg = e.what();
			ASSERT(msg.find(".tag:") != std::string_view::npos);
			ASSERT(msg.find(".score:") != std::string_view::npos);
			ASSERT(msg.find(".base_id:") == std::string_view::npos);
		}

		int calls = 0;
		auto bump = [&] { return ++calls; };
		ASSERT(bump() == 1);
		ASSERT(calls == 1);
		ASSERT(x < 0 && bump() == 2);
		ASSERT(calls == 2);

		std::vector<int> v{ 1, 2, 3 };
		ASSERT(sus_test_format_from_log_tu(v) == SHOW(v));
		static_assert(type_name<Packed>().ends_with("Packed"));
		ASSERT(SHOW_TYPE(x) == "type(x):\tint");
		ASSERT(DBG(std::string("temp_dbg_val")) == "temp_dbg_val");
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
		ASSERT(bw.write("abcdefgh").has_value());
		for (int i = 0; i < 5; ++i)
			ASSERT(bw.write(bw.data()).has_value());
		ASSERT(bw.size() == 8 * 32);

		FlakyWriter fw;
		{
			io::buffered_writer bfw(fw, 32);
			ASSERT(bfw.write("retry_me").has_value());
			ASSERT(!bfw.flush().has_value());
			ASSERT(bfw.pending().size() == 8);
			fw.fail = false;
			ASSERT(bfw.flush().has_value());
			ASSERT(fw.out == "retry_me");
		}
	}

	void test_files_and_pipelines() {
		static_assert(io::BufferedByteWriter<io::file_writer>);
		static_assert(io::ContiguousByteReader<io::file_reader>);

		auto tmp = platform::create_temp_file("sus_unit_", ".bin");
		ASSERT(tmp.handle.valid());
		SCOPE_EXIT([&] { std::filesystem::remove(tmp.path); });

		{
			auto w = io::file_writer::adopt(std::move(tmp.handle), 16);
			ASSERT(w.write("line1\nline2\r\nline3").has_value());
		}
		ASSERT(io::read_file_string(tmp.path).value() == "line1\nline2\r\nline3");

		{
			io::file_reader fin(tmp.path, 8);
			std::string line;
			ASSERT(io::read_line(fin, line).value() && line == "line1");
			ASSERT(io::read_line(fin, line).value() && line == "line2");
			ASSERT(io::read_line(fin, line).value() && line == "line3");
			ASSERT(!io::read_line(fin, line).value());
		}

		{
			io::file_writer unbuf_w(tmp.path, 0);
			ASSERT(unbuf_w.write("unbuffered_ok\nsecond").has_value());
			unbuf_w.close();
			io::file_reader unbuf_r(tmp.path, 0);
			std::string line;
			ASSERT(io::read_line(unbuf_r, line).value() && line == "unbuffered_ok");
			ASSERT(io::read_line(unbuf_r, line).value() && line == "second");
			ASSERT(!io::read_line(unbuf_r, line).value());
		}

		{
			auto fout = xor_enc(0x5A) | io::file_writer(tmp.path, 16);
			ASSERT(fout.write("standalone_io_pipe").has_value());
			ASSERT(fout.finish().has_value());

			auto fin = io::file_reader(tmp.path, 16) | xor_dec(0x5A);
			ASSERT(io::read_all_string(fin).value() == "standalone_io_pipe");
		}

		io::string_writer sw;
		auto& sw_ref = (io::identity_adaptor() | sw);
		ASSERT(&sw_ref == &sw);
		io::any_writer aw{ io::writer_ref(sw) };
		ASSERT(aw.write("via_ref").has_value());
		ASSERT(sw.str() == "via_ref");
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
		ASSERT(ldl.size() == 2);
		ASSERT(ldl.front() == 1.5L);
		ASSERT(ldl.back() == 2.25L);

		ASSERT(ser::from_binary<BoolEnum>(ser::to_binary(BoolEnum::on).value()).value() == BoolEnum::on);

		Derived d{ { 7, "base_ok" }, 9.5 };
		auto db = ser::to_binary(d, { .embed_schema = true }).value();
		ASSERT(ser::from_binary<Derived>(db).value() == d);
		ASSERT(ser::read_binary_schema(db).has_value());
		ASSERT(ser::from_json<Derived>(ser::to_json(d).value()).value() == d);
		ASSERT(std::format("{}", d).find("base_id: 7") != std::string::npos);

		auto ri = make_rich();
		ASSERT(ser::from_binary<RichItem>(ser::to_binary(ri, { .embed_schema = true }).value()).value() == ri);
		ASSERT(ser::from_json<RichItem>(ser::to_json(ri, { .pretty = true }).value()).value() == ri);

		std::vector<std::byte> trunc_pkt = {
			std::byte('S'), std::byte('U'), std::byte('S'), std::byte('B'),
			std::byte(1), std::byte(0),
			std::byte(0x80), std::byte(0x80), std::byte(0x80), std::byte(0x60),
		};
		ASSERT(ser::from_binary<std::string>(trunc_pkt).error().code == ser::errc::eof);

		std::pair<std::string, std::string> bigp{ std::string(100, 'a'), std::string(100, 'b') };
		auto bigp_bin = ser::to_binary(bigp).value();
		ASSERT(ser::from_binary<decltype(bigp)>(bigp_bin, { .max_allocation_bytes = 150 }).error().code == ser::errc::limit_exceeded);
	}

	void test_json_and_text_strictness() {
		using Var = std::variant<int, std::string>;
		ASSERT(std::get<std::string>(ser::from_json<Var>(R"({"value":"rev","index":1})").value()) == "rev");
		ASSERT(!ser::from_json<int>("01").has_value());
		ASSERT(!ser::from_json<double>("1.").has_value());
		ASSERT(!ser::from_json<double>(".5").has_value());
		ASSERT(!ser::from_json<Packed>(R"({"a":1,"b":2,"ignored":+})").has_value());
		ASSERT(!ser::from_json<Var>(R"({"index":0,"value":1,})").has_value());
		ASSERT(!ser::from_json<std::string>(R"("\uDC00")").has_value());
		ASSERT(ser::from_json<NoZeroFlags>(ser::to_json(NoZeroFlags(0)).value()).value() == NoZeroFlags(0));

		assert_throws<std::format_error>([] { (void)std::format("{}", ser::as_json(std::numeric_limits<double>::quiet_NaN())); });
		ASSERT(ser::to_text(std::string("a\x1b""b")) == R"("a\x1bb")");

		auto saved_pipe = ser::write(std::string("owned_temp_for_pipe")) | ser::json();
		ASSERT((std::move(saved_pipe) | ser::to_string()).value() == "\"owned_temp_for_pipe\"");
	}

	void test_stream_pipelines_and_any() {
		auto ri = make_rich();
		auto tmp = platform::create_temp_file("sus_ser_", ".bin");
		tmp.handle.reset();
		SCOPE_EXIT([&] { std::filesystem::remove(tmp.path); });

		ASSERT((ser::write(ri) | ser::binary() | xor_enc(0x33) | io::buffered(32) | io::file_writer(tmp.path)).has_value());
		auto ri2 = (io::file_reader(tmp.path) | io::buffered(32) | xor_dec(0x33) | ser::binary() | ser::read<RichItem>()).value();
		ASSERT(ri == ri2);

		for (ser::any_format fmt : { ser::any_format(ser::binary()), ser::any_format(ser::json()) }) {
			{
				ser::any_serializer s(fmt, io::file_writer(tmp.path));
				ASSERT(s.write(ri).has_value());
				ASSERT(s.finish().has_value());
			}
			{
				ser::any_deserializer dec(fmt, io::file_reader(tmp.path));
				ASSERT(dec.read<RichItem>().value() == ri);
			}
		}

		spaceless::any<> sa = ns_alpha::State{ 11 };
		spaceless::any<> sb = ns_beta::State{ "beta" };
		ASSERT(sa.type_name() == "ns_alpha::State");
		ASSERT(sb.type_name() == "ns_beta::State");
		ASSERT(ser::from_binary<spaceless::any<>>(ser::to_binary(sa).value()).value() == sa);
		ASSERT(ser::from_json<spaceless::any<>>(ser::to_json(sb).value()).value() == sb);

		register_any_type<CustomWireId>();
		ASSERT(ser::from_json<spaceless::any<>>(R"({"$type":"sus.test.custom.v1","$value":{"v":55}})").value().as<CustomWireId>() == CustomWireId{ 55 });

		spaceless::any<> self = std::string("self_assign_long_string_payload_for_heap");
		self = self.as<std::string>();
		ASSERT(self.as<std::string>() == "self_assign_long_string_payload_for_heap");

		spaceless::any<move_only> ua;
		ua.emplace<MoveOnlyWire>(88);
		auto ua_bin = ser::to_binary(ua).value();
		ASSERT(ser::from_binary<spaceless::any<move_only>>(ua_bin).value().as<MoveOnlyWire>().x == 88);
		ASSERT(!ser::from_binary<spaceless::any<>>(ua_bin).has_value());

		spaceless::any<> rich_any = ri;
		ASSERT(ser::from_binary<spaceless::any<>>(ser::to_binary(rich_any).value()).value().as<RichItem>() == ri);
		ASSERT(ser::from_json<spaceless::any<>>(ser::to_json(rich_any).value()).value().as<RichItem>() == ri);
		ASSERT(ser::from_json<spaceless::any<>>(ser::to_json(rich_any, { .pretty = true }).value()).value().as<RichItem>() == ri);
		ASSERT(ser::to_text(rich_any) == ser::to_text(ri));

		using IntMap = std::map<int, std::string>;
		IntMap imap = { { 1, "one" }, { 2, "two" } };
		spaceless::any<> map_any = imap;
		ASSERT(ser::from_binary<spaceless::any<>>(ser::to_binary(map_any).value()).value().as<IntMap>() == imap);
		ASSERT(ser::from_json<spaceless::any<>>(ser::to_json(map_any).value()).value().as<IntMap>() == imap);

		spaceless::any<> nested_any;
		nested_any.emplace<spaceless::any<>>(ns_alpha::State{ 42 });
		ASSERT(ser::from_binary<spaceless::any<>>(ser::to_binary(nested_any).value()).value().as<spaceless::any<>>().as<ns_alpha::State>() == ns_alpha::State{ 42 });
		ASSERT(ser::from_json<spaceless::any<>>(ser::to_json(nested_any).value()).value().as<spaceless::any<>>().as<ns_alpha::State>() == ns_alpha::State{ 42 });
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
		ASSERT(arg::parse<CliCfg>(sv).value() == cfg);

		CliCfg ov = cfg;
		std::vector<std::string_view> ov_args = { "-p=7777", "BuildCmd", "-j=16" };
		ASSERT(arg::parse_overlay(ov, ov_args).has_value());
		ASSERT(ov.port == 7777);
		ASSERT(std::get<BuildCmd>(ov.cmd).jobs == 16);
		ASSERT(std::get<BuildCmd>(ov.cmd).file == "-weird.cpp");
		std::vector<std::string_view> huge_dur = { "--timeout=10000000000s", "run" };
		ASSERT(!arg::parse<CliCfg>(huge_dur).has_value());
	}

	void bench_binary_rich_item() {
		using namespace spaceless::bench::literals;
		using namespace std::chrono_literals;
		auto ri = make_rich();
		auto encoded = ser::to_binary(ri).value();

		"encode"_bench([&] { return ser::to_binary(ri); })
			.warmup(10ms).min_time(50ms).samples(8).bytes_per_iter(encoded.size())
			.baseline();
		"decode"_bench([&] { return ser::from_binary<RichItem>(encoded); })
			.warmup(10ms).min_time(50ms).samples(8).bytes_per_iter(encoded.size())
			.run();
	}
};

struct [[=ut::tag("console"), =ut::serial]] console_and_progress_tests : ut::suite<console_and_progress_tests> {
	console::init_option prev_opts;

	void setup() { prev_opts = console::options(); }
	void teardown() { console::set_options(prev_opts); }

	void test_ansi_styling_and_truncation() {
		console::style st = console::style{}.fg(console::color::cyan).bold();
		std::string styled_str = std::format("{}", console::styled("hello", st, console::mode::always));
		ASSERT(console::strip_ansi(styled_str) == "hello");
		ASSERT(console::visible_width(styled_str) == 5);
		ASSERT(console::visible_width("├─ ████░") == 8);
		std::string trunc = console::truncate(styled_str, 3);
		ASSERT(console::strip_ansi(trunc) == "hel");
		ASSERT(trunc.ends_with(console::reset_sgr));

		auto saved_styled = console::styled(std::string("owned_temp_styled_string_payload"), st, console::mode::always);
		ASSERT(console::strip_ansi(std::format("{}", saved_styled)) == "owned_temp_styled_string_payload");
		std::string self_alias = "alias_me";
		console::append_styled(self_alias, self_alias, st, console::mode::always);
		ASSERT(console::strip_ansi(self_alias) == "alias_mealias_me");

		std::string osc8 = "\033]8;;https://example.com\033\\abcdef\033]8;;\033\\";
		std::string osc8_trunc = console::truncate(osc8, 3);
		ASSERT(console::strip_ansi(osc8_trunc) == "abc");
		ASSERT(osc8_trunc.find("\033]8;;\033\\") != std::string::npos);
	}

	void test_progress_hierarchy_and_safety() {
		console::set_options({ .color = console::mode::never, .unicode = console::mode::always, .live = console::mode::never });

		auto pb = std::make_shared<progress_bar>(std::chrono::seconds(100));
		pb->set_range(0, 100);
		auto sp = pb->sub(50);
		sp->set_range(0, 10);
		sp->set(5);
		ASSERT(sp->value() == 5.0);
		ASSERT(pb->value() == 25.0);
		sp->set_range(3, 3);
		sp->add(1);
		ASSERT(std::isfinite(pb->value()));
		pb->set_text("job");
		ASSERT(pb->text() == "job");

		auto prog = make_progress("Download", 100.0, { .unit = progress_unit::bytes, .log_on_finish = false });
		auto sub1 = prog->sub(50.0, "shard-0");
		auto sub2 = prog->sub(50.0, "shard-1");
		sub1->set_range(0.0, 50.0);
		sub2->set_range(0.0, 50.0);
		sub1->add(25.0);
		sub2->add(50.0);
		auto snap = prog->snapshot();
		ASSERT(snap.value == 75.0);
		ASSERT(snap.children.size() == 2);

		std::vector<std::string> rendered;
		render_progress_snapshot(snap, {}, 100, 0, true, rendered);
		ASSERT(rendered.size() == 3);
		ASSERT(rendered[0].find("Download") != std::string::npos);
		ASSERT(rendered[1].find("shard-0") != std::string::npos);
		ASSERT(rendered[2].find("shard-1") != std::string::npos);

		sub2->finish();
		rendered.clear();
		render_progress_snapshot(prog->snapshot(), {}, 100, 1, true, rendered);
		ASSERT(rendered.size() == 2);

		prog->pause();
		ASSERT(prog->paused());
		prog->resume();
		ASSERT(!prog->paused());
		prog->finish("all done");
		ASSERT(prog->state() == progress_state::finished);
		ASSERT(format_progress_summary(prog->snapshot()).find("finished") != std::string::npos);

		std::vector<int> nums = { 1, 2, 3, 4 };
		int sum = 0;
		for (int n : progress_range(nums, "sum", { .log_on_finish = false }))
			sum += n;
		ASSERT(sum == 10);

		progress_ptr moved_bar;
		{
			auto v1 = progress_range(nums, "moved", { .log_on_finish = false });
			auto v2 = std::move(v1);
			moved_bar = v2.bar();
			for (int n : v2) {
				if (n == 2) break;
			}
		}
		ASSERT(moved_bar->state() == progress_state::cancelled);

		progress_bar stack_parent;
		assert_throws<std::bad_weak_ptr>([&] { (void)stack_parent.sub(1.0); });

		const progress_bar const_pb;
		ASSERT(const_pb.snapshot().fraction == 0.0);

		progress_snapshot weird;
		weird.value = std::numeric_limits<double>::quiet_NaN();
		weird.fraction = std::numeric_limits<double>::quiet_NaN();
		progress_theme huge_theme;
		huge_theme.bar_width = 1'000'000;
		ASSERT(!format_progress_line(weird, huge_theme, 80, 0, false, true).empty());

		auto indet = make_progress("indet", 10.0, { .indeterminate = true, .log_on_finish = false });
		ASSERT(indet->indeterminate());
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
		ASSERT(conc_parent->value() == approx(conc_child->value()));

		progress_group grp({ .unit = progress_unit::bytes, .log_on_finish = false });
		auto g1 = grp.add("task-a", 10.0);
		auto g2 = grp.add_spinner("task-b");
		ASSERT(g1->unit() == progress_unit::bytes);
		ASSERT(g2->indeterminate());
		std::weak_ptr<progress_bar> w1 = g1.shared();
		g1 = progress_ptr();
		ASSERT(!w1.expired());
		grp.finish_all();
		ASSERT(w1.expired());
		ASSERT(g2->done());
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
		ASSERT(last_tick == 2);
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
		ASSERT(colored.find("\033[38;2;80;220;120m") != std::string::npos);
		ASSERT(colored.find("\033[38;2;245;245;245m") != std::string::npos);
		ASSERT(colored.find("\033[38;2;240;85;85m") != std::string::npos);
		ASSERT(console::strip_ansi(colored) == plain);
		ASSERT(plain.find("-10.0") != std::string::npos);
		ASSERT(plain.find("same") != std::string::npos);

		std::string md = std::format("{:m}", tbl);
		ASSERT(md.find("| Metric") != std::string::npos);
		ASSERT(md.find("|---") != std::string::npos);
	}

	void test_csv_roundtrip_and_reflection() {
		table t({ "name", "val", "note" });
		t.add_row("a,b", table::cell(12.5), "say \"hi\"");
		t.add_row("plain", table::cell(-4.0), "ok");

		io::string_writer sw;
		ASSERT(t.write_csv(sw).has_value());
		ASSERT(sw.str() == std::format("{:csv}", t));
		ASSERT(sw.str().find("\"a,b\"") != std::string::npos);
		ASSERT(sw.str().find("\"say \"\"hi\"\"\"") != std::string::npos);

		io::span_reader sr(io::as_bytes(sw.str()));
		auto parsed = table::from_csv(sr).value();
		ASSERT(parsed.headers().size() == 3);
		ASSERT(parsed.row_count() == 2);
		ASSERT(parsed.at(0, 0).text == "a,b");
		ASSERT(parsed.at(0, 1).value.value() == approx(12.5));
		ASSERT(parsed.at(0, 2).text == "say \"hi\"");
		ASSERT(parsed.at(1, 1).value.value() == approx(-4.0));

		std::vector<Derived> items = {
			Derived{ { 1, "one" }, 9.5 },
			Derived{ { 2, "two" }, 4.25 },
		};
		auto reflected = table::from_rows(items);
		ASSERT(reflected.headers().size() == 3);
		ASSERT(reflected.headers()[0] == "base_id");
		ASSERT(reflected.headers()[1] == "tag");
		ASSERT(reflected.headers()[2] == "score");
		ASSERT(reflected.at(0, 0).value.value() == approx(1.0));
		ASSERT(reflected.at(1, 1).text == "two");
		ASSERT(reflected.at(1, 2).value.value() == approx(4.25));
	}
};

struct BaseCliOpts {
	[[=arg::short_name('v'), =arg::desc("Verbose base flag")]] bool verbose = false;
	[[=arg::desc("Base retries")]] int retries = 3;
};

struct DerivedCliOpts : BaseCliOpts {
	[[=arg::desc("Derived name")]] std::string name = "app";
	bool operator == (const DerivedCliOpts&) const = default;
};

struct ReadSpec {
	int value() const noexcept;
};

struct ReadWriteSpec : ReadSpec {
	void put(int v);
	void put(std::string_view s);
};

struct MoveOnlyReadWriteSpec : move_only, ReadWriteSpec {};
struct ImmovableReadWriteSpec : immovable, ReadWriteSpec {};

struct PinnedBox {
	int v = 0;
	explicit PinnedBox(int init) : v(init) {}
	PinnedBox(const PinnedBox&) = delete;
	PinnedBox(PinnedBox&&) = delete;
	PinnedBox& operator = (const PinnedBox&) = delete;
	PinnedBox& operator = (PinnedBox&&) = delete;
	int value() const noexcept { return v; }
	void put(int x) { v += x; }
	void put(std::string_view s) { v += static_cast<int>(s.size()); }
};

struct SmallBox {
	int v = 0;
	int value() const noexcept { return v; }
	void put(int x) { v += x; }
	void put(std::string_view s) { v += static_cast<int>(s.size()); }
};

struct BigBox {
	std::array<uint64_t, 16> pad{};
	int v = 10;
	int value() const noexcept { return v; }
	void put(int x) { v += x * 2; }
	void put(std::string_view s) { v += static_cast<int>(s.size()) * 2; }
};

struct MoveOnlyBox {
	std::unique_ptr<int> p;
	int value() const noexcept { return p ? *p : 0; }
	void put(int x) { *p += x; }
	void put(std::string_view s) { *p += static_cast<int>(s.size()); }
};

struct SimpleWriterSpec : move_only {
	io::status write(std::span<const std::byte>);
	io::status write(std::string_view);
	io::status flush();
};

struct [[=ut::tag("reflect")]] reflect_ut_bench_tests : ut::suite<reflect_ut_bench_tests> {
	void test_any_spec_and_refs() {
		static_assert(std::is_copy_constructible_v<spaceless::any<>>);
		static_assert(alignof(spaceless::any<>) == alignof(void*));
		static_assert(sizeof(spaceless::any<>) == spaceless::any<>::sbo_size + sizeof(void*));
		static_assert(sizeof(spaceless::any<copyable, 0>) == 2 * sizeof(void*));
		static_assert(sizeof(spaceless::any<ReadWriteSpec&>) == 2 * sizeof(void*));
		static_assert(sizeof(io::writer_ref) == 2 * sizeof(void*));
		static_assert(sizeof(io::reader_ref) == 2 * sizeof(void*));
		static_assert(alignof(spaceless::any<copyable, 32, 16>) == 16);
		static_assert(sizeof(spaceless::any<copyable, 32, 16>) == spaceless::any<copyable, 32, 16>::sbo_size + sizeof(void*));
		static_assert(!std::is_copy_constructible_v<spaceless::any<move_only>>);
		static_assert(std::is_move_constructible_v<spaceless::any<move_only>>);
		static_assert(!std::is_copy_constructible_v<spaceless::any<immovable>>);
		static_assert(!std::is_move_constructible_v<spaceless::any<immovable>>);
		static_assert(!std::is_move_assignable_v<spaceless::any<immovable>>);
		static_assert(!std::is_move_constructible_v<spaceless::any<ImmovableReadWriteSpec>>);
		static_assert(std::is_copy_constructible_v<spaceless::any<ReadWriteSpec>>);
		static_assert(!std::is_copy_constructible_v<spaceless::any<MoveOnlyReadWriteSpec>>);
		static_assert(Models<SmallBox, ReadWriteSpec>);
		static_assert(Models<BigBox, ReadWriteSpec>);
		static_assert(Models<MoveOnlyBox, MoveOnlyReadWriteSpec>);
		static_assert(!Models<int, ReadWriteSpec>);
		static_assert(Models<io::string_writer, SimpleWriterSpec>);
		static_assert(!Models<SmallBox, SimpleWriterSpec>);

		SmallBox sb{ 5 };
		spaceless::any<ReadWriteSpec&> ref = sb;
		ASSERT(ref.has_value());
		ref->put(10);
		ref->put("abc");
		ASSERT(ref->value() == 18);
		ASSERT(sb.v == 18);

		spaceless::any<const ReadWriteSpec&> cref = ref;
		ASSERT(cref->value() == 18);
		auto can_put = []<typename H>() consteval { return requires(H& h) { h->put(1); }; };
		static_assert(can_put.template operator()<decltype(ref)>());
		static_assert(!can_put.template operator()<decltype(cref)>());

		spaceless::any<ReadWriteSpec> own = SmallBox{ 1 };
		ASSERT(own.has_value());
		ASSERT(own.is<SmallBox>());
		own->put(4);
		own->put("xy");
		ASSERT(own->value() == 7);

		spaceless::any<ReadWriteSpec> copy = own;
		copy->put(10);
		ASSERT(own->value() == 7);
		ASSERT(copy->value() == 17);

		const auto& cown = own;
		static_assert(!can_put.template operator()<const spaceless::any<ReadWriteSpec>>());
		ASSERT(cown->value() == 7);

		spaceless::any<ReadWriteSpec> heap_own = BigBox{};
		heap_own->put(5);
		heap_own->put("hi");
		ASSERT(heap_own->value() == 24);
		spaceless::any<ReadWriteSpec> heap_copy = heap_own;
		heap_copy->put(1);
		ASSERT(heap_own->value() == 24);
		ASSERT(heap_copy->value() == 26);

		spaceless::any<ReadWriteSpec&> from_own = heap_own;
		from_own->put(3);
		ASSERT(heap_own.as<BigBox>().v == 30);

		spaceless::any<MoveOnlyReadWriteSpec> uown;
		uown.emplace<MoveOnlyBox>(std::make_unique<int>(50));
		uown->put(7);
		uown->put("123");
		ASSERT(uown->value() == 60);
		spaceless::any<MoveOnlyReadWriteSpec> umoved = std::move(uown);
		ASSERT(!uown.has_value());
		ASSERT(umoved->value() == 60);

		io::string_writer sw;
		spaceless::any<SimpleWriterSpec&> w = sw;
		ASSERT(w->write("hello ").has_value());
		ASSERT(w->write(io::as_bytes("world")).has_value());
		ASSERT(w->flush().has_value());
		ASSERT(sw.str() == "hello world");

		spaceless::any<ImmovableReadWriteSpec> pinned(std::in_place_type<PinnedBox>, 100);
		ASSERT(pinned.has_value());
		ASSERT(pinned.raw_ptr() >= static_cast<const void*>(&pinned)
			&& pinned.raw_ptr() < static_cast<const void*>(&pinned + 1));
		pinned->put(20);
		pinned->put("abc");
		ASSERT(pinned->value() == 123);
		spaceless::any<const ImmovableReadWriteSpec&> cpinned = pinned;
		ASSERT(cpinned->value() == 123);

		spaceless::any<immovable> imm(std::in_place_type<PinnedBox>, 7);
		ASSERT(imm.as<PinnedBox>().v == 7);

		spaceless::any<move_only> heap_pinned;
		heap_pinned.emplace<PinnedBox>(42);
		spaceless::any<move_only> moved_pinned = std::move(heap_pinned);
		ASSERT(!heap_pinned.has_value());
		ASSERT(moved_pinned.as<PinnedBox>().v == 42);
	}
	void test_reflect_utilities_and_cli_inheritance() {
		static_assert(reflect::is_specialization_of<std::optional<int>, ^^std::optional>());
		static_assert(reflect::is_specialization_of<std::vector<double>, ^^std::vector>());
		static_assert(reflect::is_specialization_of<std::array<int, 4>, ^^std::array>());
		static_assert(reflect::is_specialization_of<std::chrono::milliseconds, ^^std::chrono::duration>());
		static_assert(!reflect::is_specialization_of<int, ^^std::optional>());
		static_assert(reflect::is_std_type<std::string>());
		static_assert(!reflect::is_std_type<Derived>());
		static_assert(reflect::field_count<Derived>() == 3);
		static_assert(reflect::has_fields<Derived>());
		static_assert(!reflect::has_virtual_base<Derived>());
		static_assert(reflect::qualified_name_of<ns_alpha::State>() == "ns_alpha::State");
		static_assert(reflect::has_annotation<CustomWireId, ser::type_id>());
		static_assert(reflect::annotation<CustomWireId, ser::type_id>()->name == std::string_view("sus.test.custom.v1"));

		Derived a{ { 1, "abc" }, 2.5 };
		Derived b{ { 1, "abc" }, 2.5 };
		Derived c{ { 1, "xyz" }, 2.5 };
		ASSERT(reflect::struct_equal(a, b));
		ASSERT(!reflect::struct_equal(a, c));

		std::vector<std::string> names;
		reflect::for_each_member(a, [&](std::string_view n, const auto&) {
			names.emplace_back(n);
		});
		ASSERT(names.size() == 3);
		ASSERT(names[0] == "base_id" && names[1] == "tag" && names[2] == "score");

		size_t enum_cnt = 0;
		reflect::for_each_enumerator<Perm>([&]<std::meta::info>() { ++enum_cnt; });
		ASSERT(enum_cnt == 4);

		std::vector<std::string_view> argv = { "-v", "--retries", "7", "--name", "demo" };
		auto parsed = arg::parse<DerivedCliOpts>(argv);
		ASSERT(parsed.has_value());
		ASSERT(parsed->verbose);
		ASSERT(parsed->retries == 7);
		ASSERT(parsed->name == "demo");
	}

	void test_p2996_exception_assertions_and_case_guard() {
		assert_throws([] { throw std::runtime_error("boom"); });
		assert_throws<std::invalid_argument>([] { throw std::invalid_argument("bad"); });
		assert_nothrow([] { return 1 + 1; });

		bool caught_wrong_type = false;
		try {
			spaceless::detail::scoped_expect_throw et;
			assert_throws<std::invalid_argument>([] { throw std::runtime_error("wrong"); });
		}
		catch (const assert_error& e) {
			caught_wrong_type = true;
			std::string_view msg = e.what();
			ASSERT(msg.find("invalid_argument") != std::string_view::npos);
			ASSERT(msg.find("wrong") != std::string_view::npos);
		}
		ASSERT(caught_wrong_type);

		{
			ut::case_guard outer("outer");
			ut::case_guard inner("val={}", 42);
			ASSERT(1 + 1 == 2);
		}

		std::filesystem::path pa = "/tmp/a/b";
		std::filesystem::path pb = "/tmp/a/c";
		bool path_diff_ok = false;
		try {
			spaceless::detail::scoped_expect_throw et;
			ASSERT(pa == pb);
		}
		catch (const assert_error& e) {
			std::string_view msg = e.what();
			path_diff_ok = msg.find("[0][0]") == std::string_view::npos;
		}
		ASSERT(path_diff_ok);

		struct PlainInner { int k; };
		struct PlainOuter { PlainInner in; std::string tag; };
		ASSERT(reflect::struct_equal(PlainOuter{ { 7 }, "ok" }, PlainOuter{ { 7 }, "ok" }));
		ASSERT(!reflect::struct_equal(PlainOuter{ { 7 }, "ok" }, PlainOuter{ { 8 }, "ok" }));

		io::span_reader sr_lines("first\r\nsecond\nlast");
		std::string lbuf;
		ASSERT(io::read_line(sr_lines, lbuf).value());
		ASSERT(lbuf == "first");
		ASSERT(io::read_line(sr_lines, lbuf).value());
		ASSERT(lbuf == "second");
		ASSERT(io::read_line(sr_lines, lbuf).value());
		ASSERT(lbuf == "last");
		ASSERT(!io::read_line(sr_lines, lbuf).value());
		sr_lines.consume(999);
		ASSERT(sr_lines.remaining() == 0);

		io::span_reader br_src("alpha\nbeta\r\ngamma");
		auto br_lines = br_src | io::buffered(8);
		ASSERT(io::read_line(br_lines, lbuf).value() && lbuf == "alpha");
		ASSERT(io::read_line(br_lines, lbuf).value() && lbuf == "beta");
		ASSERT(io::read_line(br_lines, lbuf).value() && lbuf == "gamma");
		ASSERT(!io::read_line(br_lines, lbuf).value());
		br_lines.consume(999);
		ASSERT(br_lines.available() == 0);

		ut::resume_timing();
		ut::pause_timing();
	}

	void test_benchmark_upgrade_and_baseline() {
		using namespace spaceless::bench::literals;
		using namespace std::chrono_literals;

		ASSERT(format_duration_short(duration{ 5e-8 }) == "50.00 ns");
		ASSERT(format_duration_short(duration{ 2.5e-5 }) == "25.00 us");
		ASSERT(format_duration_short(duration{ 0.0125 }) == "12.50 ms");
		ASSERT(format_duration_short(duration{ 2.5 }) == "2.50 s");

		const int ci = 7;
		int mi = 3;
		double d = 1.5;
		std::string s = "bench";
		bench::do_not_optimize(ci);
		bench::do_not_optimize(mi);
		bench::do_not_optimize(d);
		bench::do_not_optimize(s);
		bench::do_not_optimize(42);
		bench::do_not_optimize(std::make_unique<int>(99));

		auto r_setup = bench::measure_with_setup(
			[](size_t iters) {
				std::vector<int> v(iters, 5);
				return v;
			},
			[](std::vector<int>& v, size_t i) {
				v[i] += 1;
				return v[i];
			},
			{ .warmup = 2ms, .min_time = 10ms, .samples = 6 },
			"setup_vec"
		);
		ASSERT(r_setup.samples == 6);
		ASSERT(r_setup.median >= duration::zero());
		ASSERT(r_setup.mad >= duration::zero());
		ASSERT(r_setup.iqr >= duration::zero());

		auto arith = "arith"_bench = []<typename T>(int k) {
			volatile T x = static_cast<T>(k);
			return x * static_cast<T>(3) + static_cast<T>(1);
		};
		arith.warmup(2ms).min_time(10ms).samples(6);
		auto r_base = arith.baseline<int>(7);
		auto r_other = arith.run<int64_t>(7);
		ASSERT(r_base.name == "arith<int>(7)");
		ASSERT(r_other.name == "arith<long>(7)" || r_other.name.starts_with("arith<"));

		auto move_only = ("move_only"_bench = [p = std::make_unique<int>(5)](int k) {
			return std::make_unique<int>(*p + k);
		}).warmup(1ms).min_time(5ms).samples(4);
		auto r_mo = move_only.run(2);
		ASSERT(r_mo.name == "move_only(2)");
		ASSERT(r_mo.samples == 4);

		auto r_inline = "inline_zero"_bench([] {
			volatile int x = 4;
			return x + 1;
		}).warmup(2ms).min_time(10ms).samples(6).run();
		ASSERT(r_inline.name == "inline_zero");

		auto paused_b = "paused_sort"_bench = [](size_t n) {
			std::vector<int> v(n);
			for (size_t i = 0; i < n; ++i) v[i] = static_cast<int>(n - i);
			ut::resume_timing();
			std::sort(v.begin(), v.end());
			ut::pause_timing();
			return v.front();
		};
		auto r_paused = paused_b
			.warmup(2ms).min_time(10ms).samples(6).items_per_iter(256).unit("elem")
			.run_paused(256uz);
		ASSERT(r_paused.name == "paused_sort(256)");
		ASSERT(r_paused.median > duration::zero());
		ASSERT(!r_paused.timer_bias);

		auto r_tiny_paused = "tiny_paused"_bench([] {
			ut::resume_timing();
			volatile int x = 1;
			int y = x + 1;
			ut::pause_timing();
			return y;
		}).warmup(0ms).min_time(5ms).samples(4).run_paused();
		ASSERT(r_tiny_paused.timer_bias);
		auto bias_tbl = bench::results_to_table(std::span(&r_tiny_paused, 1)).render({ .color = console::mode::never });
		ASSERT(bias_tbl.find("[timer-bias]") != std::string::npos);

		std::vector<bench::result> pair_res = { r_base, r_other };
		auto tbl = bench::results_to_table(pair_res, {}, 0);
		ASSERT(tbl.row_count() == 2);
		auto rendered = tbl.render({ .color = console::mode::never });
		ASSERT(rendered.find("Speedup") != std::string::npos);
		ASSERT(rendered.find("1.00x") != std::string::npos);

		auto tmp = platform::create_temp_file("sus_bench_base_");
		ASSERT(tmp.handle.valid());
		tmp.handle.reset();
		SCOPE_EXIT([&] { std::filesystem::remove(tmp.path); });

		ASSERT(bench::save_baseline(tmp.path, pair_res).has_value());
		auto loaded = bench::load_baseline(tmp.path);
		ASSERT(loaded.has_value());
		ASSERT(loaded->size() == 2);
		ASSERT((*loaded)[0].name == r_base.name);

		auto dt = bench::diff_table(pair_res, *loaded);
		ASSERT(dt.row_count() == 2);
		ASSERT(dt.render({ .color = console::mode::never }).find("Delta (%)") != std::string::npos);

		std::vector<int> vals(100, 3);
		auto r_items = "batch100"_bench([&] {
			int sum = 0;
			for (int x : vals) sum += x;
			return sum;
		}).warmup(2ms).min_time(10ms).samples(6).bytes_per_iter(vals.size() * sizeof(int)).items_per_iter(vals.size()).unit("elem").run();
		ASSERT(r_items.items_per_iter == 100);
		ASSERT(r_items.unit == "elem");
		ASSERT(!r_items.short_sample);
		auto items_tbl = bench::results_to_table(std::span(&r_items, 1)).render({ .color = console::mode::never });
		ASSERT(items_tbl.find("Rate") != std::string::npos);
		ASSERT(items_tbl.find("/elem") != std::string::npos);
		ASSERT(items_tbl.find("elem/s") != std::string::npos);

		auto r_cold = "cold_tiny"_bench([] {
			int x = 1;
			return x + 1;
		}).warmup(0ms).samples(4).min_iters(1).cold_cache().run();
		ASSERT(r_cold.iterations_per_sample == 1);
		ASSERT(r_cold.short_sample);
		auto cold_tbl = bench::results_to_table(std::span(&r_cold, 1)).render({ .color = console::mode::never });
		ASSERT(cold_tbl.find("[short]") != std::string::npos);

		assert_throws<std::runtime_error>([] {
			"throws"_bench([]() -> int {
				ut::resume_timing();
				throw std::runtime_error("bench_fail");
			}).warmup(0ms).samples(1).run_paused();
		});
		auto r_after = "after_throw"_bench([] {
			volatile int x = 2;
			return x + 3;
		}).warmup(1ms).min_time(5ms).samples(4).run();
		ASSERT(r_after.samples == 4);
		ASSERT(r_after.median > duration::zero());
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
		ASSERT(sl_ptr->flushed >= 1);
		ASSERT(sl_ptr->count >= 400);
		ASSERT(sw.str().find("mt_3_99") != std::string::npos);
		ASSERT(sw.str().find("rl_0") != std::string::npos);
		ASSERT(sw.str().find("rl_1") == std::string::npos);
		ASSERT(sw.str().find("rl_4") != std::string::npos);
		ASSERT(sw.str().find("rl_6") == std::string::npos);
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
