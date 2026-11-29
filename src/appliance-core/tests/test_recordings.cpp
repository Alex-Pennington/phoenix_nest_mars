// Every recording the station holds (docs/api.md, captures_list, capture_audio,
// rx_log's ref, station_health's radios): the scanner's captures of every
// service, and each radio's FLAC recordings, with the radio named as the
// station controller names it. Two made-up stations whose radios differ: one
// with a scanner and a transmitting radio, one with a single radio and no
// scanner, its recordings outside the terminal folder. No name here is a real
// station's radio or folder; every value is made up.
#include "../src/filemsg.h"
#include "../src/gale_key.h"
#include "../src/link_monitor.h"
#include "../src/station_view.h"
#include "radio_calls_fixture.h"

#include <algorithm>

using namespace rc;

class FakeController : public pna::GaleKeyLink {
public:
    std::string status = R"({"ok":true,"radios":[]})";
    pna::GaleKeyReply call(const std::string&) override {
        pna::GaleKeyReply r;
        r.reached = r.answered = true;
        pna::parse_json(status, r.body);
        r.ok = true;
        return r;
    }
    std::string where() const override { return "fake"; }
};

// tests/fixtures/flac/make.py's signal(), mono: the sound in sndfile-mono-8k.flac.
static std::string signal_pcm(int frames) {
    int64_t x = 1;
    std::string o;
    for (int i = 0; i < frames; ++i) {
        x = (x * 1103515245 + 12345) & 0x7FFFFFFF;
        const int64_t noise = (x >> 16) % 201 - 100;
        const int seg = (i / 2048) % 4;
        const int64_t tri = (static_cast<int64_t>(i) * 37) % 4000 - 2000;
        int64_t v = seg == 0 ? tri * 7 + noise : seg == 1 ? 0 : seg == 2 ? (tri * 5 + noise) * 2 : ((x >> 8) & 0xFFFF) - 32768;
        v = std::max<int64_t>(-32768, std::min<int64_t>(32767, v));
        o.push_back(static_cast<char>(v & 0xff));
        o.push_back(static_cast<char>((v >> 8) & 0xff));
    }
    return o;
}

static std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

static const pna::JsonValue& row_named(const pna::JsonValue& v, const std::string& name) {
    static pna::JsonValue none;
    for (auto& r : sub(v, "captures").arr)
        if (str(r, "name") == name) return r;
    return none;
}
static bool is_null(const pna::JsonValue& v, const std::string& k) {
    auto x = v.get(k);
    return x && x->type == pna::JsonValue::Type::Null;
}

// A radio's recording, as a receive recorder publishes it: the FLAC and its
// sidecar under rec/DAY/, its listing and payloads in captures/.
static void radio_recording(const fs::path& folder, const std::string& base, bool closed, bool listing,
                            const std::string& stream) {
    const fs::path day = folder / "rec" / "2099-12-31";
    write(day / (base + ".flac"), slurp(fs::path(PNA_SOURCE_DIR) / "tests/fixtures/flac/sndfile-mono-8k.flac"));
    write(day / (base + ".json"), std::string(R"({"file":")") + base + R"(.flac","kind":"net","start_utc":"2099-12-31T01:00:00.250Z","closed":)" +
                                      (closed ? "true" : "false") + R"(,"rate":8000,"channels":1,"frames":12000,"seconds":1.5})");
    if (!listing) return;
    write(folder / "captures" / (base + ".modems.json"),
          R"({"capture":")" + base + R"(.flac","source":"hf1","recording":"rec/2099-12-31/)" + base +
              R"(.flac","stream":")" + stream +
              R"(","verdicts":[{"waveform":"110A","start_s":0.25,"end_s":0.5},{"waveform":"110D","start_s":0.3,"end_s":0.4},{"waveform":"110A","start_s":1.25,"end_s":1.375}]})");
    write(folder / "captures" / (base + ".m110a.1.bin"), "x");
}

