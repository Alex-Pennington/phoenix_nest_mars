// The station's settings: see settings.h.
#include "settings.h"

#include "records.h"

#include "config.h"
#include "first_start.h"
#include "frame.h"
#include "json.h"
#include "services.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace pna {
namespace settings {

namespace {

Row op(std::string key, std::string group, std::string label, std::string type, std::string def, std::string help) {
    Row r;
    r.key = std::move(key);
    r.group = std::move(group);
    r.label = std::move(label);
    r.type = std::move(type);
    r.def = std::move(def);
    r.help = std::move(help);
    return r;
}
Row num(std::string key, std::string group, std::string label, long long lo, long long hi, std::string unit,
        std::string def, std::string help) {
    Row r = op(std::move(key), std::move(group), std::move(label), "int", std::move(def), std::move(help));
    r.lo = lo;
    r.hi = hi;
    r.unit = std::move(unit);
    return r;
}
Row pick(std::string key, std::string group, std::string label, std::vector<std::string> choices, std::string def,
         std::string help) {
    Row r = op(std::move(key), std::move(group), std::move(label), "choice", std::move(def), std::move(help));
    r.choices = std::move(choices);
    return r;
}
Row locked(std::string key, std::string group, std::string label, std::string type = "text") {
    Row r = op(std::move(key), std::move(group), std::move(label), std::move(type), "", "");
    r.cls = "locked";
    r.help = "Host plumbing: set in appliance.conf, not from the kiosk.";
    return r;
}

std::vector<Row> make_table() {
    std::vector<Row> t;
    // ---- Station ----
    {
        Row r = op("station", "Station", "Station call", "call", "",
                   "This station's call: letters A-Z, digits and -, at most 16.");
        r.gate = "confirm";
        r.warning = "A new call starts its own message store at the next start; the old one is kept. "
                    "New station keys are made for it: read the new fingerprint to your keymaster by voice.";
        t.push_back(r);
    }
    t.push_back(op("tx-mode", "Station", "Modem mode", "text", "",
                   "The gale-tx mode the station sends in, like 600S."));
    {
        Row r = op("service-calls", "Station", "Calls in each service", "action", "",
                   "The calls this station answers to and identifies with in each service whose table names its own "
                   "call file. Each service keeps its own.");
        r.call = "identity_set";
        t.push_back(r);
    }
    {
        Row r = op("cipher", "Station", "Cipher", "action", "", "Install or remove the station's cipher module.");
        r.call = "cipher_install, cipher_remove";
        t.push_back(r);
    }
    // ---- Services (greybeard-ale #18 stage 2) ----
    {
        // Its choices and default are the services whose table is marked worked.
        Row r = op("services", "Services", "Services this station works", "list", "",
                   "The services the station works now. Services never share traffic: nothing is ever forwarded or "
                   "copied between them. A service turned off keeps its records; its channels leave the scan.");
        r.applies = "now";
        t.push_back(r);
    }
    // world retired: the station has a list of services worked (`services`).
    // tx-world retired (greybeard-ale #18 v2.2): a send carries its own service.
    // ---- Keying (design section 8) ----
    {
        Row r = pick("ptt-line", "Keying", "PTT line", {"RTS", "DTR"}, "",
                     "The interface's serial line that keys the radio. It must match switch S1001 in the SCU-17. "
                     "The radio isn't keyed until this is set.");
        r.applies = "now";
        t.push_back(r);
    }
    {
        Row r = op("cat-ptt", "Keying", "Key by CAT command", "bool", "no",
                   "Key the radio with a CAT command in place of the PTT line. Off unless you turn it on.");
        r.gate = "confirm";
        r.applies = "now";
        r.warning = "CAT keying goes over the CAT line: a kill switch on the PTT line won't stop it.";
        t.push_back(r);
    }
    // ---- Display (design 6.4) ----
    {
        Row r = op("engineering-readouts", "Display", "Engineering readouts", "bool", "no",
                   "Developer and engineer readouts on the operator's screens. Off unless turned on.");
        r.applies = "now";
        t.push_back(r);
    }
    {
        // One row selects the screen profile and the language: "<profile>:<lang>" (greybeard-ale #166).
        // A language is added by one more entry in this list. new:ste is Simplified Technical English (ASD-STE100, #165);
        // gale-web words it for the new profile only, so classic:ste is not offered.
        Row r = pick("screen-profile", "Display", "Screen profile and language",
                     {"new:en", "classic:en", "new:ste"}, "new:en",
                     "The screens' layout and the language of their words, as profile:language.");
        r.applies = "now";
        t.push_back(r);
    }
    // ---- Traffic ----
    t.push_back(op("no-acks", "Traffic", "Don't answer with ACKs", "bool", "no",
                   "Received messages are not answered with an ACK."));
    t.push_back(num("max-attempts", "Traffic", "Tries before a message fails", 1, 20, "", "3",
                    "Modem failures before a message is marked failed."));
    t.push_back(num("ack-timeout", "Traffic", "Wait for an ACK", 0, 3600, "s", "120",
                    "Seconds to wait for an ACK before sending again; 0 never sends again."));
    t.push_back(num("ack-retries", "Traffic", "Sends again without an ACK", 0, 10, "", "2",
                    "Sends after the first before a message waits as unacked."));
    t.push_back(num("tx-gap", "Traffic", "Quiet time before keying", 0, 120, "s", "6",
                    "Quiet seconds after any send or receive before the station sends."));
    t.push_back(op("link-gate", "Traffic", "Send only with a link", "bool", "no",
                   "Hold each message until the radio reports a link to its station."));
    t.push_back(num("link-wait", "Traffic", "Give up without a link", 0, 86400, "s", "0",
                    "With send only with a link: give up on a message after this long; 0 waits."));
    t.push_back(op("handling", "Traffic", "Handling times", "list", "10,30,180,360",
                   "Minutes before an unsent FLASH, IMMEDIATE, PRIORITY and ROUTINE message is logged as late "
                   "(four numbers; 0 turns one off)."));
    t.push_back(num("expire-h", "Traffic", "Expire after", 0, 720, "h", "0",
                    "Hours after filing that a message still queued, held or unacked expires; 0 never."));
    t.push_back(num("parts-hold-h", "Traffic", "Hold incomplete parts", 0, 720, "h", "72",
                    "Hours to hold a message sent in parts for its missing parts; 0 holds forever."));
    t.push_back(num("parts-resend-per-hour", "Traffic", "Parts sent again per hour", 0, 600, "", "12",
                    "Parts sent again from the resend queue, at most this many an hour; 0 no cap."));
    t.push_back(pick("raw-rx-log", "Traffic", "Keep every burst heard", {"on", "off"}, "on",
                     "Keep each burst as heard, one file a day."));
    // ---- Book (ask 30) ----
    {
        Row r = op("book-auto-add-heard", "Book", "Add calls heard to the book", "bool", "no",
                   "A station the core hears and the book doesn't know is added to it, in the service of the "
                   "channel it was heard on. Off unless you turn it on.");
        r.applies = "now";
        t.push_back(r);
    }
    // ---- Host plumbing: locked ----
    for (auto k : {"db-dir", "outbox", "captures", "captures-fallback", "gale-dir", "words", "scan-log", "wwv-dir",
                   "gps-status", "health-file", "idle-cpu-file", "engine-status", "lqa-db", "favourites", "own-address", "scan-plan",
                   "radio-file", "radio-recordings", "radio-table", "store-root", "terminal-dir", "modem-rx", "modem-rx-fallback",
                   "keying-file", "web-root",
                   "rx-schedule-dir", "services-dir", "roundtrip-dir", "roundtrip-trigger"})
        t.push_back(locked(k, "Paths", k));
    for (auto k : {"api-port", "web-port", "s5066-port", "appa-port"}) t.push_back(locked(k, "Ports", k, "int"));
    for (auto k : {"link", "link-socket", "scan-via", "link-poll-ms", "tuner-socket", "controller-socket", "controller-timeout-ms",
                   "gale-key-socket", "gale-key-timeout-ms", "rx-service",
                   "s5066-peers", "s5066-sap", "s5066-ttl",
                   "s5066-confirm", "s5066-broadcast", "loopback-pair", "loopback-bps"})
        t.push_back(locked(k, "Link", k));
    for (auto k : {"tx-cmd", "tx-arg", "tx-level-dbfs", "advisor", "advisor-arg"}) t.push_back(locked(k, "Programs", k));
    // GUIDE's Ask (help_ask): this unit's name for the help runner (alpha-NN, gangleri or har; the core never
    // sends its call), where the runner listens (default 127.0.0.1:7381) and how long to wait for it (default 330 s).
    for (auto k : {"help-unit", "help-runner"}) t.push_back(locked(k, "Programs", k));
    t.push_back(locked("help-timeout-s", "Programs", "help-timeout-s", "int"));
    // Ask 26: the kinds of record the host locked (records.h).
    t.push_back(locked("lock", "Records", "Locked records", "list"));
    return t;
}

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

std::string error_reply(const std::string& why) {
    JsonWriter w;
    w.begin_object().field("ok", false).field("error", why).end_object();
    return w.str();
}

// Written whole: a temp file renamed over it.
bool write_whole(const std::string& path, const std::string& body, mode_t mode, std::string* err) {
    fs::path p(path);
    std::error_code ec;
    if (!p.parent_path().empty()) fs::create_directories(p.parent_path(), ec);
    std::string tmp = path + ".new";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd < 0) {
        *err = "can't write " + tmp;
        return false;
    }
    bool ok = ::write(fd, body.data(), body.size()) == static_cast<ssize_t>(body.size());
    ok = ::fsync(fd) == 0 && ok;
    ::close(fd);
    ::chmod(tmp.c_str(), mode);
    if (ok) fs::rename(tmp, path, ec);
    if (!ok || ec) {
        fs::remove(tmp, ec);
        *err = "can't write " + path;
        return false;
    }
    return true;
}

std::mutex g_mu;
Start g_start;
std::map<std::string, std::string> g_started;  // each value in force at start

const std::set<std::string>& keying_keys() {
    static const std::set<std::string> k = {"ptt-line", "cat-ptt", "engineering-readouts", "screen-profile"};
    return k;
}

std::shared_ptr<const Services> g_services;
std::function<std::string(const std::vector<std::string>&)> g_apply;

// The services whose table is marked worked: the `services` row's choices and default.
std::vector<std::string> worked_tables() {
    std::vector<std::string> out;
    if (g_services)
        for (const Service* x : g_services->all())
            if (x->worked) out.push_back(x->name);
    return out;
}

std::string join_names(const std::vector<std::string>& v) {
    std::string o;
    for (auto& x : v) o += (o.empty() ? "" : " ") + x;
    return o;
}

std::vector<std::string> split_names(const std::string& text) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : text + " ") {
        if (c == ' ' || c == ',' || c == '\t' || c == ';') {
            if (!cur.empty() && std::find(out.begin(), out.end(), cur) == out.end()) out.push_back(cur);
            cur.clear();
        } else {
            cur += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    return out;
}

std::string value_locked(const std::string& key, std::string* source) {
    for (auto* m : {&g_start.op, &g_start.cli, &g_start.config}) {
        auto it = m->find(key);
        if (it != m->end()) {
            if (source) *source = m == &g_start.op ? "operator" : m == &g_start.cli ? "command line" : "config";
            return it->second;
        }
    }
    if (source) *source = "default";
    if (key == "services") return join_names(worked_tables());
    if (key == "keying-file") return (fs::path(g_start.gale_dir) / "keying.json").string();
    if (const Row* r = find(key)) return r->def;
    return "";
}

std::string keying_json_locked(int64_t now) {
    // No tx_world: a send carries its own service (greybeard-ale #18 v2.2).
    std::string ptt = value_locked("ptt-line", nullptr);
    JsonWriter w;
    w.begin_object().field("version", 1);
    if (ptt.empty()) w.field_null("ptt_line");
    else w.field("ptt_line", ptt);
    w.field("cat_ptt", value_locked("cat-ptt", nullptr) == "yes")
        .field("engineering_readouts", value_locked("engineering-readouts", nullptr) == "yes")
        .field("screen_profile", value_locked("screen-profile", nullptr))
        .field("station", value_locked("station", nullptr))
        .field("updated_at", static_cast<long long>(now))
        .end_object();
    return w.str();
}

bool write_keying_locked(int64_t now, std::string* err) {
    std::string path = value_locked("keying-file", nullptr);
    if (path.empty()) return true;
    return write_whole(path, keying_json_locked(now) + "\n", 0644, err);
}

bool save_operator_locked(std::string* err) {
    std::string body = "# Written by appliance-core from the operator's settings (settings_set). Don't edit by hand:\n"
                       "# change them from the kiosk. appliance.conf holds the host's own settings.\n";
    for (auto& [k, v] : g_start.op) body += k + " = \"" + v + "\"\n";
    return write_whole(operator_file(g_start.db_dir), body, 0600, err);
}

void write_row(JsonWriter& w, const Row& r) {
    std::string source, v = value_locked(r.key, &source);
    w.begin_object()
        .field("key", r.key)
        .field("group", r.group)
        .field("label", r.label)
        .field("type", r.type)
        .field("class", r.cls)
        .field("gate", r.gate)
        .field("applies", r.applies);
    const std::vector<std::string> choices = r.key == "services" ? worked_tables() : r.choices;
    if (!choices.empty() || r.key == "services") {
        w.begin_array("choices");
        for (auto& c : choices) w.field("", c);
        w.end_array();
    }
    if (r.type == "int") w.field("min", r.lo).field("max", r.hi);
    if (!r.unit.empty()) w.field("unit", r.unit);
    if (r.type == "action") {
        w.field("call", r.call);
    } else {
        w.field("value", v).field("default", r.key == "services" ? join_names(worked_tables()) : r.def).field("source", source);
        auto it = g_started.find(r.key);
        w.field("pending_restart", r.applies == "restart" && it != g_started.end() && it->second != v);
    }
    if (!r.help.empty()) w.field("help", r.help);
    if (!r.warning.empty()) w.field("warning", r.warning);
    w.end_object();
}

std::string settings_list(std::map<std::string, std::string>& req) {
    std::string group = req["group"];
    bool all = req["all"] == "Y" || req["all"] == "true";
    std::lock_guard<std::mutex> g(g_mu);
    JsonWriter w;
    w.begin_object().field("ok", true).begin_array("settings");
    for (auto& r : table()) {
        if (r.cls == "locked" && !all) continue;
        if (!group.empty() && lower(r.group) != lower(group)) continue;
        write_row(w, r);
    }
    w.end_array().field("file", "operator-settings");
    records::write(w);  // ask 26: each kind of record and its class
    w.end_object();
    return w.str();
}

std::string settings_set(std::map<std::string, std::string>& req, int64_t now, bool reset) {
    // `world` retired: read as `services` for one release. A service's name
    // works that one alone, and `both` every service the row allows.
    if (find(req["key"]) == nullptr && lower(trim(req["key"])) == "world") {
        req["key"] = "services";
        if (!reset && lower(trim(req["value"])) == "both") req["value"] = join_names(worked_tables());
    }
    const Row* r = find(req["key"]);
    if (!r) return error_reply("key: no setting " + req["key"] + " (settings_list)");
    if (r->cls == "locked")
        return error_reply(r->key + " is host plumbing: it is set in appliance.conf, not from the kiosk");
    if (r->type == "action") return error_reply(r->key + " is set with " + r->call);
    std::string norm, err;
    if (!reset) {
        if (!req.count("value")) return error_reply("value: the new value (settings_list shows each one's range)");
        if (!check(*r, req["value"], &norm, &err)) return error_reply(r->key + ": " + err);
    }
    std::lock_guard<std::mutex> g(g_mu);
    Start before = g_start;
    std::string old = value_locked(r->key, nullptr);
    if (reset) g_start.op.erase(r->key);
    else g_start.op[r->key] = norm;
    std::string now_v = value_locked(r->key, nullptr);
    // The gate: a change that needs the operator's yes says why, and waits.
    bool confirmed = req["confirm"] == "Y" || req["confirm"] == "true";
    bool gated = r->gate == "confirm" && now_v != old && (r->key != "cat-ptt" || now_v == "yes");
    std::vector<std::pair<std::string, std::string>> also;
    if (gated && !confirmed) {
        g_start = before;
        JsonWriter w;
        w.begin_object()
            .field("ok", false)
            .field("confirm_needed", true)
            .field("key", r->key)
            .field("value", now_v)
            .field("warning", r->warning.empty() ? "This change needs your yes." : r->warning)
            .field("error", "send it again with confirm=Y to set it")
            .end_object();
        return w.str();
    }
    // A new call: its keys first, so the next start has them.
    bool keys_made = false;
    std::string fingerprint;
    if (r->key == "station" && now_v != old && !now_v.empty()) {
        // A host with no station keys (the ALE side alone) sets the call only.
        if (g_start.keys) {
            first_start::Keys k;
            if (!g_start.keys(g_start.db_dir, now_v, now, &k, &err)) {
                g_start = before;
                return error_reply(err);
            }
            keys_made = k.made;
            fingerprint = k.fingerprint;
        }
    }
    if (!save_operator_locked(&err)) {
        g_start = before;
        return error_reply(err);
    }
    std::string note, controller;
    std::vector<std::string> turned_on, turned_off;
    if (r->key == "services") {
        // Said to the core and the station controller now (docs/api.md, Services).
        const auto was = split_names(old), is = split_names(now_v);
        for (auto& x : is)
            if (std::find(was.begin(), was.end(), x) == was.end()) turned_on.push_back(x);
        for (auto& x : was)
            if (std::find(is.begin(), is.end(), x) == is.end()) turned_off.push_back(x);
        controller = g_apply ? g_apply(is) : std::string("no station controller is set");
    }
    if (keying_keys().count(r->key) && !write_keying_locked(now, &err)) note = "saved, but the keying file: " + err;
    JsonWriter w;
    w.begin_object()
        .field("ok", true)
        .field("key", r->key)
        .field("value", now_v)
        .field("changed", now_v != old)
        .field("applies", r->applies)
        .field("restart_needed", r->applies == "restart" && g_started[r->key] != now_v);
    if (!also.empty()) {
        w.begin_array("also_set");
        for (auto& [k, v] : also) w.begin_object().field("key", k).field("value", v).end_object();
        w.end_array();
    }
    if (r->key == "station" && !fingerprint.empty()) w.field("keys_made", keys_made).field("fingerprint", fingerprint);
    if (r->key == "services") {
        auto names = [&](const char* k, const std::vector<std::string>& v) {
            w.begin_array(k);
            for (auto& x : v) w.field("", x);
            w.end_array();
        };
        names("services", split_names(now_v));
        names("turned_on", turned_on);
        names("turned_off", turned_off);
        w.field("controller", controller);
    }
    if (!note.empty()) w.field("note", note);
    w.end_object();
    return w.str();
}

}  // namespace

