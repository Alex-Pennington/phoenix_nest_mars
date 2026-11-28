// rx_log (docs/api.md): the receive event log, read as greybeard-ale's
// tools/rx_events.py writes it (docs/rx-events.md), passed on, never written.
// Every line here is made up.
#include "../src/station_view.h"
#include "radio_calls_fixture.h"

using namespace rc;

static std::string ln(const std::string& t, const std::string& stream, const std::string& event,
                      const std::string& extra = "") {
    return R"({"t":")" + t + R"(","stream":")" + stream + R"(","src":"capture","event":")" + event + "\"" + extra +
           "}\n";
}

static std::vector<std::string> ts(const pna::JsonValue& v) {
    std::vector<std::string> out;
    for (auto& l : sub(v, "lines").arr) out.push_back(str(l, "t"));
    return out;
}

int main() {
    Scratch s("pna_rx_log");
    auto core = make_core(s.dir);
    fs::path gale = s.dir / "gale";
    fs::path rx = gale / "modem-rx", fb = s.dir / "local/modem-rx", cap = s.dir / "captures";
    pna::sv::Paths p;
    p.gale_dir = gale.string();
    p.captures = cap.string();
    pna::sv::set_paths(p);

    // No folder: not available, never an error.
    pna::JsonValue v = parsed(api(*core, R"({"cmd":"rx_log"})"));
    CHECK(okv(v) && has(v, "available") && !bl(v, "available") && contains(str(v, "why"), "modem-rx"));
    CHECK(sub(v, "lines").arr.empty());
    v = parsed(api(*core, R"({"cmd":"rx_log","ref":"20991230T000000Z#110A.1"})"));
    CHECK(okv(v) && !bl(v, "available"));

    // Two days in the default folder (GALE-DIR/modem-rx).
    const std::string r1 = "20991230T235950Z#110A.1";
    write(rx / "rx-20991230.jsonl",
          ln("2099-12-30T23:59:50.000Z", "rsp2:scan:1", "heard", R"(,"ref":")" + r1 + "\"") +
              ln("2099-12-30T23:59:58.000Z", "rsp2:scan:1", "decoded",
                 R"(,"waveform":"110A","mode":"600L","quality_db":17.2,"eom":true,"bytes":45,"sha256":"fedcba9876543210","result":"UNVERIFIED","why":"decoded; the content check runs next","ref":")" +
                     r1 + R"(","decoder":"m110a_rx@1a2b3c4","extra_field":"dropped")"));
    write(rx / "rx-20991231.jsonl",
          // The check for r1 came after midnight (a verdict run late).
          ln("2099-12-30T23:59:59.000Z", "rsp2:scan:1", "checked",
             R"(,"waveform":"110A","result":"real","why":"content check verified every byte","ref":")" + r1 + "\"") +
              ln("2099-12-31T01:00:00.000Z", "ft897:NETB", "cue", R"(,"result":"not checked")") +
              ln("2099-12-31T01:00:10.000Z", "ft897:NETB:2", "failed", R"(,"result":"no decode","why":"lost sync")") +
              "not json\n" + R"({"t":"2099-12-31T01:00:11.000Z","stream":"rsp2:scan:2"})" "\n" +
              ln("2099-12-31T01:00:12.000Z", "rsp2:scan:2", "heard", R"(,"why":"opened at 7 MHz")") +
              ln("2099-12-31T01:00:13.000Z", "rsp2:scanner", "heard") +
              // A line still being written: no newline yet.
              R"({"t":"2099-12-31T01:00:14.000Z","stream":"rsp2:scan:1","src":"live","ev)");

    std::string r = api(*core, R"({"cmd":"rx_log"})");
    v = parsed(r);
    CHECK(okv(v) && bl(v, "available") && !bl(v, "more"));
    auto t = ts(v);
    CHECK(t.size() == 6);
    // Newest first, by t: the late check sorts by its own time.
    if (t.size() == 6) {
        CHECK(t[0] == "2099-12-31T01:00:13.000Z" && t[1] == "2099-12-31T01:00:10.000Z");
        CHECK(t[2] == "2099-12-31T01:00:00.000Z" && t[3] == "2099-12-30T23:59:59.000Z");
        CHECK(t[4] == "2099-12-30T23:59:58.000Z" && t[5] == "2099-12-30T23:59:50.000Z");
    }
    // Not a schema line, or a frequency in it: not sent, counted.
    CHECK(nm(v, "dropped") == 3 && !contains(r, "MHz") && !contains(r, "not json"));
    // The schema's fields as written; nothing else.
    {
        const pna::JsonValue& d = sub(v, "lines").arr[4];
        CHECK(str(d, "event") == "decoded" && str(d, "waveform") == "110A" && str(d, "mode") == "600L");
        CHECK(nm(d, "quality_db") == 17.2 && bl(d, "eom") && nm(d, "bytes") == 45 && str(d, "src") == "capture");
        CHECK(str(d, "decoder") == "m110a_rx@1a2b3c4" && str(d, "ref") == r1 && !has(d, "extra_field"));
    }
    const std::string cursor = str(v, "cursor");
    CHECK(!cursor.empty());

    // Filters: a stream's head takes all of it, never a longer name; a result word.
    v = parsed(api(*core, R"({"cmd":"rx_log","stream":"ft897"})"));
    CHECK(ts(v).size() == 2);
    v = parsed(api(*core, R"({"cmd":"rx_log","stream":"rsp2:scan"})"));
    CHECK(ts(v).size() == 3);  // rsp2:scanner is not rsp2:scan
    v = parsed(api(*core, R"({"cmd":"rx_log","stream":"rsp2:scan:1","result":"real"})"));
    CHECK(ts(v).size() == 1 && str(sub(v, "lines").arr[0], "event") == "checked");
    // limit: the newest, and more.
    v = parsed(api(*core, R"({"cmd":"rx_log","limit":2})"));
    CHECK(ts(v).size() == 2 && bl(v, "more") && ts(v)[0] == "2099-12-31T01:00:13.000Z");

    // The tail: nothing new, then the half-written line finished and two more.
    v = parsed(api(*core, R"({"cmd":"rx_log","since":")" + cursor + R"("})"));
    CHECK(okv(v) && ts(v).empty() && !bl(v, "more") && str(v, "cursor") == cursor);
    append(rx / "rx-20991231.jsonl", R"(ent":"heard"})" "\n" + ln("2099-12-31T01:00:20.000Z", "rsp2:scan:1", "lost"));
    write(rx / "rx-21000101.jsonl", ln("2100-01-01T00:00:01.000Z", "ft897:NETB", "follow"));
    v = parsed(api(*core, R"({"cmd":"rx_log","since":")" + cursor + R"("})"));
    t = ts(v);
    CHECK(t.size() == 3);
    if (t.size() == 3)
        CHECK(t[0] == "2100-01-01T00:00:01.000Z" && t[1] == "2099-12-31T01:00:20.000Z" &&
              t[2] == "2099-12-31T01:00:14.000Z");
    const std::string cursor2 = str(v, "cursor");
    CHECK(cursor2 != cursor);
    CHECK(ts(parsed(api(*core, R"({"cmd":"rx_log","since":")" + cursor2 + R"("})"))).empty());
    // A tail with more than limit new lines: the newest, and more.
    for (int i = 0; i < 5; ++i)
        append(rx / "rx-21000101.jsonl", ln("2100-01-01T00:00:1" + std::to_string(i) + ".000Z", "rsp2:scan:1", "heard"));
    v = parsed(api(*core, R"({"cmd":"rx_log","limit":3,"since":")" + cursor2 + R"("})"));
    CHECK(ts(v).size() == 3 && bl(v, "more") && ts(v)[0] == "2100-01-01T00:00:14.000Z");
    // A bad cursor is refused in words.
    for (const char* bad : {"x", "m=1.2;f=0.0", "m=20991231;f=0.0", "m=20991231.1;g=0.0", "m=2099123a.1;f=0.0"}) {
        v = parsed(api(*core, std::string(R"({"cmd":"rx_log","since":")") + bad + R"("})"));
        CHECK(!okv(v) && contains(str(v, "error"), "since"));
    }

    // The writer's fallback folder: merged, and the tail follows both.
    pna::sv::Paths pf = p;
    pf.modem_rx_fallback = fb.string();
    pna::sv::set_paths(pf);
    write(fb / "rx-21000101.jsonl", ln("2100-01-01T00:00:30.000Z", "rsp2:scan:3", "heard"));
    v = parsed(api(*core, R"({"cmd":"rx_log","limit":1})"));
    CHECK(ts(v).size() == 1 && ts(v)[0] == "2100-01-01T00:00:30.000Z" && bl(v, "fallback_folder"));
    const std::string cursor3 = str(v, "cursor");
    append(fb / "rx-21000101.jsonl", ln("2100-01-01T00:00:31.000Z", "rsp2:scan:3", "lost"));
    append(rx / "rx-21000101.jsonl", ln("2100-01-01T00:00:32.000Z", "ft897:NETB", "lost"));
    v = parsed(api(*core, R"({"cmd":"rx_log","since":")" + cursor3 + R"("})"));
    t = ts(v);
    CHECK(t.size() == 2);
    if (t.size() == 2) CHECK(t[0] == "2100-01-01T00:00:32.000Z" && t[1] == "2100-01-01T00:00:31.000Z");
    // The store's folder gone (not mounted): the fallback alone.
    pf.modem_rx = (s.dir / "no-such").string();
    pna::sv::set_paths(pf);
    v = parsed(api(*core, R"({"cmd":"rx_log"})"));
    CHECK(okv(v) && bl(v, "available") && ts(v).size() == 2 && !bl(v, "store_folder"));
    pna::sv::set_paths(p);

    // ref: one burst, oldest first, across days, with the recording it came from.
    write(cap / "20991230T235950Z_tag.wav", std::string(100, 'x'));
    write(cap / "20991230T235950Z_tag.json",
          R"({"utc_start_unix":4102358390,"seconds":30,"trigger":"data","label":"NETA","window":1})");
    r = api(*core, R"({"cmd":"rx_log","ref":")" + r1 + R"("})");
    v = parsed(r);
    CHECK(okv(v) && bl(v, "available") && str(v, "ref") == r1);
    t = ts(v);
    CHECK(t.size() == 3);
    if (t.size() == 3)
        CHECK(t[0] == "2099-12-30T23:59:50.000Z" && t[1] == "2099-12-30T23:59:58.000Z" &&
              t[2] == "2099-12-30T23:59:59.000Z");
    const pna::JsonValue& c = sub(v, "capture");
    CHECK(c.is_object() && str(c, "source") == "rsp2" && nm(c, "start") == 4102358390 && nm(c, "seconds") == 30);
    CHECK(str(c, "channel") == "NETA" && str(c, "id").size() == 17 && !has(c, "name"));
    CHECK(!contains(r, "_tag"));
    // Its id is the one captures_list and capture_audio use.
    CHECK(str(sub(parsed(api(*core, R"({"cmd":"captures_list"})")), "captures").arr[0], "id") == str(c, "id"));
    // A burst whose recording isn't in the folders: capture null, why.
    write(rx / "rx-21000102.jsonl", ln("2100-01-02T00:00:00.000Z", "ft897:NETB", "decoded",
                                       R"(,"ref":"21000102T000000Z#110A.1")"));
    v = parsed(api(*core, R"({"cmd":"rx_log","ref":"21000102T000000Z#110A.1"})"));
    CHECK(okv(v) && ts(v).size() == 1 && sub(v, "capture").type == pna::JsonValue::Type::Null && !str(v, "why").empty());
    v = parsed(api(*core, R"({"cmd":"rx_log","ref":"20991230T000000Z#110A.9"})"));
    CHECK(!okv(v) && contains(str(v, "error"), "no burst with that ref"));

    // Nothing was written to the log's folders.
    CHECK(!fs::exists(rx / "rx-21000103.jsonl"));
    {
        int n = 0;
        for (auto& e : fs::directory_iterator(rx)) n += e.is_regular_file();
        CHECK(n == 4);
    }

    core.reset();
    return check::report("test_rx_log");
}
