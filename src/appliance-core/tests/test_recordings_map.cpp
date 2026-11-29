// Each radio recordings folder's radio (docs/api.md, captures_list's source;
// Data link): read from the radio table's recordings_dir, a row with none
// reading as the legacy folder (greybeard-ale docs/station-controller.md,
// "Each radio's recordings folder"); a folder no row names is the station's
// one radio the controller drives by CAT, else no radio's, with a why naming
// the folder. Three made-up stations:
//
// G: shaped like a station whose one folder is the legacy one, a transmitting
//    radio the controller drives and a scanner radio, neither row naming a
//    folder; then the transmitting row naming the legacy folder outright.
// H: shaped like a station with one radio the controller drives by CAT, its
//    row naming its own folder, beside an older legacy folder no row names.
// T: two radios the controller drives by CAT, each naming its own folder,
//    and a legacy folder neither names: that one stays unattributed.
//
// Every radio, folder (but the legacy one, which is the controller's own
// rule) and head here is made up.
#include "../src/gale_key.h"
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
static int radio_folders_with(const pna::JsonValue& v, const std::string& source) {
    int n = 0;
    for (auto& f : sub(v, "folders").arr)
        if (str(f, "kind") == "radio" && (source.empty() ? is_null(f, "source") : str(f, "source") == source)) ++n;
    return n;
}

static void recording(const fs::path& folder, const std::string& base, const std::string& stream) {
    const fs::path day = folder / "rec" / "2099-12-31";
    write(day / (base + ".flac"), "fLaC");
    write(day / (base + ".json"), R"({"file":")" + base +
                                      R"(.flac","kind":"park","start_utc":"2099-12-31T01:00:00Z","closed":true,"seconds":1})");
    write(folder / "captures" / (base + ".modems.json"),
          R"({"capture":")" + base + R"(.flac","recording":"rec/2099-12-31/)" + base + R"(.flac","stream":")" + stream +
              R"(","verdicts":[]})");
}

// A status row the controller drives by CAT (no services list), and one its own driver runs.
static std::string cat_row(const std::string& radio, bool transmit) {
    return R"({"radio":")" + radio + R"(","transmit":)" + (transmit ? "true" : "false") +
           R"(,"radioChannel":"PK1","service":"drill","source":"park","radioMode":"DIG","radioKeyed":false,"claim":null})";
}
static std::string own_row(const std::string& radio) {
    return R"({"radio":")" + radio +
           R"(","transmit":false,"radioChannel":null,"service":null,"radioMode":null,"radioKeyed":false,"claim":null,"driver":"scan-prog","services":["drill"],"why":"its own driver"})";
}

