// Stage 2, the sweep (greybeard-ale #18; docs/api.md, "Services"): a service is
// a table file and nothing else. A third service, added by its table alone, is
// listed, routed, refused across, turned off and on, and keeps its own identity
// and word log. The services worked go to the station controller, and the
// core's scanner calls go through it. Every call, label and dial is made up.
#include "../src/link_monitor.h"
#include "../src/ops.h"
#include "../src/services.h"
#include "../src/settings.h"
#include "../src/station_view.h"
#include "radio_calls_fixture.h"

#include <sys/stat.h>

#include <ctime>

using namespace rc;

namespace {

std::string replace_all(std::string s, const std::string& a, const std::string& b) {
    for (size_t at = s.find(a); at != std::string::npos; at = s.find(a, at + b.size())) s.replace(at, a.size(), b);
    return s;
}

std::string slurp(const fs::path& p) {
    std::ifstream f(p);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void put_table(const fs::path& dir, const std::string& name, const std::string& text) {
    write(dir / (name + ".json"), text);
    fs::permissions(dir / (name + ".json"),
                    fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read | fs::perms::others_read);
}

// A table for a service no code names: the amateur fixture's shape, its own
// name, folders, rules and identity file.
std::string third_table(const std::string& name, bool worked) {
    std::string t = slurp(test_services_source_dir() + "/amateur.json");
    t = replace_all(t, "\"service\": \"amateur\"", "\"service\": \"" + name + "\"");
    t = replace_all(t, "\"display_name\": \"Amateur\"", "\"display_name\": \"Drill net\"");
    t = replace_all(t, "\"worked\": true", std::string("\"worked\": ") + (worked ? "true" : "false"));
    t = replace_all(t, "amateur/", name + "/");
    t = replace_all(t, "\"reference_old_s\": 259200", "\"reference_old_s\": 3600");
    t = replace_all(t, "\"names_private\": false", "\"names_private\": true");
    t = replace_all(t, "\"park_channel\": null", "\"park_channel\": \"DRILL-1\"");
    // Its own call pattern.
    const size_t a = t.find("\"call_pattern\": \""), b = t.find("\",\n", a);
    t.replace(a, b - a + 1, "\"call_pattern\": \"^TEST[A-Z0-9]+$\"");
    return t;
}

const pna::JsonValue* entry(const pna::JsonValue& list, const std::string& service) {
    const pna::JsonValue* a = list.get("services");
    if (!a || !a->is_array()) return nullptr;
    for (auto& e : a->arr)
        if (str(e, "service") == service) return &e;
    return nullptr;
}

bool names(const pna::JsonValue& v, const std::string& key, const std::string& name) {
    const pna::JsonValue* a = v.get(key);
    if (!a || !a->is_array()) return false;
    for (auto& e : a->arr)
        if (e.type == pna::JsonValue::Type::String && e.s == name) return true;
    return false;
}

// The drill table with its own identity on composed messages: the two optional
// columns (docs/api.md, compose_form, "Where the identity defaults come from").
std::string with_identity(std::string t, const std::string& prefix, const std::string& channel) {
    return replace_all(t, "\"names_private\": true",
                       "\"names_private\": true,\n    \"originator_prefix\": \"" + prefix +
                           "\",\n    \"channel_designator\": \"" + channel + "\"");
}

// compose_form's defaults, by field key.
std::map<std::string, std::string> form_defaults(pna::Core& core, const std::string& service) {
    std::map<std::string, std::string> out;
    pna::JsonValue v = parsed(api(core, R"({"cmd":"compose_form","template":"COMSPOT","procedure":"ACP127_PLAINDRESS")" +
                                            std::string(service.empty() ? "" : R"(,"service":")" + service + "\"") + "}"));
    if (const pna::JsonValue* f = v.get("fields"))
        for (auto& e : f->arr) out[str(e, "key")] = str(e, "default");
    return out;
}

bool no_freq(const std::string& s) { return s.find("khz") == std::string::npos && s.find("7102") == std::string::npos; }

}  // namespace

