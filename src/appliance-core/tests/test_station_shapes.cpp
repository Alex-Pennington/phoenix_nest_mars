// Two stations whose radios differ, read through the same calls (docs/api.md:
// receivers_status, rx_log, captures_list, status, station_health). Nothing in
// the core names a radio, a stream head or a recordings folder: each comes
// from the station controller's radio table and status, or from the files.
//
// Station A is shaped like a station with a scanner: a transmitting radio the
// controller drives (keyed by gale-key), a receive-only radio its own driver
// runs (the scanner, with its clock), the receive event log beside the radios'
// recordings on the store, and the recordings folder found under terminal-dir.
// Station B is shaped like a station with one radio head: one radio that
// transmits and receives and is keyed by its own program, no scanner, no clock
// source, its recordings folder given with radio-recordings and its decoder
// heading streams with a word that is not the radio's name.
//
// Every name and value here is made up.
#include "../src/gale_key.h"
#include "../src/link_monitor.h"
#include "../src/station_view.h"
#include "radio_calls_fixture.h"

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

static const pna::JsonValue& by(const pna::JsonValue& v, const std::string& list, const std::string& key,
                                const std::string& name) {
    static pna::JsonValue none;
    for (auto& r : sub(v, list).arr)
        if (str(r, key) == name) return r;
    return none;
}
static std::vector<std::string> strings(const pna::JsonValue& a) {
    std::vector<std::string> out;
    for (auto& x : a.arr) out.push_back(x.s);
    return out;
}
static bool is_null(const pna::JsonValue& v, const std::string& k) {
    auto x = v.get(k);
    return x && x->type == pna::JsonValue::Type::Null;
}

// A radio's recording as a receive recorder publishes it: the FLAC and its
// sidecar under rec/DAY/, its listing in captures/ with the decoder's stream.
static void recording(const fs::path& folder, const std::string& base, const std::string& stream) {
    const fs::path day = folder / "rec" / "2099-12-31";
    write(day / (base + ".flac"), "fLaC");
    write(day / (base + ".json"), R"({"file":")" + base +
                                      R"(.flac","kind":"park","start_utc":"2099-12-31T01:00:00Z","closed":true,"seconds":1})");
    write(folder / "captures" / (base + ".modems.json"),
          R"({"capture":")" + base + R"(.flac","recording":"rec/2099-12-31/)" + base + R"(.flac","stream":")" + stream +
              R"(","verdicts":[]})");
}

static std::string line(const std::string& t, const std::string& stream, const std::string& src,
                        const std::string& event) {
    return R"({"t":")" + t + R"(","stream":")" + stream + R"(","src":")" + src + R"(","event":")" + event + "\"}\n";
}