int main() {
    Scratch s("pna_recmap");
    auto core = make_core(s.dir);
    auto ctl = std::make_shared<FakeController>();
    auto gk = std::make_shared<pna::GaleKey>(ctl, (s.dir / "outbox").string());
    core->set_gale_key(gk);
    const std::string legacy = pna::sv::kLegacyRecordingsDir;

    // ---- G: one legacy folder; unchanged ------------------------------------
    {
        const fs::path store = s.dir / "store-g", recs = store / legacy;
        recording(recs, "20991231T010000Z_park", "hd-g:park");
        write(s.dir / "radios-g.json",
              R"({"version":1,"radios":[)"
              R"({"radio":"tx-g","transmit":true,"receive":true,"driver":"ctl-prog","ptt":"gale-key"},)"
              R"({"radio":"scan-g","transmit":false,"receive":true,"driver":"scan-prog"}]})");
        pna::sv::Paths p;
        p.gale_dir = (s.dir / "gale-g").string();
        p.captures = (s.dir / "gale-g/captures").string();
        p.radio_recordings = {recs.string()};
        p.radio_table = (s.dir / "radios-g.json").string();
        pna::sv::set_paths(p);
        ctl->status = R"({"ok":true,"radios":[)" + cat_row("tx-g", true) + "," + own_row("scan-g") + "]}";
        gk->refresh_radio();
        for (int pass = 0; pass < 2; ++pass) {
            pna::JsonValue v = parsed(api(*core, R"({"cmd":"captures_list"})"));
            const pna::JsonValue& c = by(v, "captures", "name", "20991231T010000Z_park");
            CHECK(okv(v) && str(c, "source") == "tx-g" && str(c, "radio_stream") == "tx-g:park" && !has(c, "source_why"));
            CHECK(!has(v, "source_why") && radio_folders_with(v, "tx-g") == 1);
            v = parsed(api(*core, R"({"cmd":"receivers_status"})"));
            CHECK(strings(sub(by(v, "receivers", "radio", "tx-g"), "streams")) == std::vector<std::string>{"hd-g"});
            CHECK(str(by(v, "receivers", "radio", "tx-g"), "receiver") == "hd-g");
            CHECK(sub(by(v, "receivers", "radio", "scan-g"), "streams").arr.empty());
            // The transmitting row names the legacy folder outright: still its.
            write(s.dir / "radios-g.json",
                  R"({"version":1,"radios":[)"
                  R"({"radio":"tx-g","transmit":true,"receive":true,"driver":"ctl-prog","ptt":"gale-key","recordings_dir":")" +
                      legacy + R"("},)"
                      R"({"radio":"scan-g","transmit":false,"receive":true,"driver":"scan-prog"}]})");
        }
    }

    // ---- H: a named folder and an older legacy one, one CAT radio ----------
    {
        const fs::path store = s.dir / "store-h", named = store / "recs-h", old = store / legacy;
        recording(named, "20991231T050000Z_park", "head-h:park");
        recording(old, "20991231T010000Z_park", "old-h:park");
        recording(old, "20991231T020000Z_park", "old-h:park");
        write(s.dir / "radios-h.json",
              R"({"version":1,"radios":[{"radio":"head-h","transmit":true,"receive":true,"driver":"unit-prog","ptt":"unit-send","recordings_dir":"recs-h"}]})");
        write(store / "modem-rx/rx-20991231.jsonl",
              R"({"t":"2099-12-31T02:00:05.000Z","stream":"old-h:park","src":"recording","event":"failed"})" "\n");
        pna::sv::Paths p;
        p.gale_dir = (s.dir / "gale-h").string();
        p.captures = (s.dir / "gale-h/captures").string();
        p.radio_recordings = {named.string(), old.string()};
        p.radio_table = (s.dir / "radios-h.json").string();
        pna::sv::set_paths(p);
        ctl->status = R"({"ok":true,"radios":[)" + cat_row("head-h", true) + "]}";
        gk->refresh_radio();
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"captures_list"})"));
        CHECK(okv(v) && nm(v, "total") == 3 && !has(v, "source_why"));
        const pna::JsonValue& n = by(v, "captures", "name", "20991231T050000Z_park");
        CHECK(str(n, "source") == "head-h" && str(n, "radio_stream") == "head-h:park");
        const pna::JsonValue& o = by(v, "captures", "name", "20991231T010000Z_park");
        CHECK(str(o, "source") == "head-h" && str(o, "stream") == "old-h:park" && str(o, "radio_stream") == "head-h:park");
        CHECK(radio_folders_with(v, "head-h") == 2 && radio_folders_with(v, "") == 0);
        v = parsed(api(*core, R"({"cmd":"receivers_status"})"));
        const pna::JsonValue& h = by(v, "receivers", "radio", "head-h");
        CHECK(strings(sub(h, "streams")) == (std::vector<std::string>{"head-h", "old-h"}) && str(h, "receiver") == "head-h");
        // The legacy folder's head reads as its radio's in the event log.
        v = parsed(api(*core, R"({"cmd":"rx_log"})"));
        CHECK(sub(v, "lines").arr.size() == 1);
        if (sub(v, "lines").arr.size() == 1) {
            const pna::JsonValue& l = sub(v, "lines").arr[0];
            CHECK(str(l, "radio") == "head-h" && str(l, "radio_stream") == "head-h:park");
        }
        // No radio table: neither folder is named; the one CAT radio is both's.
        pna::sv::Paths q = p;
        q.radio_table = (s.dir / "no-such.json").string();
        pna::sv::set_paths(q);
        v = parsed(api(*core, R"({"cmd":"captures_list"})"));
        CHECK(radio_folders_with(v, "head-h") == 2 && !has(v, "source_why"));
    }

    // ---- T: two CAT radios; the legacy folder no row names stays no one's ---
    {
        const fs::path store = s.dir / "store-t", one = store / "recs-1", two = store / "recs-2", old = store / legacy;
        recording(one, "20991231T010000Z_park", "h1:park");
        recording(two, "20991231T020000Z_park", "h2:park");
        recording(old, "20991231T000000Z_park", "h0:park");
        write(s.dir / "radios-t.json",
              R"({"version":1,"radios":[)"
              R"({"radio":"cat-1","transmit":true,"receive":true,"driver":"ctl-prog","ptt":"gale-key","recordings_dir":"recs-1"},)"
              R"({"radio":"cat-2","transmit":false,"receive":true,"driver":"ctl-prog","recordings_dir":"recs-2"}]})");
        pna::sv::Paths p;
        p.gale_dir = (s.dir / "gale-t").string();
        p.captures = (s.dir / "gale-t/captures").string();
        p.radio_recordings = {one.string(), two.string(), old.string()};
        p.radio_table = (s.dir / "radios-t.json").string();
        pna::sv::set_paths(p);
        ctl->status = R"({"ok":true,"radios":[)" + cat_row("cat-1", true) + "," + cat_row("cat-2", false) + "]}";
        gk->refresh_radio();
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"captures_list"})"));
        CHECK(okv(v) && nm(v, "total") == 3);
        const pna::JsonValue& a = by(v, "captures", "name", "20991231T010000Z_park");
        const pna::JsonValue& b = by(v, "captures", "name", "20991231T020000Z_park");
        const pna::JsonValue& z = by(v, "captures", "name", "20991231T000000Z_park");
        CHECK(str(a, "source") == "cat-1" && str(a, "radio_stream") == "cat-1:park");
        CHECK(str(b, "source") == "cat-2" && str(b, "radio_stream") == "cat-2:park");
        CHECK(is_null(z, "source") && is_null(z, "radio_stream") && contains(str(z, "source_why"), legacy) &&
              contains(str(z, "source_why"), "more than one radio by CAT"));
        CHECK(contains(str(v, "source_why"), legacy) && radio_folders_with(v, "") == 1);
        v = parsed(api(*core, R"({"cmd":"receivers_status"})"));
        CHECK(strings(sub(by(v, "receivers", "radio", "cat-1"), "streams")) == std::vector<std::string>{"h1"});
        CHECK(strings(sub(by(v, "receivers", "radio", "cat-2"), "streams")) == std::vector<std::string>{"h2"});
        // Two rows naming one folder outright: no one's, and why.
        write(s.dir / "radios-t.json",
              R"({"version":1,"radios":[)"
              R"({"radio":"cat-1","transmit":true,"receive":true,"recordings_dir":"recs-1"},)"
              R"({"radio":"cat-2","transmit":false,"receive":true,"recordings_dir":"recs-1"}]})");
        v = parsed(api(*core, R"({"cmd":"captures_list"})"));
        const pna::JsonValue& a2 = by(v, "captures", "name", "20991231T010000Z_park");
        CHECK(is_null(a2, "source") && contains(str(a2, "source_why"), "more than one radio-table row"));
    }

    core->set_gale_key(nullptr);
    core.reset();
    return check::report("test_recordings_map");
}