int main() {
    Scratch s("pna_svc_s2");
    const fs::path tables = s.dir / "tables", gale = s.dir / "gale";
    fs::create_directories(tables);
    fs::create_directories(gale);
    for (const char* n : {"amateur", "mars"}) put_table(tables, n, slurp(test_services_source_dir() + "/" + n + ".json"));
    // The third service, and one whose table is not worked: table files only.
    put_table(tables, "drill", with_identity(third_table("drill", true), "DRILL NET", "DRL"));
    put_table(tables, "spare", third_table("spare", false));

    pna::Services::Options so;
    so.require_root = false;
    std::vector<std::string> refused;
    std::shared_ptr<const pna::Services> svc = pna::Services::load(tables.string(), so, &refused);
    CHECK(refused.empty() && svc->valid("drill") && svc->valid("spare") && !svc->valid("nosuch"));

    // A table missing a column the loader requires is refused whole.
    {
        std::string t = replace_all(third_table("broken", true), ",\n    \"names_private\": true", "");
        std::vector<std::string> r;
        auto one = pna::Services::from_texts({{"broken", t}}, &r);
        CHECK(!one->valid("broken") && r.size() == 1 && contains(r[0], "missing column messages.names_private"));
    }

    // ---- the identity columns: optional, and checked when there ------------------
    {
        // A table without them loads, and gives none; the MARS fixture's gives its words.
        CHECK(svc->find("amateur") && svc->find("amateur")->originator_prefix.empty() &&
              svc->find("amateur")->channel_designator.empty());
        CHECK(svc->find("mars") && svc->find("mars")->originator_prefix == "MARS STATION" &&
              svc->find("mars")->channel_designator == "MMM");
        CHECK(svc->find("drill") && svc->find("drill")->originator_prefix == "DRILL NET" &&
              svc->find("drill")->channel_designator == "DRL");
        std::vector<std::string> r;
        auto bad = pna::Services::from_texts(
            {{"slash", with_identity(third_table("slash", true), "DRILL/NET", "DRL")},
             {"lower", with_identity(third_table("lower", true), "Drill net", "DRL")},
             {"chan", with_identity(third_table("chan", true), "DRILL NET", "DR")},
             {"chanlow", with_identity(third_table("chanlow", true), "DRILL NET", "drl")}},
            &r);
        CHECK(r.size() == 4 && !bad->valid("slash") && !bad->valid("lower") && !bad->valid("chan") &&
              !bad->valid("chanlow"));
        int prefix_refusals = 0, chan_refusals = 0;
        for (auto& x : r) {
            prefix_refusals += contains(x, "messages.originator_prefix is not");
            chan_refusals += contains(x, "messages.channel_designator is not three capital letters");
        }
        CHECK(prefix_refusals == 2 && chan_refusals == 2);
    }

    auto core = std::make_unique<pna::Core>(pna::CoreConfig{"STA-A", (s.dir / "STA-A.db").string(), 3, 1, true},
                                            std::make_unique<pna::LoopbackModem>(0));
    core->set_services(svc);
    auto ops = std::make_shared<pna::Ops>("STA-A", (s.dir / "STA-A-ops.db").string());
    core->set_ops(ops);
    {
        pna::settings::Start st;
        st.db_dir = s.dir.string();
        st.gale_dir = gale.string();
        pna::settings::init(st);
        pna::sv::Paths p;
        p.gale_dir = gale.string();
        pna::sv::set_paths(p);
    }
    std::shared_ptr<pna::LinkMonitor> link;
    pna::settings::set_services(svc, [&](const std::vector<std::string>& on) {
        core->set_services_on(on);
        return link ? link->set_services_on(on) : std::string("no station controller carries the scan");
    });
    core->set_services_on(pna::settings::services_worked());

    // ---- listed, with its own rules, from its table alone --------------------
    std::string raw = api(*core, R"({"cmd":"services_list"})");
    pna::JsonValue v = parsed(raw);
    CHECK(okv(v) && no_freq(raw) && raw.find("_hz") == std::string::npos);
    const pna::JsonValue* d = entry(v, "drill");
    CHECK(d && str(*d, "display_name") == "Drill net" && bl(*d, "worked") && bl(*d, "can_turn_on"));
    CHECK(d && bl(*d, "transmit") && bl(*d, "listen_only") && !bl(*d, "keys") && bl(*d, "identity"));
    CHECK(d && nm(*d, "reference_old_s") == 3600 && bl(*d, "names_private") && str(*d, "trim") == "auto_only");
    CHECK(d && d->get("id") && nm(*d->get("id"), "interval_s") == 600 && str(*d->get("id"), "form") == "cw");
    CHECK(d && names(*d, "formats", "PLAIN") && str(*d, "park_channel") == "DRILL-1");
    const pna::JsonValue* sp = entry(v, "spare");
    CHECK(sp && !bl(*sp, "worked") && !bl(*sp, "can_turn_on"));
    CHECK(names(v, "worked", "drill") && names(v, "worked", "mars") && !names(v, "worked", "spare"));

    // ---- compose defaults: each service's identity from its table ---------------
    {
        // The amateur service names no prefix and no channel letters: the call alone.
        auto am = form_defaults(*core, "amateur");
        CHECK(am["from"] == "STA-A" && am["msgid_from"] == "STA-A" && am["channel"].empty());
        for (auto& [k, d] : am) CHECK(!contains(d, "MARS") && !contains(d, "MMM"));
        // MARS keeps its words, because its table carries them.
        auto ma = form_defaults(*core, "mars");
        CHECK(ma["from"] == "MARS STATION STA-A" && ma["msgid_from"] == "MARS STATION STA-A" && ma["channel"] == "MMM");
        // A service no code names, by its table alone.
        auto dr = form_defaults(*core, "drill");
        CHECK(dr["from"] == "DRILL NET STA-A" && dr["msgid_from"] == "DRILL NET STA-A" && dr["channel"] == "DRL");
        // No service, or one with no table: none.
        auto none = form_defaults(*core, "");
        CHECK(none["from"] == "STA-A" && none["channel"].empty());
        // A name with no table is refused, never read as MARS or any default.
        pna::JsonValue ns = parsed(api(*core, R"({"cmd":"compose_form","template":"COMSPOT","service":"nosuch"})"));
        CHECK(!okv(ns) && contains(str(ns, "error"), "no table for service `nosuch`"));
        // The checked message carries them: FM and MSGID from the defaults.
        pna::JsonValue c = parsed(api(*core, R"({"cmd":"compose_check","service":"amateur","template":"COMSPOT",)"
                                             R"("procedure":"ACP127_PLAINDRESS","routing":"UHAAAA","to":"UHAAAA/TEST NET",)"
                                             R"("channel":"ABC","area":"AREA 1","remarks":"TEST"})"));
        CHECK(okv(c) && bl(c, "ready") && contains(str(c, "preview"), "FM STA-A\r") &&
              contains(str(c, "preview"), "MSGID/COMSPOT/STA-A/") && !contains(str(c, "preview"), "MARS"));
        c = parsed(api(*core, R"({"cmd":"compose_check","service":"mars","template":"COMSPOT",)"
                               R"("procedure":"ACP127_PLAINDRESS","routing":"UHAAAA","to":"UHAAAA/TEST NET",)"
                               R"("area":"AREA 1","remarks":"TEST"})"));
        CHECK(okv(c) && bl(c, "ready") && contains(str(c, "preview"), "VZCZCMMM001") &&
              contains(str(c, "preview"), "FM MARS STATION STA-A\r") &&
              contains(str(c, "preview"), "MSGID/COMSPOT/MARS STATION STA-A/"));
        // ACP 127 always sends channel letters: with none from the table, the field asks for them.
        c = parsed(api(*core, R"({"cmd":"compose_check","service":"amateur","template":"COMSPOT",)"
                               R"("procedure":"ACP127_PLAINDRESS","routing":"UHAAAA","to":"UHAAAA/TEST NET",)"
                               R"("area":"AREA 1","remarks":"TEST"})"));
        bool asks = false;
        if (const pna::JsonValue* is = c.get("issues"))
            for (auto& i : is->arr) asks = asks || (str(i, "field") == "channel" && str(i, "level") == "error");
        CHECK(okv(c) && !bl(c, "ready") && asks);
    }

    // ---- book, channels and the route function ---------------------------------
    CHECK(okv(parsed(api(*core, R"({"cmd":"book_put","name":"DRILL ONE","call":"TEST-DR1","service":"drill"})"))));
    CHECK(okv(parsed(api(*core, R"({"cmd":"book_put","name":"HAM ONE","call":"TEST-HM1","service":"amateur"})"))));
    v = parsed(api(*core, R"({"cmd":"book_put","name":"NOBODY","call":"TEST-NB1","service":"nosuch"})"));
    CHECK(!okv(v) && contains(str(v, "error"), "no table for service `nosuch`"));
    // Every call refuses a service with no table, the reads too: never read as MARS.
    for (const char* line : {R"({"cmd":"word_feed","service":"nosuch"})", R"({"cmd":"identity_get","world":"nosuch"})",
                             R"({"cmd":"channels_list","service":"nosuch"})"}) {
        v = parsed(api(*core, line));
        CHECK(!okv(v) && contains(str(v, "error"), "no table for service `nosuch`"));
    }
    v = parsed(api(*core, R"({"cmd":"channel_put","name":"DR1","service":"drill","label":"DRILL-1"})"));
    CHECK(okv(v) && str(v, "service") == "drill");
    v = parsed(api(*core, R"({"cmd":"channels_list"})"));
    {
        bool found = false;
        for (auto& c : v.get("channels")->arr) found = found || (str(c, "name") == "DR1" && str(c, "service") == "drill");
        CHECK(found);
    }
    std::string err;
    const std::string sent = core->submit("TEST-DR1", 'R', "A DRILL MESSAGE", &err, pna::SendOpts::in("drill", "", "PLAIN"));
    CHECK(!sent.empty() && core->get(sent) && core->get(sent)->world == "drill");
    CHECK(core->submit("TEST-HM1", 'R', "ACROSS", &err, pna::SendOpts::in("drill", "", "PLAIN")).empty() &&
          contains(err, "crossing") && contains(err, "drill") && contains(err, "amateur"));
    CHECK(core->submit("TEST-DR1", 'R', "ACROSS", &err, pna::SendOpts::in("mars")).empty() && contains(err, "crossing"));
    CHECK(core->submit("TEST-DR1", 'R', "ON ITS CHANNEL", &err, pna::SendOpts::in("drill", "DR1", "PLAIN")).size() > 0);
    // Its formats are not its table's list: every plain format goes, and a
    // format enciphered by definition does not, its cipher lock being plaintext.
    CHECK(!core->submit("TEST-DR1", 'R', "X", &err, pna::SendOpts::in("drill", "", "ACP127_PLAINDRESS")).empty());
    {
        pna::SendOpts cod = pna::SendOpts::in("drill", "", "ACP127_CODRESS");
        cod.enciphered = false;
        CHECK(core->submit("TEST-DR1", 'R', "X", &err, cod).empty() &&
              contains(err, "ACP127_CODRESS is enciphered by definition; the drill service is locked to plaintext"));
    }
    // No automatic mode: its table lists none.
    CHECK(contains(core->auto_refusal("TEST-DR1", "drill", "routing"), "allows no automatic mode routing"));

    // ---- turned off and on: from what the core works, never from its records ---
    v = parsed(api(*core, R"({"cmd":"settings_set","key":"services","value":"amateur mars"})"));
    CHECK(okv(v) && names(v, "turned_off", "drill") && !names(v, "services", "drill"));
    CHECK(!core->service_on("drill"));
    CHECK(core->submit("TEST-DR1", 'R', "WHILE OFF", &err, pna::SendOpts::in("drill", "", "PLAIN")).empty() &&
          contains(err, "the drill service is off on this station"));
    v = parsed(api(*core, R"({"cmd":"services_list"})"));
    CHECK(entry(v, "drill") && !bl(*entry(v, "drill"), "worked") && bl(*entry(v, "drill"), "can_turn_on"));
    CHECK(!names(v, "worked", "drill") && ops->book_get("DRILL ONE"));
    v = parsed(api(*core, R"({"cmd":"settings_set","key":"services","value":"amateur drill mars"})"));
    CHECK(okv(v) && names(v, "turned_on", "drill"));
    CHECK(!core->submit("TEST-DR1", 'R', "ON AGAIN", &err, pna::SendOpts::in("drill", "", "PLAIN")).empty());
    // A table not worked can never be turned on.
    v = parsed(api(*core, R"({"cmd":"settings_set","key":"services","value":"spare"})"));
    CHECK(!okv(v) && contains(str(v, "error"), "cannot be turned on") && core->service_on("drill"));

    // ---- its identity, from its table's identity file ------------------------------
    v = parsed(api(*core, R"({"cmd":"identity_set","service":"drill","addresses":"testdr0"})"));
    CHECK(okv(v) && str(v, "service") == "drill" && !bl(v, "listen_only"));
    CHECK(slurp(gale / "drill/own_address.txt").find("\nTESTDR0\n") != std::string::npos);
    CHECK(!fs::exists(gale / "amateur/own_address.txt"));  // the amateur file is untouched
    v = parsed(api(*core, R"({"cmd":"identity_get","service":"drill"})"));
    CHECK(okv(v) && bl(v, "file_found") && sub(v, "addresses").arr.size() == 1);
    // services_list: the file read, its calls listed, and no own_error.
    {
        const pna::JsonValue sl = parsed(api(*core, R"({"cmd":"services_list"})"));
        const pna::JsonValue* dr = entry(sl, "drill");
        CHECK(dr && bl(*dr, "identity_found") && sub(*dr, "addresses").arr.size() == 1);
        CHECK(dr && dr->get("own_error") && dr->get("own_error")->type == pna::JsonValue::Type::Null);
    }
    v = parsed(api(*core, R"({"cmd":"identity_get","service":"mars"})"));
    CHECK(!okv(v) && contains(str(v, "error"), "keys without a call of its own"));
    v = parsed(api(*core, R"({"cmd":"identity_get"})"));
    CHECK(okv(v) && v.get("identities") && v.get("identities")->arr.size() == 3);  // amateur, drill, spare
    // Three services name an identity file: identity_set needs its service.
    v = parsed(api(*core, R"({"cmd":"identity_set","addresses":"TESTX1"})"));
    CHECK(!okv(v) && contains(str(v, "error"), "name the service"));

    // ---- its words, in its own log (data.word_log), never another's ---------------
    {
        const double now = static_cast<double>(std::time(nullptr));
        char line[256];
        std::snprintf(line, sizeof line,
                      R"({"unix":%.1f,"khz":7102.5,"sinad":9.0,"type":"TO","chars":"TES","word":"0x123456"})"
                      "\n"
                      R"({"unix":%.1f,"khz":7102.5,"sinad":9.0,"type":"TIS","chars":"TEST-DR9","word":"0x654321"})"
                      "\n",
                      now - 5, now - 4.5);
        write(gale / "drill/words/words-20991231.jsonl", line);
        raw = api(*core, R"({"cmd":"word_feed","service":"drill"})");
        v = parsed(raw);
        CHECK(okv(v) && bl(v, "available") && str(v, "service") == "drill" && str(v, "world") == "drill" && no_freq(raw));
        CHECK(sub(v, "transmissions").arr.size() == 1 &&
              str(sub(v, "transmissions").arr[0], "service") == "drill" &&
              // Labels only: the core's plan holds no dial, so a dial the scanner's plan
              // doesn't name is "unlisted", never a frequency.
              str(sub(v, "transmissions").arr[0], "channel") == "unlisted");
        v = parsed(api(*core, R"({"cmd":"word_feed","service":"amateur"})"));
        CHECK(okv(v) && !bl(v, "available"));  // the amateur log is its own, and there is none
        // The service's own call is known to be of that service.
        CHECK(core->call_service("TESTDR0") == "drill" && core->call_service("TESTZZ9").empty());
    }

    // ---- the scan, through the station controller ----------------------------------
    std::vector<std::string> on_held = {"amateur", "drill", "mars"};
    FakeSocket ctl((s.dir / "ctl.sock").string(), [&](const std::string& line) -> std::string {
        pna::JsonValue q;
        if (!pna::parse_json(line, q) || !q.is_object()) return R"({"ok":false,"reason":"not JSON"})";
        const std::string cmd = str(q, "cmd");
        if (cmd == "scan_status") {
            std::string svcs;
            for (const char* n : {"amateur", "drill", "mars"}) {
                bool on = std::find(on_held.begin(), on_held.end(), n) != on_held.end();
                svcs += std::string(svcs.empty() ? "" : ",") + "\"" + n + "\":{\"worked\":true,\"on\":" +
                        (on ? "true" : "false") + ",\"scanned\":" + (on ? "true" : "false") + ",\"why\":\"\"}";
            }
            return R"({"ok":true,"receivers":[{"radio":"rsp2","driver":"ale-scan","reachable":true,"why":"",)"
                   R"("services":["drill"],"scanner":{"state":"scan","plan":"merged","windows":2,"window":1,)"
                   R"("channel_labels":["DRILL-1"],"channel_count":1,"channel_worlds":["drill"],"world":"both",)"
                   R"("trim_available":true,"trim_active":false}}],"services":{)" + svcs + "}}";
        }
        if (cmd == "services_on") {
            on_held.clear();
            for (auto& e : q.get("on")->arr) on_held.push_back(e.s);
            return R"({"ok":true,"on":[],"scanned":[],"radio":"rsp2","plan":"merged","why":""})";
        }
        if (cmd == "scan_hold") return R"({"ok":true,"radio":"rsp2","order":"hold","window":1,"seconds":600})";
        if (cmd == "scan_release") return R"({"ok":true,"released":["rsp2"]})";
        if (cmd == "scan_record") return R"({"ok":true,"radio":"rsp2","order":"record","channel":"DR1","seconds":30})";
        if (cmd == "scan_trim")
            return str(q, "service") == "mars" ? std::string(R"({"ok":false,"reason":"service mars has no trim"})")
                                               : std::string(R"({"ok":true,"radio":"rsp2","service":"drill","trim_active":true})");
        if (cmd == "scan_identity") return R"({"ok":true,"radio":"rsp2","service":"drill","own":["TESTDR0"],"listen_only":false,"own_error":null})";
        return R"({"ok":false,"reason":"unknown request"})";
    });
    link = std::make_shared<pna::LinkMonitor>((s.dir / "ctl.sock").string(), 60000, true);
    link->poll_once();
    core->set_link_monitor(link);
    CHECK(link->state().reachable && link->state().plan == "merged" && link->state().radio == "rsp2");

    // The services worked go down whole, on every change.
    v = parsed(api(*core, R"({"cmd":"settings_set","key":"services","value":"amateur mars"})"));
    CHECK(okv(v) && str(v, "controller") == "told" && (on_held == std::vector<std::string>{"amateur", "mars"}));
    v = parsed(api(*core, R"({"cmd":"settings_set","key":"services","value":"amateur drill mars"})"));
    CHECK(okv(v) && str(v, "controller") == "told" && on_held.size() == 3);

    // The scanner's status, with the retired world fields gone and no dial.
    raw = api(*core, R"({"cmd":"scanner_status"})");
    v = parsed(raw);
    CHECK(okv(v) && str(v, "view") == "scanning" && no_freq(raw));
    CHECK(!sub(v, "scanner").get("world") && !sub(v, "scanner").get("channel_worlds") &&
          sub(v, "scanner").get("channel_services") && sub(v, "scanner").get("channel_services")->arr[0].s == "drill");

    // The orders, as the controller's requests.
    CHECK(okv(parsed(api(*core, R"({"cmd":"scanner_hold","window":"1","seconds":"60"})"))));
    CHECK(okv(parsed(api(*core, R"({"cmd":"scanner_release"})"))));
    CHECK(okv(parsed(api(*core, R"({"cmd":"scanner_record","channel":"DR1","seconds":"30"})"))));
    CHECK(okv(parsed(api(*core, R"({"cmd":"scanner_trim","on":"Y","service":"drill"})"))));
    v = parsed(api(*core, R"({"cmd":"scanner_trim","on":"Y","service":"mars"})"));
    CHECK(!okv(v) && str(v, "error") == "service mars has no trim");
    // Two services worked have a trim rule (amateur and drill): name one.
    v = parsed(api(*core, R"({"cmd":"scanner_trim","on":"Y"})"));
    CHECK(!okv(v) && contains(str(v, "error"), "name the service to trim"));
    v = parsed(api(*core, R"({"cmd":"scanner_plan","name":"night.plan"})"));
    CHECK(!okv(v) && str(v, "error") == "the scan plan comes from the service tables");
    v = parsed(api(*core, R"({"cmd":"identity_set","service":"drill","addresses":"TESTDR0"})"));
    CHECK(okv(v) && bl(v, "scanner_reloaded") && sub(v, "scanner_own").arr.size() == 1);
    {
        std::vector<std::string> seen;
        for (auto& l : ctl.lines()) {
            pna::JsonValue q;
            if (pna::parse_json(l, q) && q.is_object() && str(q, "cmd") != "scan_status") seen.push_back(l);
        }
        CHECK(seen.size() == 8);
        if (seen.size() == 8) {
            CHECK(contains(seen[0], "\"cmd\":\"services_on\"") && contains(seen[0], "[\"amateur\",\"mars\"]"));
            CHECK(contains(seen[2], "\"cmd\":\"scan_hold\"") && contains(seen[2], "\"plan\":\"merged\"") &&
                  contains(seen[2], "\"window\":1") && contains(seen[2], "\"seconds\":60"));
            CHECK(seen[3] == R"({"cmd":"scan_release"})");
            CHECK(contains(seen[4], "\"cmd\":\"scan_record\"") && contains(seen[4], "\"channel\":\"DR1\"") &&
                  contains(seen[4], "\"service\":\"drill\""));
            CHECK(contains(seen[5], "\"cmd\":\"scan_trim\"") && contains(seen[5], "\"service\":\"drill\"") &&
                  contains(seen[5], "\"on\":true"));
            CHECK(contains(seen[6], "\"cmd\":\"scan_trim\"") && contains(seen[6], "\"service\":\"mars\""));
            CHECK(seen[7] == R"({"cmd":"scan_identity","service":"drill"})");
        }
        bool identity = false;
        for (auto& l : ctl.lines()) identity = identity || contains(l, R"({"cmd":"scan_identity","service":"drill"})");
        CHECK(identity);
        for (auto& l : ctl.lines()) CHECK(no_freq(l) && !contains(l, "reload-identity"));
    }

    return check::report("test_services_s2");
}