const std::vector<Row>& table() {
    static const std::vector<Row> t = make_table();
    return t;
}

const Row* find(const std::string& key) {
    std::string k = lower(trim(key));
    std::replace(k.begin(), k.end(), '_', '-');
    for (auto& r : table())
        if (r.key == k) return &r;
    return nullptr;
}

bool check(const Row& r, const std::string& value, std::string* norm, std::string* err) {
    std::string v = trim(value);
    if (v.find_first_of("\"\n\r") != std::string::npos) {
        *err = "no quotes or line breaks";
        return false;
    }
    if (r.key == "services") {
        // Each a service whose table is marked worked; the list in table order.
        const auto want = split_names(v), worked = worked_tables();
        for (auto& x : want) {
            const Service* sv = g_services ? g_services->find(x) : nullptr;
            if (!sv) {
                *err = no_table(x);
                return false;
            }
            if (!sv->worked) {
                *err = "the " + x + " service's table is not worked on this station: it cannot be turned on";
                return false;
            }
        }
        std::vector<std::string> keep;
        for (auto& x : worked)
            if (std::find(want.begin(), want.end(), x) != want.end()) keep.push_back(x);
        *norm = join_names(keep);
        return true;
    }
    if (r.type == "int") {
        if (v.empty() || v.size() > 9 || v.find_first_not_of("0123456789") != std::string::npos) {
            *err = "a whole number from " + std::to_string(r.lo) + " to " + std::to_string(r.hi);
            return false;
        }
        long long n = std::stoll(v);
        if (n < r.lo || n > r.hi) {
            *err = "from " + std::to_string(r.lo) + " to " + std::to_string(r.hi);
            return false;
        }
        *norm = std::to_string(n);
        return true;
    }
    if (r.type == "bool") {
        std::string l = lower(v);
        if (l == "yes" || l == "true" || l == "y" || l == "on") *norm = "yes";
        else if (l == "no" || l == "false" || l == "n" || l == "off") *norm = "no";
        else {
            *err = "yes or no";
            return false;
        }
        return true;
    }
    if (r.type == "choice") {
        for (auto& c : r.choices)
            if (lower(c) == lower(v)) {
                *norm = c;
                return true;
            }
        std::string list;
        for (auto& c : r.choices) list += (list.empty() ? "" : ", ") + c;
        *err = "one of " + list;
        return false;
    }
    if (r.type == "call") {
        std::string c = v;
        for (auto& ch : c) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        if (!valid_station(c) || is_broadcast(c)) {
            *err = "letters A-Z, digits and -, at most 16, not ALL";
            return false;
        }
        *norm = c;
        return true;
    }
    if (r.key == "handling") {
        std::istringstream in(v);
        std::string part, out;
        int n = 0;
        while (std::getline(in, part, ',')) {
            part = trim(part);
            if (part.empty() || part.size() > 5 || part.find_first_not_of("0123456789") != std::string::npos) {
                *err = "four minute counts, FLASH,IMMEDIATE,PRIORITY,ROUTINE, like 10,30,180,360";
                return false;
            }
            out += (n++ ? "," : "") + std::to_string(std::stoi(part));
        }
        if (n != 4) {
            *err = "four minute counts, FLASH,IMMEDIATE,PRIORITY,ROUTINE, like 10,30,180,360";
            return false;
        }
        *norm = out;
        return true;
    }
    if (r.key == "tx-mode") {
        if (v.empty() || v.size() > 12 || v.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789") !=
                                              std::string::npos) {
            *err = "the gale-tx mode: letters and digits, like 600S";
            return false;
        }
        *norm = v;
        return true;
    }
    if (r.type == "text" && r.cls == "operator") {
        *err = "not a value this setting takes";
        return false;
    }
    *norm = v;
    return true;
}