int main() {
    Scratch s("pna_station_shapes");
    auto core = make_core(s.dir);
    auto ctl = std::make_shared<FakeController>();
    auto gk = std::make_shared<pna::GaleKey>(ctl, (s.dir / "outbox").string());
    core->set_gale_key(gk);

    // ---- Station A: a scanner and a transmitting radio -------------------------
    {
        const fs::path term = s.dir / "store-a/term-a", recs = term / "recs-a";
        write(s.dir / "radios-a.json",
              R"({"version":1,"radios":[)"
              R"({"radio":"tx-a","hfChannelType":"simplex","transmit":true,"receive":true,"driver":"ctl-prog","ptt":"gale-key","driver_file":"tx-a.json"},)"
              R"({"radio":"scan-a","hfChannelType":"listen","transmit":false,"driver":"scan-prog","driver_file":null}]})");
        recording(recs, "20991231T010000Z_park", "hd-a:park");
        write(term / "modem-rx/rx-20991231.jsonl",
              line("2099-12-31T01:00:05.000Z", "hd-a:park", "recording", "failed") +
                  line("2099-12-31T01:00:06.000Z", "scan-a:scan:2", "capture", "decoded"));
        write(term / "wwv/clock.json", R"({"confirmed":false})");
        pna::sv::Paths p;
        p.gale_dir = (s.dir / "gale-a").string();
        p.terminal_dir = term.string();
        p.captures = (term / "captures").string();
        p.modem_rx = (term / "modem-rx").string();
        p.wwv_dir = (term / "wwv").string();
        p.radio_table = (s.dir / "radios-a.json").string();
        pna::sv::set_paths(p);
        ctl->status =
            R"({"ok":true,"radios":[{"radio":"tx-a","transmit":true,"radioChannel":"PK1","service":"drill","since":"2099-12-31T00:00:00Z","source":"park","radioMode":"DIG","radioKeyed":false,"claim":null},)"
            R"({"radio":"scan-a","transmit":false,"radioChannel":null,"service":null,"radioMode":null,"radioKeyed":false,"claim":null,"driver":"scan-prog","services":["drill"],"why":"driven by scan-prog"}]})";
        gk->refresh_radio();
        FakeSocket sc((s.dir / "scan-a.sock").string(), [](const std::string&) -> std::string {
            return R"({"ok":true,"receivers":[{"radio":"scan-a","driver":"scan-prog","reachable":true,"why":"",)"
                   R"("services":["drill"],"scanner":{"state":"scan","plan":"day","windows":2,"window":2}}],)"
                   R"("services":{"drill":{"worked":true,"on":true,"scanned":true,"why":""}}})";
        });
        auto lm = std::make_shared<pna::LinkMonitor>((s.dir / "scan-a.sock").string(), 60000, true);
        lm->poll_once();
        core->set_link_monitor(lm);

        // 1. receivers[]: one row per radio that receives, keyed by the radio;
        // receiver (one release) is the head its recordings carry, else its name.
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"receivers_status"})"));
        CHECK(okv(v) && sub(v, "receivers").arr.size() == 2);
        const pna::JsonValue& tx = by(v, "receivers", "radio", "tx-a");
        CHECK(str(tx, "receiver") == "hd-a" && strings(sub(tx, "streams")) == std::vector<std::string>{"hd-a"});
        CHECK(bl(tx, "available") && str(tx, "state") == "parked" && str(tx, "label") == "PK1");
        const pna::JsonValue& sa = by(v, "receivers", "radio", "scan-a");
        CHECK(str(sa, "receiver") == "scan-a" && sub(sa, "streams").arr.empty());
        CHECK(bl(sa, "available") && str(sa, "state") == "scanning" && str(sa, "label") == "day:2");
        // 2. roles per capability, from the radio table; role kept.
        const pna::JsonValue& rt = by(v, "radios", "radio", "tx-a");
        CHECK(strings(sub(rt, "roles")) == (std::vector<std::string>{"transmit", "receive"}));
        CHECK(str(rt, "roles_from") == "radio table" && str(rt, "role") == "transmit" && !has(rt, "roles_why"));
        const pna::JsonValue& rs = by(v, "radios", "radio", "scan-a");
        CHECK(strings(sub(rs, "roles")) == std::vector<std::string>{"receive"} && str(rs, "role") == "receive");
        // The radio table's driver, ptt and receive beside the roles; scans names the scanner's radio.
        CHECK(str(rt, "driver") == "ctl-prog" && str(rt, "ptt") == "gale-key" && bl(rt, "receive") && !bl(rt, "scans"));
        CHECK(str(rs, "driver") == "scan-prog" && is_null(rs, "ptt") && bl(rs, "receive") && bl(rs, "scans"));
        CHECK(contains(str(v, "store_why"), "no store-root is set") && !has(v, "store"));

        // 3. rx_log: read where it is set; each line names its radio.
        v = parsed(api(*core, R"({"cmd":"rx_log"})"));
        CHECK(okv(v) && bl(v, "available") && sub(v, "lines").arr.size() == 2 && !has(v, "why"));
        CHECK(str(v, "cursor").find(";x") == std::string::npos);  // one folder: the older cursor's shape
        const pna::JsonValue& l0 = sub(v, "lines").arr[0];
        const pna::JsonValue& l1 = sub(v, "lines").arr[1];
        CHECK(str(l0, "stream") == "scan-a:scan:2" && str(l0, "radio") == "scan-a" &&
              str(l0, "radio_stream") == "scan-a:scan:2");
        CHECK(str(l1, "stream") == "hd-a:park" && str(l1, "radio") == "tx-a" && str(l1, "radio_stream") == "tx-a:park");
        v = parsed(api(*core, R"({"cmd":"rx_log","stream":"tx-a"})"));
        CHECK(sub(v, "lines").arr.size() == 1);
        v = parsed(api(*core, R"({"cmd":"rx_log","stream":"hd-a"})"));
        CHECK(sub(v, "lines").arr.size() == 1);
        v = parsed(api(*core, R"({"cmd":"captures_list"})"));
        const pna::JsonValue& c = by(v, "captures", "name", "20991231T010000Z_park");
        CHECK(str(c, "source") == "tx-a" && str(c, "stream") == "hd-a:park" && str(c, "radio_stream") == "tx-a:park");

        // 4. Everything fitted: no fitted:false anywhere.
        v = parsed(api(*core, R"({"cmd":"status"})"));
        CHECK(bl(sub(v, "link"), "fitted") && !has(sub(v, "link"), "why"));
        CHECK(bl(sub(v, "clock"), "fitted") && !has(sub(v, "clock"), "why"));
        const pna::JsonValue& k = sub(v, "keying");
        CHECK(bl(k, "gale_key_fitted") && !has(k, "gale_key_why") && str(k, "gale_key") == str(k, "controller"));
        CHECK(bl(k, "fitted"));
        v = parsed(api(*core, R"({"cmd":"station_health"})"));
        CHECK(bl(sub(v, "clock"), "fitted") && bl(sub(sub(v, "clock"), "wwv"), "fitted"));
        CHECK(has(sub(sub(v, "clock"), "gps"), "fitted"));  // no GPS file on this station either: false, as built
        core->set_link_monitor(nullptr);
    }

    // ---- Station B: one radio head, no scanner, no clock source ---------------
    {
        const fs::path term = s.dir / "store-b/term-b", recs = term / "recs-b", gale = s.dir / "gale-b";
        write(s.dir / "radios-b.json",
              R"({"version":1,"radios":[{"radio":"head-b","hfChannelType":"simplex","transmit":true,"receive":true,"driver":"unit-prog","ptt":"unit-send","driver_file":null}]})");
        recording(recs, "20991231T020000Z_park", "hd-x:park");
        pna::sv::Paths p;
        p.gale_dir = gale.string();  // modem-rx's default under it is not there
        p.captures = (gale / "captures").string();
        p.radio_recordings = {recs.string()};
        p.wwv_dir = (gale / "wwv").string();
        p.gps = (gale / "gps/status.json").string();
        p.radio_table = (s.dir / "radios-b.json").string();
        pna::sv::set_paths(p);
        // The controller's own row for the radio it drives names no driver.
        ctl->status =
            R"({"ok":true,"radios":[{"radio":"head-b","transmit":true,"radioChannel":"PK2","service":"drill","since":"2099-12-31T02:00:00Z","source":"park","radioMode":"DIG","radioKeyed":false,"claim":null}]})";
        gk->refresh_radio();
        FakeSocket sc((s.dir / "scan-b.sock").string(), [](const std::string&) -> std::string {
            return R"({"ok":true,"receivers":[],"services":{"drill":{"worked":true,"on":true,"scanned":false,"why":""}}})";
        });
        auto lm = std::make_shared<pna::LinkMonitor>((s.dir / "scan-b.sock").string(), 60000, true);
        lm->poll_once();
        core->set_link_monitor(lm);

        // 1. One row, the radio head's, keyed by its name; no scanner row.
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"receivers_status"})"));
        CHECK(okv(v) && sub(v, "receivers").arr.size() == 1);
        const pna::JsonValue& h = by(v, "receivers", "radio", "head-b");
        CHECK(str(h, "receiver") == "hd-x" && strings(sub(h, "streams")) == std::vector<std::string>{"hd-x"});
        CHECK(bl(h, "available") && str(h, "state") == "parked" && str(h, "label") == "PK2");
        // 2. It transmits and receives; role still says only that it transmits.
        const pna::JsonValue& r = by(v, "radios", "radio", "head-b");
        CHECK(strings(sub(r, "roles")) == (std::vector<std::string>{"transmit", "receive"}) && str(r, "role") == "transmit");
        // Keyed by its own program, not gale-key; driven by its own program; not a scanner.
        CHECK(str(r, "ptt") == "unit-send" && str(r, "driver") == "unit-prog" && bl(r, "receive") && !bl(r, "scans"));

        // 3. rx_log beside the radio's recordings: before any line, an empty
        // log, not a missing source; then the decoder's lines, by its radio.
        v = parsed(api(*core, R"({"cmd":"rx_log"})"));
        CHECK(okv(v) && bl(v, "available") && sub(v, "lines").arr.empty() &&
              contains(str(v, "why"), "no receive event has been written yet"));
        const std::string cursor0 = str(v, "cursor");
        write(term / "modem-rx/rx-20991231.jsonl", line("2099-12-31T02:00:05.000Z", "hd-x:park", "recording", "failed"));
        v = parsed(api(*core, R"({"cmd":"rx_log"})"));
        CHECK(okv(v) && bl(v, "available") && sub(v, "lines").arr.size() == 1 && !has(v, "why"));
        if (sub(v, "lines").arr.size() == 1) {
            const pna::JsonValue& l = sub(v, "lines").arr[0];
            CHECK(str(l, "stream") == "hd-x:park" && str(l, "radio") == "head-b" && str(l, "radio_stream") == "head-b:park");
        }
        CHECK(sub(parsed(api(*core, R"({"cmd":"rx_log","stream":"head-b:park"})")), "lines").arr.size() == 1);
        // The cursor names the folder beside the recordings; a tail follows it.
        const std::string cursor = str(v, "cursor");
        CHECK(cursor.find(";x") != std::string::npos);
        CHECK(sub(parsed(api(*core, R"({"cmd":"rx_log","since":")" + cursor + R"("})")), "lines").arr.empty());
        CHECK(sub(parsed(api(*core, R"({"cmd":"rx_log","since":")" + cursor0 + R"("})")), "lines").arr.size() == 1);
        append(term / "modem-rx/rx-20991231.jsonl", line("2099-12-31T02:00:09.000Z", "hd-x:park", "live", "lost"));
        CHECK(sub(parsed(api(*core, R"({"cmd":"rx_log","since":")" + cursor + R"("})")), "lines").arr.size() == 1);
        // An older reply's cursor (m and f only) still parses: that folder is read whole.
        CHECK(sub(parsed(api(*core, R"({"cmd":"rx_log","since":"m=0.0;f=0.0"})")), "lines").arr.size() == 2);
        v = parsed(api(*core, R"({"cmd":"captures_list"})"));
        const pna::JsonValue& c = by(v, "captures", "name", "20991231T020000Z_park");
        CHECK(str(c, "source") == "head-b" && str(c, "stream") == "hd-x:park" && str(c, "radio_stream") == "head-b:park");

        // 4. No scanner, no clock source, no gale-key: each says so, as built.
        v = parsed(api(*core, R"({"cmd":"status"})"));
        const pna::JsonValue& link = sub(v, "link");
        CHECK(has(link, "fitted") && !bl(link, "fitted") && str(link, "why") == pna::kNoScannerFitted);
        const pna::JsonValue& ck = sub(v, "clock");
        CHECK(has(ck, "fitted") && !bl(ck, "fitted") && contains(str(ck, "why"), "no clock source is fitted"));
        const pna::JsonValue& k = sub(v, "keying");
        CHECK(has(k, "gale_key_fitted") && !bl(k, "gale_key_fitted") && str(k, "gale_key") == "none");
        CHECK(str(k, "gale_key_why") == "no gale-key: the station controller keys this station's radios");
        CHECK(!str(k, "controller").empty() && str(k, "controller") != "none");
        CHECK(has(k, "fitted") && !bl(k, "fitted"));
        {
            const pna::JsonValue& t = parsed(api(*core, R"({"cmd":"tuner_status"})"));
            CHECK(okv(t) && is_null(t, "tuner") && has(t, "fitted") && !bl(t, "fitted") && !str(t, "why").empty());
        }
        v = parsed(api(*core, R"({"cmd":"station_health"})"));
        CHECK(has(sub(v, "clock"), "fitted") && !bl(sub(v, "clock"), "fitted") &&
              contains(str(sub(v, "clock"), "why"), "no clock source is fitted"));
        {
            const pna::JsonValue& wv = sub(sub(v, "clock"), "wwv");
            const pna::JsonValue& gp = sub(sub(v, "clock"), "gps");
            CHECK(has(wv, "fitted") && !bl(wv, "fitted") && contains(str(wv, "why"), "no WWV receiver is fitted"));
            CHECK(has(gp, "fitted") && !bl(gp, "fitted") && contains(str(gp, "why"), "no GPS is read"));
        }
        // A GPS read is a clock source: fitted again.
        write(gale / "gps/status.json", R"({"fix":false})");
        CHECK(bl(sub(parsed(api(*core, R"({"cmd":"status"})")), "clock"), "fitted"));

        // The radio table unreadable: roles from the status, and it says so;
        // the radio still has its receivers row; gale-key not known, as before.
        pna::sv::Paths q = p;
        q.radio_table = (s.dir / "no-such.json").string();
        pna::sv::set_paths(q);
        v = parsed(api(*core, R"({"cmd":"receivers_status"})"));
        const pna::JsonValue& u = by(v, "radios", "radio", "head-b");
        CHECK(strings(sub(u, "roles")) == std::vector<std::string>{"transmit"} && str(u, "roles_from") == "status");
        CHECK(contains(str(u, "roles_why"), "no file") && sub(v, "receivers").arr.size() == 1);
        CHECK(bl(sub(parsed(api(*core, R"({"cmd":"status"})")), "keying"), "gale_key_fitted"));
        core->set_link_monitor(nullptr);
    }

    // No controller and no radio table: no rows, and why.
    core->set_gale_key(nullptr);
    {
        pna::sv::Paths p;
        p.gale_dir = (s.dir / "gale-c").string();
        pna::sv::set_paths(p);
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"receivers_status"})"));
        CHECK(okv(v) && sub(v, "receivers").arr.empty() && contains(str(v, "receivers_why"), "controller-socket"));
        const pna::JsonValue st = parsed(api(*core, R"({"cmd":"status"})"));
        const pna::JsonValue& k = sub(st, "keying");
        CHECK(str(k, "gale_key") == "none" && has(k, "gale_key_fitted") && !bl(k, "gale_key_fitted"));
        CHECK(is_null(parsed(api(*core, R"({"cmd":"station_health"})")), "scanner"));
    }

    core.reset();
    return check::report("test_station_shapes");
}