// capture_audio played whole, in pieces of max_s.
static std::string play(pna::Core& core, const std::string& id, double max_s, int* pieces) {
    std::string got;
    double from = 0;
    *pieces = 0;
    for (bool done = false; !done && *pieces < 50; ++*pieces) {
        pna::JsonValue v = parsed(api(core, R"({"cmd":"capture_audio","id":")" + id + R"(","from_s":)" +
                                                 std::to_string(from) + R"(,"max_s":)" + std::to_string(max_s) + "}"));
        if (!okv(v)) return "error: " + str(v, "error");
        bool ok = false;
        got += pna::filemsg::base64_decode_or_empty(str(v, "pcm"), &ok);
        from = nm(v, "from_s") + nm(v, "seconds");
        done = bl(v, "done");
    }
    return got;
}

int main() {
    Scratch s("pna_recordings");
    auto core = make_core(s.dir);
    const fs::path gale = s.dir / "gale", term = s.dir / "term";

    // ---- Station one: a scanner and a transmitting radio ---------------------
    // The scanner's captures in two services' folders (the fixture tables'
    // data.captures: <terminal>/captures and <terminal>/amateur/captures).
    write(term / "captures/20991231T000100Z_a.wav", std::string(100, 'x'));
    write(term / "captures/20991231T000100Z_a.json", R"({"seconds":1,"trigger":"data","label":"NETB"})");
    write(term / "captures/20991231T010000Z_same.wav", std::string(100, 'x'));  // the same start as a radio recording
    write(term / "captures/20991231T010000Z_same.json", R"({"seconds":1,"trigger":"data"})");
    write(term / "amateur/captures/20991231T000200Z_b.wav", std::string(100, 'x'));
    write(term / "amateur/captures/20991231T000200Z_b.json", R"({"seconds":2,"trigger":"voice"})");
    // A service's folder that is no recordings folder: its listings name no recording.
    write(term / "amateur/captures/20991231T000200Z_b.modems.json", R"({"capture":"20991231T000200Z_b.wav"})");
    // A radio's recordings folder, found under the terminal folder by its listing.
    const fs::path rf = term / "radio-a";
    radio_recording(rf, "20991231T010000Z_net-X", true, true, "hf1:net01:0");
    radio_recording(rf, "20991231T020000Z_park", false, false, "");
    // A folder with a listing whose recording is not under it: not a recordings folder.
    write(term / "stray/captures/x.modems.json", R"({"recording":"../radio-a/rec/2099-12-31/20991231T010000Z_net-X.flac"})");

    pna::sv::Paths p;
    p.gale_dir = gale.string();
    p.terminal_dir = term.string();
    p.captures = (term / "captures").string();
    p.modem_rx = (s.dir / "modem-rx").string();
    p.outbox = (s.dir / "outbox").string();
    fs::create_directories(p.outbox);
    p.scan_plan = (gale / "core.plan").string();
    write(p.scan_plan, "chan 7000000 NETB mars\nchan 7100000 NETC amateur\n");
    pna::sv::set_paths(p);

    auto ctl = std::make_shared<FakeController>();
    ctl->status =
        R"({"ok":true,"radios":[{"radio":"tx-one","transmit":true,"radioChannel":"NETB","service":"mars","source":"schedule","radioKeyed":false,"claim":null},{"radio":"listener","transmit":false,"radioChannel":null,"service":null,"driver":"scan-prog","services":["mars","amateur"],"why":"driven by its own driver"}]})";
    auto gk = std::make_shared<pna::GaleKey>(ctl, p.outbox);
    core->set_gale_key(gk);
    gk->refresh_radio();

    std::string r = api(*core, R"({"cmd":"captures_list","limit":50})");
    pna::JsonValue v = parsed(r);
    CHECK(okv(v) && bl(v, "available") && nm(v, "total") == 5);
    CHECK(!has(v, "source_why"));
    {
        const pna::JsonValue& a = row_named(v, "20991231T000100Z_a");
        CHECK(str(a, "source") == "listener" && str(a, "service") == "mars" && !has(a, "stream"));
        const pna::JsonValue& b = row_named(v, "20991231T000200Z_b");
        CHECK(str(b, "source") == "listener" && str(b, "service") == "amateur" && str(b, "trigger") == "voice");
        const pna::JsonValue& n = row_named(v, "20991231T010000Z_net-X");
        CHECK(str(n, "source") == "tx-one" && is_null(n, "service") && str(n, "stream") == "hf1:net01:0");
        CHECK(!bl(n, "open") && nm(n, "start") == 4102362000.0 && nm(n, "seconds") == 1.5 && str(n, "trigger") == "net");
        CHECK(bl(n, "modems") && nm(n, "payloads") == 1 && nm(n, "size") > 0);
        CHECK(str(n, "id").size() == 17 && str(n, "id") != str(row_named(v, "20991231T010000Z_same"), "id"));
        const pna::JsonValue& o = row_named(v, "20991231T020000Z_park");
        CHECK(bl(o, "open") && !bl(o, "modems") && is_null(o, "stream"));
        // Newest first, every receiver together.
        CHECK(str(sub(v, "captures").arr[0], "name") == "20991231T020000Z_park");
    }
    {
        int radio_folders = 0, scanner_folders = 0;
        for (auto& f : sub(v, "folders").arr) {
            radio_folders += str(f, "kind") == "radio";
            scanner_folders += str(f, "kind") == "scanner" && bl(f, "there");
            CHECK(!has(f, "dir") && !contains(r, s.dir.string()));
        }
        CHECK(radio_folders == 1 && scanner_folders == 2);
    }

    // capture_audio plays the radio's FLAC recording, every sample, in pieces.
    const std::string flac_id = str(row_named(v, "20991231T010000Z_net-X"), "id");
    int pieces = 0;
    CHECK(play(*core, flac_id, 0.4, &pieces) == signal_pcm(12000) && pieces == 4);
    {
        pna::JsonValue a = parsed(api(*core, R"({"cmd":"capture_audio","id":")" + flac_id + R"(","from_s":1.25,"max_s":1})"));
        CHECK(okv(a) && nm(a, "rate") == 8000 && nm(a, "channels") == 1 && nm(a, "total_s") == 1.5 && bl(a, "done"));
        CHECK(nm(a, "from_s") == 1.25 && nm(a, "seconds") == 0.25);
        bool ok = false;
        CHECK(pna::filemsg::base64_decode_or_empty(str(a, "pcm"), &ok) == signal_pcm(12000).substr(10000 * 2));
    }
    // One whose sidecar is not closed: still being written.
    {
        pna::JsonValue a = parsed(api(*core, R"({"cmd":"capture_audio","id":")" +
                                                 str(row_named(v, "20991231T020000Z_park"), "id") + R"("})"));
        CHECK(!okv(a) && str(a, "error") == "that recording is still being written");
    }

    // rx_log's ref: the burst's recording is the radio's (its listing's stream
    // matches the lines'), not the scanner capture of the same second, and
    // where the burst is comes from the listing.
    write(s.dir / "modem-rx/rx-20991231.jsonl",
          R"({"t":"2099-12-31T03:00:00.000Z","stream":"hf1:net01:0","src":"recording","event":"checked","waveform":"110A","result":"UNVERIFIED","ref":"20991231T010000Z#110A.2"})"
          "\n");
    v = parsed(api(*core, R"({"cmd":"rx_log","ref":"20991231T010000Z#110A.2"})"));
    CHECK(okv(v));
    {
        const pna::JsonValue& c = sub(v, "capture");
        CHECK(str(c, "id") == flac_id && str(c, "source") == "hf1" && str(c, "radio") == "tx-one");
        CHECK(nm(c, "burst_start_s") == 1.2 || nm(c, "burst_start_s") == 1.3);  // one decimal: 1.25
        CHECK(nm(c, "burst_end_s") >= 1.3 && nm(c, "start") == 4102362000.0);
    }

    // station_health: one radio row per radio, and the older radio row from them.
    v = parsed(api(*core, R"({"cmd":"station_health"})"));
    CHECK(okv(v));
    CHECK(sub(sub(v, "radio_table"), "radios").arr.size() == 2 && bl(sub(v, "radio_table"), "status_ok"));
    CHECK(bl(sub(v, "radio"), "available") && str(sub(v, "radio"), "radio") == "tx-one, listener");
    CHECK(contains(str(sub(v, "radio"), "why"), "tx-one: transmit, net on NETB (mars)"));
    CHECK(contains(str(sub(v, "radio"), "why"), "listener: receive only"));
    CHECK(nm(sub(v, "stale_after"), "clock_s") == 28800 && nm(sub(v, "stale_after"), "scanner_s") == 120);
    CHECK(nm(sub(v, "stale_after"), "gps_s") == 10 && nm(sub(v, "stale_after"), "health_s") == 900 &&
          nm(sub(v, "stale_after"), "engine_s") == 60);
    CHECK(bl(sub(v, "send_queue"), "available"));
    CHECK(bl(sub(v, "scan_plan"), "available") && nm(sub(v, "scan_plan"), "labels") == 2);
    CHECK(str(sub(v, "sources"), "radio") == "the station controller's status");

    // word_feed: our own addresses, the station's and each service's with an identity file.
    write(gale / "own_address.txt", "STA1  the station\n# a comment\nsta2\n");
    write(gale / "amateur/own_address.txt", "AB1CD\n");
    v = parsed(api(*core, R"({"cmd":"word_feed"})"));
    {
        const auto& o = sub(v, "own_addresses").arr;
        CHECK(o.size() == 2);
        if (o.size() == 2) {
            CHECK(is_null(o[0], "service") && bl(o[0], "file") && sub(o[0], "addresses").arr.size() == 2);
            CHECK(sub(o[0], "addresses").arr[0].s == "STA1" && sub(o[0], "addresses").arr[1].s == "STA2");
            CHECK(str(o[1], "service") == "amateur" && sub(o[1], "addresses").arr.size() == 1 &&
                  sub(o[1], "addresses").arr[0].s == "AB1CD");
        }
    }

    // Two radio recordings folders, no radio table naming either: the
    // station's one radio the controller drives by CAT made both
    // (test_recordings_map has the radio table's recordings_dir).
    pna::sv::Paths p2 = p;
    p2.radio_recordings = {(s.dir / "radio-b").string()};
    radio_recording(s.dir / "radio-b", "20991231T030000Z_net-Y", true, true, "hf2:net02:0");
    pna::sv::set_paths(p2);
    v = parsed(api(*core, R"({"cmd":"captures_list","limit":50})"));
    CHECK(nm(v, "total") == 6 && !has(v, "source_why"));
    CHECK(str(row_named(v, "20991231T030000Z_net-Y"), "source") == "tx-one" &&
          str(row_named(v, "20991231T010000Z_net-X"), "source") == "tx-one");
    CHECK(str(row_named(v, "20991231T000100Z_a"), "source") == "listener");

    // ---- Station two: one radio, no scanner, its recordings elsewhere ---------
    // Its terminal folder holds no recordings folder; its recordings folder is
    // given (radio-recordings). The controller drives the one radio itself.
    {
        const fs::path t2 = s.dir / "term2", elsewhere = s.dir / "store2/recorder";
        fs::create_directories(t2);
        radio_recording(elsewhere, "20991231T040000Z_park", true, true, "hf9:park");
        pna::sv::Paths q;
        q.gale_dir = (s.dir / "gale2").string();
        q.terminal_dir = t2.string();
        q.captures = (t2 / "captures").string();  // not there: no scanner on this station
        q.radio_recordings = {elsewhere.string()};
        pna::sv::set_paths(q);
        ctl->status =
            R"({"ok":true,"radios":[{"radio":"unit-9","transmit":true,"radioChannel":"P9","service":"amateur","source":"claim","driver":"unit-prog","radioKeyed":false,"claim":null}]})";
        gk->refresh_radio();
        r = api(*core, R"({"cmd":"captures_list"})");
        v = parsed(r);
        CHECK(okv(v) && bl(v, "available") && nm(v, "total") == 1);
        const pna::JsonValue& n = row_named(v, "20991231T040000Z_park");
        CHECK(str(n, "source") == "unit-9" && str(n, "stream") == "hf9:park" && bl(n, "modems"));
        // No scanner: the scanner's radio is unsettled, but no row needs it.
        // Every row names its radio, so the reply gives no source_why.
        CHECK(!has(v, "source_why"));
        CHECK(play(*core, str(n, "id"), 1, &pieces) == signal_pcm(12000));
        // As on Har: the captures folders are there and empty. Still none.
        fs::create_directories(t2 / "captures");
        v = parsed(api(*core, R"({"cmd":"captures_list"})"));
        CHECK(okv(v) && nm(v, "total") == 1 && !has(v, "source_why"));
        CHECK(str(row_named(v, "20991231T040000Z_park"), "source") == "unit-9");
        // A recording no radio is named for (a scanner capture left there): source_why again.
        write(t2 / "captures/20991231T040100Z_old.wav", std::string(100, 'x'));
        write(t2 / "captures/20991231T040100Z_old.json", R"({"seconds":1,"trigger":"data"})");
        v = parsed(api(*core, R"({"cmd":"captures_list"})"));
        CHECK(nm(v, "total") == 2 && contains(str(v, "source_why"), "names no single radio"));
        fs::remove_all(t2 / "captures");
        v = parsed(api(*core, R"({"cmd":"station_health"})"));
        CHECK(sub(sub(v, "radio_table"), "radios").arr.size() == 1 && str(sub(v, "radio"), "radio") == "unit-9");
        CHECK(contains(str(sub(v, "radio"), "why"), "unit-9: transmit, claimed on P9 (amateur)"));
        CHECK(!bl(sub(v, "send_queue"), "available"));  // this link writes no bursts here
        // No scanner fitted: the controller's scan_status has no receiver that
        // scans. station_health says so, as the station built, not as a fault.
        {
            FakeSocket scan((s.dir / "scan2.sock").string(), [](const std::string&) -> std::string {
                return R"({"ok":true,"receivers":[],"services":{"amateur":{"worked":true,"on":true,"scanned":false,"why":""}}})";
            });
            auto lm = std::make_shared<pna::LinkMonitor>((s.dir / "scan2.sock").string(), 60000, true);
            lm->poll_once();
            core->set_link_monitor(lm);
            v = parsed(api(*core, R"({"cmd":"station_health"})"));
            const pna::JsonValue& sc = sub(v, "scanner");
            CHECK(sc.is_object() && has(sc, "reachable") && !bl(sc, "reachable"));
            CHECK(has(sc, "fitted") && !bl(sc, "fitted") && str(sc, "why") == pna::kNoScannerFitted);
            const pna::JsonValue& wl = sub(v, "words_last_hour");
            CHECK(has(wl, "available") && !bl(wl, "available") && str(wl, "why") == pna::kNoScannerFitted);
            // A scanner that is fitted and not answering is still a fault, with its own why.
            core->set_link_monitor(std::make_shared<pna::LinkMonitor>((s.dir / "none.sock").string(), 60000, true));
            core->link_monitor()->poll_once();
            v = parsed(api(*core, R"({"cmd":"station_health"})"));
            CHECK(!has(sub(v, "scanner"), "fitted") && str(sub(v, "scanner"), "why") != pna::kNoScannerFitted);
            CHECK(str(sub(v, "words_last_hour"), "why") != pna::kNoScannerFitted);
            core->set_link_monitor(nullptr);
        }
        // Nothing anywhere: the call still answers, and says why.
        q.radio_recordings.clear();
        pna::sv::set_paths(q);
        v = parsed(api(*core, R"({"cmd":"captures_list"})"));
        CHECK(okv(v) && !bl(v, "available") && contains(str(v, "why"), "no capture or recording folder"));
    }

    core->set_gale_key(nullptr);
    core.reset();
    return check::report("test_recordings");
}