std::map<std::string, std::string> args_map(const std::vector<std::string>& args) {
    static const std::set<std::string> flags = {"no-acks", "link-gate"}, lists = {"tx-arg", "advisor-arg", "lock"};
    const auto& keys = config_keys();
    std::map<std::string, std::string> out;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a.rfind("--", 0) != 0) continue;
        std::string k = a.substr(2);
        if (k == "acks") {
            out["no-acks"] = "no";
            continue;
        }
        if (k == "no-link-gate") {
            out["link-gate"] = "no";
            continue;
        }
        if (flags.count(k)) {
            out[k] = "yes";
            continue;
        }
        if (std::find(keys.begin(), keys.end(), k) == keys.end() || i + 1 >= args.size()) continue;
        std::string v = args[++i];
        if (lists.count(k) && out.count(k)) out[k] += " " + v;
        else out[k] = v;
    }
    return out;
}

std::string operator_file(const std::string& db_dir) {
    return (fs::path(db_dir.empty() ? "." : db_dir) / "operator-settings").string();
}

std::map<std::string, std::string> load_operator(const std::string& db_dir, std::vector<std::string>* skipped) {
    std::map<std::string, std::string> out;
    std::ifstream f(operator_file(db_dir));
    std::string line;
    int n = 0;
    while (std::getline(f, line)) {
        ++n;
        std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        size_t eq = t.find('=');
        std::string why;
        const Row* r = nullptr;
        std::string k, v, norm;
        if (eq == std::string::npos) why = "not key = value";
        else {
            k = trim(t.substr(0, eq));
            v = trim(t.substr(eq + 1));
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
            // A `world` saved before services: read as `services` for one release.
            if (lower(k) == "world" && !find(k)) {
                k = "services";
                if (lower(v) == "both") v = join_names(worked_tables());
            }
            r = find(k);
            if (!r) why = "no setting " + k;
            else if (r->cls != "operator" || r->type == "action") why = k + " isn't an operator setting";
            else if (!check(*r, v, &norm, &why)) why = k + ": " + why;
        }
        if (!why.empty()) {
            if (skipped) skipped->push_back("line " + std::to_string(n) + ": " + why);
            continue;
        }
        out[r->key] = norm;
    }
    return out;
}

std::vector<std::string> overlay_args(const std::map<std::string, std::string>& op) {
    std::vector<std::string> a;
    const auto& keys = config_keys();
    for (auto& [k, v] : op) {
        if (k == "no-acks") a.push_back(v == "yes" ? "--no-acks" : "--acks");
        else if (k == "link-gate") a.push_back(v == "yes" ? "--link-gate" : "--no-link-gate");
        else if (std::find(keys.begin(), keys.end(), k) != keys.end()) {
            a.push_back("--" + k);
            a.push_back(v);
        }
    }
    return a;
}

void init(const Start& s) {
    std::lock_guard<std::mutex> g(g_mu);
    g_start = s;
    g_started.clear();
    for (auto& r : table())
        if (r.type != "action") g_started[r.key] = value_locked(r.key, nullptr);
}

std::string value(const std::string& key, std::string* source) {
    std::lock_guard<std::mutex> g(g_mu);
    return value_locked(key, source);
}

std::string keying_json(int64_t now) {
    std::lock_guard<std::mutex> g(g_mu);
    return keying_json_locked(now);
}

bool write_keying(int64_t now, std::string* err) {
    std::lock_guard<std::mutex> g(g_mu);
    return write_keying_locked(now, err);
}

void set_services(std::shared_ptr<const Services> tables,
                  std::function<std::string(const std::vector<std::string>&)> apply) {
    std::lock_guard<std::mutex> g(g_mu);
    g_services = std::move(tables);
    g_apply = std::move(apply);
}

std::vector<std::string> services_worked() {
    std::lock_guard<std::mutex> g(g_mu);
    // A saved name whose table is gone, or no longer worked, is left out.
    std::vector<std::string> out;
    const auto worked = worked_tables();
    for (auto& x : split_names(value_locked("services", nullptr)))
        if (std::find(worked.begin(), worked.end(), x) != worked.end()) out.push_back(x);
    return out;
}

std::optional<std::string> handle(const std::string& cmd, std::map<std::string, std::string>& req, int64_t now) {
    if (cmd == "settings_list") return settings_list(req);
    if (cmd == "settings_set") return settings_set(req, now, false);
    if (cmd == "settings_reset") return settings_set(req, now, true);
    if (cmd == "keying_settings") {
        std::string k = keying_json(now);
        return "{\"ok\":true,\"keying\":" + k + ",\"file\":" + "\"" + json_escape(value("keying-file")) + "\"}";
    }
    return std::nullopt;
}

}  // namespace settings
}  // namespace pna
