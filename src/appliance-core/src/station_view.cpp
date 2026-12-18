#include "station_view.h"

#include "channels.h"
#include "flac.h"
#include "gale_key.h"
#include "ale_host.h"
#include "json.h"
#include "link_monitor.h"
#include "services.h"
#include "settings.h"
#include "sha1.h"
#include "sha256.h"

#include <sqlite3.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <tuple>

namespace pna {
namespace sv {

namespace fs = std::filesystem;

namespace {

std::mutex g_mu;
Paths g_paths;

constexpr double kGapS = 1.2;          // lqa_db.py GAP_S
constexpr double kCloseS = 5.0;        // lqa_db.py CLOSE_S
constexpr double kMinUnix = 1.75e9;    // lqa_db.py MIN_UNIX: older stamps are replay tests
constexpr size_t kWordsBacklog = 512 * 1024;
constexpr double kWwvLiveS = 60;       // gale_term.py WWV_LOG_LIVE_S
constexpr double kClockMaxH = 8;       // gale_term.py --clock-max-h
constexpr double kGpsStaleS = 10;
constexpr double kHealthStaleS = 900;
constexpr double kEngineStaleS = 60;
constexpr double kScanStaleS = 120;

double now_d() { return static_cast<double>(std::time(nullptr)); }

std::string join(const std::string& dir, const std::string& name) {
    if (dir.empty() || dir == ".") return name;
    return dir.back() == '/' ? dir + name : dir + "/" + name;
}

std::string error_reply(const std::string& why) {
    JsonWriter w;
    w.begin_object().field("ok", false).field("error", why).end_object();
    return w.str();
}

// The last `backlog` bytes of a file, from the first whole line. False when
// it can't be read.
bool read_tail(const std::string& path, size_t backlog, std::string* out, double* mtime = nullptr,
               bool* cut = nullptr) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    std::streamoff size = f.tellg();
    if (size < 0) return false;
    std::streamoff from = size > static_cast<std::streamoff>(backlog) ? size - static_cast<std::streamoff>(backlog) : 0;
    f.seekg(from);
    std::string s(static_cast<size_t>(size - from), '\0');
    f.read(&s[0], static_cast<std::streamsize>(s.size()));
    s.resize(static_cast<size_t>(f.gcount()));
    if (from > 0) {
        size_t nl = s.find('\n');
        s = nl == std::string::npos ? std::string() : s.substr(nl + 1);
    }
    if (cut) *cut = from > 0;
    if (mtime) {
        struct stat st {};
        *mtime = ::stat(path.c_str(), &st) == 0 ? static_cast<double>(st.st_mtime) : 0;
    }
    *out = std::move(s);
    return true;
}

bool read_small(const std::string& path, std::string* out, double* mtime, std::string* why) {
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        *why = "no file";
        return false;
    }
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        *why = "unreadable";
        return false;
    }
    std::string s(1 << 16, '\0');
    f.read(&s[0], static_cast<std::streamsize>(s.size()));
    s.resize(static_cast<size_t>(f.gcount()));
    struct stat st {};
    *mtime = ::stat(path.c_str(), &st) == 0 ? static_cast<double>(st.st_mtime) : 0;
    *out = std::move(s);
    return true;
}

// A small JSON file: the object, or false with why ("no file", "unreadable",
// "not JSON").
bool read_json_file(const std::string& path, JsonValue* v, double* mtime, std::string* why) {
    std::string s;
    if (!read_small(path, &s, mtime, why)) return false;
    if (!parse_json(s, *v) || !v->is_object()) {
        *why = "not JSON";
        return false;
    }
    return true;
}

const JsonValue* num(const JsonValue& o, const char* k) {
    const JsonValue* v = o.get(k);
    return v && v->type == JsonValue::Type::Number ? v : nullptr;
}
std::string str(const JsonValue& o, const char* k) {
    const JsonValue* v = o.get(k);
    return v && v->type == JsonValue::Type::String ? v->s : std::string();
}
bool is_true(const JsonValue& o, const char* k) {
    const JsonValue* v = o.get(k);
    return v && v->type == JsonValue::Type::Bool && v->b;
}
bool is_false(const JsonValue& o, const char* k) {
    const JsonValue* v = o.get(k);
    return v && v->type == JsonValue::Type::Bool && !v->b;
}

// Printable ASCII only, as gale_term.py's printable().
std::string printable(const std::string& s) {
    std::string o;
    for (unsigned char c : s) o += (c >= 0x20 && c <= 0x7E) ? static_cast<char>(c) : '?';
    return o;
}

void text_or_null(JsonWriter& w, const char* k, const std::string& v) {
    if (v.empty()) w.field_null(k);
    else w.field(k, printable(v));
}

std::string num_text(double d) {
    if (std::isfinite(d) && d == std::floor(d) && std::fabs(d) < 1e15) {
        char b[32];
        std::snprintf(b, sizeof b, "%.0f", d);
        return b;
    }
    char b[40];
    std::snprintf(b, sizeof b, "%.6g", d);
    return b;
}
long long rounded(double d) { return static_cast<long long>(std::llround(d)); }
std::string one_decimal(double d) {
    char b[32];
    std::snprintf(b, sizeof b, "%.1f", d);
    return b;
}

bool contains_ci(const std::string& s, const char* what) {
    std::string l;
    for (char c : s) l += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return l.find(what) != std::string::npos;
}

// Text of a JsonValue, every frequency named or dropped (name_channels).
void emit(const JsonValue& v, const ChannelNames& names, std::string& o) {
    switch (v.type) {
        case JsonValue::Type::Null: o += "null"; return;
        case JsonValue::Type::Bool: o += v.b ? "true" : "false"; return;
        case JsonValue::Type::Number: o += json_text(v); return;
        case JsonValue::Type::String: o += "\"" + json_escape(v.s) + "\""; return;
        case JsonValue::Type::Array: {
            o += "[";
            for (size_t i = 0; i < v.arr.size(); ++i) {
                if (i) o += ",";
                emit(v.arr[i], names, o);
            }
            o += "]";
            return;
        }
        case JsonValue::Type::Object: {
            o += "{";
            bool first = true;
            auto put = [&](const std::string& k) {
                if (!first) o += ",";
                first = false;
                o += "\"" + json_escape(k) + "\":";
            };
            for (auto& [k, x] : v.obj) {
                if (contains_ci(k, "khz")) {
                    std::string nk = k == "channels_khz" ? "channels" : k;
                    if (nk == k) {
                        size_t p = 0;
                        std::string l;
                        for (char c : k) l += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                        p = l.find("khz");
                        nk = k.substr(0, p) + "label" + k.substr(p + 3);
                    }
                    if (v.obj.count(nk)) continue;  // the reply names it already
                    if (x.type == JsonValue::Type::Number) {
                        put(nk);
                        o += "\"" + json_escape(names.name(x.n)) + "\"";
                    } else if (x.is_array()) {
                        put(nk);
                        o += "[";
                        bool f2 = true;
                        for (auto& e : x.arr) {
                            if (!f2) o += ",";
                            f2 = false;
                            o += e.type == JsonValue::Type::Number ? "\"" + json_escape(names.name(e.n)) + "\""
                                                                   : std::string("null");
                        }
                        o += "]";
                    } else if (x.type == JsonValue::Type::Null) {
                        put(nk);
                        o += "null";
                    }
                    continue;  // anything else under a khz key: dropped
                }
                if (contains_ci(k, "hz") || contains_ci(k, "freq")) continue;
                put(k);
                emit(x, names, o);
            }
            o += "}";
            return;
        }
    }
}

bool valid_token(const std::string& s) {  // greybeard-ale control_socket.h
    if (s.empty() || s.size() > 64 || s[0] == '.') return false;
    for (char c : s)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '_' && c != '-' && c != '+') return false;
    return true;
}

// Plain decimal, as control_socket.h's parse_double takes it.
bool plain_decimal(const std::string& s, double* v) {
    if (s.empty() || s.size() > 16) return false;
    int dots = 0, digits = 0;
    for (char c : s) {
        if (c == '.') ++dots;
        else if (c >= '0' && c <= '9') ++digits;
        else return false;
    }
    if (dots > 1 || digits == 0 || s.front() == '.' || s.back() == '.') return false;
    *v = std::strtod(s.c_str(), nullptr);
    return std::isfinite(*v);
}

bool is_mountpoint(const std::string& p) {
    struct stat a {}, b {};
    if (::stat(p.c_str(), &a) != 0) return false;
    std::string parent = (fs::path(p) / "..").string();
    if (::stat(parent.c_str(), &b) != 0) return false;
    return a.st_dev != b.st_dev || a.st_ino == b.st_ino;
}

void write_store(JsonWriter& w, const Paths& p) {
    if (p.store_root.empty()) {
        w.field("store_why", "no store-root is set: the core does not check that a data store is mounted");
        return;
    }
    std::error_code ec;
    bool there = fs::is_directory(p.store_root, ec);
    bool mounted = there && is_mountpoint(p.store_root);
    w.begin_object("store").field("root", p.store_root).field("mounted", mounted);
    if (!mounted)
        w.field("why", there ? "the store's folder is there but no drive is mounted on it: what it shows is not the "
                               "store"
                             : "no store folder");
    w.end_object();
}

// Keep file order: the core sends from the first address in an identity file.
std::vector<std::pair<std::string, std::string>> load_addresses(const std::string& path, bool* found) {
    std::vector<std::pair<std::string, std::string>> out;
    std::set<std::string> seen;
    std::ifstream f(path);
    *found = static_cast<bool>(f);
    std::string line;
    while (std::getline(f, line)) {
        size_t h = line.find('#');
        if (h != std::string::npos) line.resize(h);
        std::istringstream in(line);
        std::string a;
        if (!(in >> a)) continue;
        for (auto& c : a) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (a.size() > 15) continue;
        bool ok = true;
        for (char c : a)
            if (!std::isupper(static_cast<unsigned char>(c)) && !std::isdigit(static_cast<unsigned char>(c)) && c != '@')
                ok = false;
        if (!ok || !seen.insert(a).second) continue;
        std::string name;
        std::getline(in, name);
        size_t b = name.find_first_not_of(" \t"), e = name.find_last_not_of(" \t\r");
        out.emplace_back(a, b == std::string::npos ? "" : printable(name.substr(b, e - b + 1)));
    }
    return out;
}

struct WordLog {
    bool available = false;
    std::string why, file;
    bool cut = false;
    std::vector<Word> words;
};

WordLog read_word_log(const Paths& p) {
    WordLog L;
    L.file = newest_words_file(p.words);
    if (L.file.empty()) {
        L.why = "no word log at " + p.words;
        return L;
    }
    std::string text;
    if (!read_tail(L.file, kWordsBacklog, &text, nullptr, &L.cut)) {
        L.why = "can't read " + L.file;
        return L;
    }
    L.available = true;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        Word w;
        if (parse_word(line, &w)) L.words.push_back(w);
    }
    return L;
}

// `service` and, for one release, `world`: the same value, null for none.
void svc_fields(JsonWriter& w, const std::string& svc) {
    if (svc.empty()) w.field_null("service").field_null("world");
    else w.field("service", svc).field("world", svc);
}

// A word's or transmission's channel name: the row's own label when it
// carries one, else the scan plan's name for its dial.
std::string dial_name(const ChannelNames& names, double khz, const std::string& label) {
    return !label.empty() ? label : names.name(khz);
}

std::string score_text(int score) {
    JsonValue value;
    value.type = JsonValue::Type::Number;
    value.n = score;
    return json_text(value);
}

void keep_best_score(int& best, int score) {
    if (score != kUnknownSignalSinad && (best == kUnknownSignalSinad || score > best))
        best = score;
}

void write_tx(JsonWriter& w, const Transmission& t, const ChannelNames& names, double now) {
    w.begin_object()
        .field("start", rounded(t.start))
        .field("end", rounded(t.end))
        .field("channel", dial_name(names, t.khz, t.label));
    svc_fields(w, t.service);
    w.field("caller", t.caller)
        .begin_array("called");
    for (auto& c : t.called) w.field("", c);
    w.end_array()
        .field("kind", t.kind)
        .field("words", t.words)
        .raw("sinad", one_decimal(t.words ? t.sinad_sum / t.words : 0))
        .raw("signal_sinad_score", score_text(t.signal_sinad_score))
        .field("gaps", t.gaps)
        .field("open", now - t.end <= kCloseS)
        .begin_array("amd");
    for (auto& m : t.amd) w.field("", printable(m));
    w.end_array().end_object();
}

// Each transmission's service: its words', else its channel's, else its log's,
// else none. Never a default.
void set_services(std::vector<Transmission>& txs, const ChannelNames& names, const std::string& log_service = "") {
    for (auto& t : txs)
        if (t.service.empty()) {
            t.service = names.service(t.khz);
            if (t.service.empty()) t.service = log_service;
        }
}

// Our own calls in each service: the service's identity file, else (a service
// whose table names none, or a transmission of no service) the station's own
// address. The services never mix.
struct OwnCalls {
    std::set<std::string> station;
    std::map<std::string, std::set<std::string>> by_service;  // services with an identity file
    const std::set<std::string>& of(const std::string& svc) const {
        auto it = by_service.find(svc);
        return it == by_service.end() ? station : it->second;
    }
};

OwnCalls own_calls(AleHost& core, const Paths& p, bool* station_found) {
    auto calls = [](const std::string& file, bool* found) {
        std::set<std::string> result;
        for (const auto& entry : load_addresses(file, found)) result.insert(entry.first);
        return result;
    };
    OwnCalls o;
    bool f = false;
    o.station = calls(p.own, &f);
    if (station_found) *station_found = f;
    if (const Services* all = core.services())
        for (const Service* x : all->all()) {
            const std::string file = service_own(p, *x);
            if (file.empty()) continue;
            bool sf = false;
            o.by_service[x->name] = calls(file, &sf);
        }
    return o;
}

// A call to one of our own addresses in its service.
std::optional<Transmission> find_incoming(const std::vector<Transmission>& txs, const OwnCalls& own, double now,
                                          double within) {
    std::optional<Transmission> inc;
    for (auto& x : txs) {
        if (now - x.end > within || (x.kind != "call" && x.kind != "call-partial")) continue;
        const auto& mine = own.of(x.service);
        bool to_us = false;
        for (auto& c : x.called)
            if (mine.count(c)) to_us = true;
        if (to_us && (!inc || x.end > inc->end)) inc = x;
    }
    return inc;
}

int int_arg(std::map<std::string, std::string>& req, const char* k, int def, int lo, int hi) {
    if (!req.count(k) || req[k].empty()) return def;
    try {
        int v = std::stoi(req[k]);
        return std::max(lo, std::min(hi, v));
    } catch (...) {
        return def;
    }
}

// The same file under two names is one file.
std::string file_key(const std::string& f) {
    std::error_code ec;
    fs::path c = fs::weakly_canonical(f, ec);
    return ec ? f : c.string();
}

// One word log as read for a reply: its service ("" for the station's own),
// its words and their transmissions, put back together on their own.
struct LogRead {
    std::string service;
    WordLog log;
    std::vector<Transmission> txs;
};

// The word logs a reply reads (Data link layer): with `only`, that service's
// own; otherwise the newest log of every service with a table, then the
// station's `words` log. Each file is read once, and a word already read from
// one log is dropped from the next, so no word counts twice and no
// transmission mixes two logs. *why gathers what could not be read.
std::vector<LogRead> read_logs(AleHost& core, const Paths& p, const Service* only, const ChannelNames& names,
                               std::string* why) {
    std::vector<std::pair<std::string, std::string>> want;  // (prefix, service)
    if (only) {
        want.emplace_back(service_words(p, *only), only->name);
    } else {
        if (const Services* all = core.services())
            for (const Service* x : all->all()) want.emplace_back(service_words(p, *x), x->name);
        want.emplace_back(p.words, "");
    }
    std::vector<LogRead> out;
    std::set<std::string> files;
    using WordKey = std::tuple<long long, long long, std::string, std::string>;
    std::map<WordKey, std::pair<size_t, size_t>> seen;
    for (auto& [prefix, svc] : want) {
        Paths q = p;
        q.words = prefix;
        LogRead r;
        r.service = svc;
        r.log = read_word_log(q);
        if (!r.log.available) {
            if (why) *why += (why->empty() ? "" : "; ") + r.log.why;
            continue;
        }
        if (!files.insert(file_key(r.log.file)).second) continue;
        std::vector<Word> words = std::move(r.log.words);
        r.log.words.clear();
        out.push_back(std::move(r));
        for (auto& x : words) {
            const WordKey key{std::llround(x.unix * 1000), std::llround(x.khz * 1000), x.type, x.chars};
            auto& kept = out.back().log.words;
            const auto [it, added] = seen.emplace(key, std::make_pair(out.size() - 1, kept.size()));
            if (added) {
                kept.push_back(std::move(x));
            } else if (x.signal_sinad_valid()) {
                const auto [log, word] = it->second;
                Word& first = out[log].log.words[word];
                if (!first.signal_sinad_valid()) first.signal_sinad_score = x.signal_sinad_score;
            }
        }
    }
    for (auto& r : out) {
        r.txs = group_words(r.log.words);
        set_services(r.txs, names, r.service);
    }
    return out;
}

// ---- the calls --------------------------------------------------------------

std::string scanner_status(AleHost& core) {
    Paths p = paths();
    LinkMonitor* lm = core.link_monitor();
    JsonWriter w;
    w.begin_object().field("ok", true);
    if (!lm) {
        w.field("source", false)
            .field("view", "no scanner")
            .field("why", "no scanner socket is set (link-socket)")
            .field_null("scanner");
        write_store(w, p);
        w.end_object();
        return w.str();
    }
    LinkState s = lm->state();
    ChannelNames names(core);
    w.field("source", true)
        .field("reachable", s.reachable)
        .field("polled_at", s.polled_at)
        .field("last_ok_at", s.last_ok_at);
    if (!s.reachable) w.field("error", s.error);
    // Incoming: a call to our own address heard in the last minute, from the
    // word log (gale_term.py's Incoming).
    std::string view;
    {
        OwnCalls own = own_calls(core, p, nullptr);
        // Every service's log and the station's: a call to us in any is
        // incoming. read_logs reads each file once and drops a repeated word;
        // merge_duplicates makes one of a transmission two logs both report.
        std::vector<Transmission> txs;
        for (auto& r : read_logs(core, p, nullptr, names, nullptr)) txs.insert(txs.end(), r.txs.begin(), r.txs.end());
        txs = merge_duplicates(txs);
        if (auto inc = find_incoming(txs, own, now_d(), 60)) {
            view = "incoming";
            w.begin_object("incoming").field("caller", inc->caller).field("channel", dial_name(names, inc->khz, inc->label));
            svc_fields(w, inc->service);
            w.field("end", rounded(inc->end)).end_object();
        }
    }
    if (s.raw.empty()) {
        w.field_null("scanner");
        if (view.empty()) view = "no scanner";
    } else {
        // The retired world fields: channel_worlds is channel_services for one
        // release, and the scanner's `world` (mars, amateur or both) is dropped.
        std::string raw = s.raw;
        JsonValue rv;
        if (parse_json(raw, rv) && rv.is_object()) {
            if (const JsonValue* cw = rv.get("channel_worlds"); cw && !rv.get("channel_services"))
                rv.obj["channel_services"] = *cw;
            rv.obj.erase("channel_worlds");
            rv.obj.erase("world");
            raw = json_text(rv);
        }
        w.raw("scanner", name_channels(raw, names));
        if (!s.reachable) w.field("scanner_stale", true);
        if (view.empty()) {
            if (!s.reachable) view = "no scanner";
            else if (s.scanner == "held") view = "hold";
            else if (s.scanner == "scan") view = "scanning";
            else view = s.scanner;  // starting, recording, wwv, stopping
        }
    }
    w.field("view", view);
    write_store(w, p);
    w.end_object();
    return w.str();
}

// A file name with each dial the engine writes in it ("_14109.0kHz") replaced
// by its channel's name ("_NETB"), so the name carries no frequency.
std::string name_dials(const std::string& name, const ChannelNames& names) {
    std::string out;
    size_t i = 0;
    while (i < name.size()) {
        if (name[i] == '_') {
            size_t j = i + 1, digits = 0, dots = 0;
            while (j < name.size() && (std::isdigit(static_cast<unsigned char>(name[j])) || name[j] == '.')) {
                (name[j] == '.' ? dots : digits)++;
                ++j;
            }
            if (digits && dots <= 1 && j + 3 <= name.size() &&
                std::tolower(static_cast<unsigned char>(name[j])) == 'k' &&
                std::tolower(static_cast<unsigned char>(name[j + 1])) == 'h' &&
                std::tolower(static_cast<unsigned char>(name[j + 2])) == 'z') {
                out += "_" + names.name(std::atof(name.substr(i + 1, j - i - 1).c_str()));
                i = j + 3;
                continue;
            }
        }
        out += name[i++];
    }
    return out;
}

std::string scanner_order(AleHost& core, const std::string& line) {
    LinkMonitor* lm = core.link_monitor();
    if (!lm) return error_reply("no scanner socket is set (link-socket): orders have nowhere to go");
    std::string path = lm->state().socket, reply, err;
    if (!unix_request(path, line, 3000, &reply, &err)) return error_reply("the scanner didn't answer: " + err);
    JsonValue v;
    if (!parse_json(reply, v) || !v.is_object()) return error_reply("the scanner's answer isn't JSON");
    if (lm->via_controller()) {
        const JsonValue* ok = v.get("ok");
        if (!ok || ok->type != JsonValue::Type::Bool || !ok->b)
            return error_reply(printable(str(v, "reason").empty() ? str(v, "error") : str(v, "reason")));
    }
    ChannelNames names(core);
    lm->poll_once();  // so scanner_status shows the order pending at once
    std::string named = name_channels(reply, names);
    // The order as sent may hold a dial in kHz: the reply names only what the
    // scanner said, which holds none ("order" is its own words).
    return named;
}

// The last hour's words, counted by the engine that decoded them (the word's
// "engine" field): "station" is the terminal's own engine and "remote" the
// overflow engine, both primary decodes; "local" is ale-scan's in-process
// fallback (phoenix_nest_mars#3, ask 12). "primary" is station + remote, and
// words with no engine named (older logs) count in "words" only.
void write_hour_counts(JsonWriter& w, const std::vector<Word>& words, double now) {
    int n = 0, g = 0, st = 0, re = 0, lo = 0;
    for (auto& x : words)
        if (now - x.unix <= 3600) {
            ++n;
            g += x.gap;
            st += x.engine == "station";
            re += x.engine == "remote";
            lo += x.engine == "local";
        }
    w.field("words", n).field("gaps", g).field("local", lo).field("station", st).field("remote", re).field("primary",
                                                                                                         st + re);
}
void write_hour_counts(JsonWriter& w, const WordLog& L, double now) { write_hour_counts(w, L.words, now); }

void write_sources(JsonWriter& w, const std::vector<std::pair<std::string, std::string>>& srcs) {
    w.begin_array("sources");
    for (auto& [svc, file] : srcs) {
        w.begin_object();
        if (svc.empty()) w.field_null("service");
        else w.field("service", svc);
        w.field("file", file).end_object();
    }
    w.end_array();
}

// Our own addresses (SETTINGS: Own addresses; MAIN's Scanning panel): the
// station's own (service null), then each service's whose table names an
// identity file. A call to one of them is INCOMING in its service.
void write_own_addresses(JsonWriter& w, AleHost& core, const Paths& p) {
    auto one = [&](const std::string& svc, const std::string& file) {
        bool found = false;
        auto a = load_addresses(file, &found);
        w.begin_object();
        text_or_null(w, "service", svc);
        w.field("file", found).begin_array("addresses");
        for (auto& kv : a) w.field("", kv.first);
        w.end_array().end_object();
    };
    w.begin_array("own_addresses");
    one("", p.own);
    if (const Services* all = core.services())
        for (const Service* x : all->all())
            if (const std::string f = service_own(p, *x); !f.empty()) one(x->name, f);
    w.end_array();
}

std::string word_feed(AleHost& core, std::map<std::string, std::string>& req) {
    Paths p = paths();
    double now = now_d();
    int limit = int_arg(req, "limit", 50, 1, 500);
    double within = int_arg(req, "incoming_s", 60, 1, 3600);
    double since = 0;
    if (req.count("since")) plain_decimal(req["since"], &since);
    // service: whose log (any service with a table). None: every service's
    // log and the station's, merged, each row in its own service.
    const std::string service = req["service"];
    const Service* sv = nullptr;
    if (!service.empty()) {
        sv = core.services() ? core.services()->find(service) : nullptr;
        if (!sv) return error_reply("refused: " + no_table(service));
    }
    ChannelNames names(core);
    std::string why;
    std::vector<LogRead> logs = read_logs(core, p, sv, names, &why);
    JsonWriter w;
    w.begin_object().field("ok", true);
    svc_fields(w, service);
    w.field("available", !logs.empty());
    if (logs.empty()) {
        w.field("why", why).begin_array("transmissions").end_array().field_null("incoming").field_null("last_word");
        write_sources(w, {});
        write_own_addresses(w, core, p);
        write_store(w, p);
        w.end_object();
        return w.str();
    }
    std::vector<Transmission> txs;
    std::vector<Word> words;
    std::vector<std::pair<std::string, std::string>> srcs;
    const Word* lw = nullptr;
    std::string lw_log;
    bool partial = false;
    for (auto& r : logs) {
        txs.insert(txs.end(), r.txs.begin(), r.txs.end());
        words.insert(words.end(), r.log.words.begin(), r.log.words.end());
        srcs.emplace_back(r.service, r.log.file);
        if (!r.log.words.empty() && (!lw || r.log.words.back().unix > lw->unix)) {
            lw = &r.log.words.back();
            lw_log = r.service;
        }
        partial = partial || (r.log.cut && !r.log.words.empty() && now - r.log.words.front().unix < 3600);
    }
    std::stable_sort(txs.begin(), txs.end(), [](const Transmission& a, const Transmission& b) { return a.start < b.start; });
    bool f = false;
    OwnCalls own = own_calls(core, p, &f);
    if (sv) {
        w.field("source", fs::path(logs.front().log.file).filename().string());
    } else if (std::string sf = newest_words_file(p.words); !sf.empty()) {
        w.field("source", fs::path(sf).filename().string());
    } else {
        w.field_null("source");
    }
    write_sources(w, srcs);
    w.field("own_address_file", f);
    write_own_addresses(w, core, p);
    if (sv && !service_own(p, *sv).empty()) {
        std::error_code ec;
        w.field("identity_file", fs::exists(service_own(p, *sv), ec));
    } else {
        w.field_null("identity_file");
    }
    w.begin_array("transmissions");
    int n = 0;
    for (auto it = txs.rbegin(); it != txs.rend() && n < limit; ++it) {
        if (it->end < since) continue;
        write_tx(w, *it, names, now);
        ++n;
    }
    w.end_array();
    auto inc = find_incoming(txs, own, now, within);
    if (inc) {
        w.begin_object("incoming").field("caller", inc->caller).field("channel", dial_name(names, inc->khz, inc->label));
        svc_fields(w, inc->service);
        w.field("end", rounded(inc->end));
        w.begin_array("called");
        for (auto& c : inc->called) w.field("", c);
        w.end_array().end_object();
    } else {
        w.field_null("incoming");
    }
    if (!lw) {
        w.field_null("last_word");
    } else {
        w.begin_object("last_word").field("unix", rounded(lw->unix)).field("channel", dial_name(names, lw->khz, lw->label));
        svc_fields(w, !lw->service.empty() ? lw->service : !names.service(lw->khz).empty() ? names.service(lw->khz) : lw_log);
        w.field("window", lw->window)
            .raw("sinad", one_decimal(lw->sinad))
            .raw("signal_sinad_score", score_text(lw->signal_sinad_score))
            .field("signal_sinad_valid", lw->signal_sinad_valid())
            .field("engine", lw->engine)
            .end_object();
    }
    w.begin_object("last_hour");
    write_hour_counts(w, words, now);
    w.field("partial", partial).end_object();
    write_store(w, p);
    w.end_object();
    return w.str();
}

std::string heard_stations(AleHost& core, std::map<std::string, std::string>& req) {
    Paths p = paths();
    double now = now_d();
    int limit = int_arg(req, "limit", 200, 1, 1000);
    // service: one service's stations only (its own LQA database and the
    // station's rows tagged with it, or its word log). None: every service's.
    const std::string service = req["service"];
    const Service* only = nullptr;
    if (!service.empty()) {
        only = core.services() ? core.services()->find(service) : nullptr;
        if (!only) return error_reply("refused: " + no_table(service));
    }
    ChannelNames names(core);
    bool ffound = false;
    auto favourites = load_addresses(p.favourites, &ffound);
    std::map<std::string, std::string> favs(favourites.begin(), favourites.end());
    struct Row {
        std::string addr, channel, service;
        double last = 0, sinad = 0;
        long long n24 = 0, n = 0, channels = 0;
        bool has_sinad = false;
        int best_signal_sinad_score = kUnknownSignalSinad;
    };
    std::vector<Row> rows;
    std::vector<std::pair<std::string, std::string>> srcs;
    std::string source, why;
    auto add_why = [&](const std::string& x) { why += (why.empty() ? "" : "; ") + x; };
    // The databases: the station's own first (so a service's that is the same
    // file is read as the station's, its `world` column kept), then each
    // service's own.
    struct Db {
        std::string file, owner;  // owner: the service whose own it is, "" for the station's
    };
    std::vector<Db> dbs{{p.lqa_db, ""}};
    if (only) {
        if (std::string f = service_lqa(p, *only); !f.empty()) dbs.push_back({f, only->name});
    } else if (const Services* all = core.services()) {
        for (const Service* x : all->all())
            if (std::string f = service_lqa(p, *x); !f.empty()) dbs.push_back({f, x->name});
    }
    // By caller: its newest end and channel, the channels heard, and the
    // service of its newest rows that name one.
    struct Acc {
        Row r;
        double best_end = -1, svc_end = -1;
        std::set<long long> chans;
    };
    std::map<std::string, Acc> acc;
    std::set<std::string> files;
    std::error_code ec;
    for (auto& d : dbs) {
        if (!fs::exists(d.file, ec) || !files.insert(file_key(d.file)).second) continue;
        const std::string label = d.owner.empty() ? "the station's LQA database" : "the " + d.owner + " service's LQA database";
        sqlite3* db = nullptr;
        if (sqlite3_open_v2(d.file.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
            add_why(label + " can't be opened");
            sqlite3_close(db);
            continue;
        }
        sqlite3_busy_timeout(db, 200);
        // lqa_db.py tags each row with its service in `world`.
        bool tagged = false;
        {
            sqlite3_stmt* q = nullptr;
            if (sqlite3_prepare_v2(db, "PRAGMA table_info(transmissions)", -1, &q, nullptr) == SQLITE_OK)
                while (sqlite3_step(q) == SQLITE_ROW) {
                    const unsigned char* c = sqlite3_column_text(q, 1);
                    tagged = tagged || (c && std::string(reinterpret_cast<const char*>(c)) == "world");
                }
            sqlite3_finalize(q);
        }
        const bool base = d.owner.empty();
        if (base && only && !tagged) {
            add_why(label + " keeps no service");
            sqlite3_close(db);
            continue;
        }
        const std::string sql =
            std::string("SELECT caller, khz, ") + (tagged ? "world" : "NULL") +
            ", MAX(end), SUM(start > ?), COUNT(*), MAX(sinad_mean) "
            "FROM transmissions WHERE caller IS NOT NULL AND caller != '' AND start >= ? " +
            (base && only ? "AND world = ? " : "") + "GROUP BY caller, khz" + (tagged ? ", world" : "");
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) != SQLITE_OK) {
            add_why(label + " is unreadable: " + sqlite3_errmsg(db));
            sqlite3_close(db);
            continue;
        }
        int k = 1;
        sqlite3_bind_double(st, k++, now - 86400);
        sqlite3_bind_double(st, k++, kMinUnix);
        if (base && only) sqlite3_bind_text(st, k++, service.c_str(), -1, SQLITE_TRANSIENT);
        std::map<std::string, Acc> got;
        int rc;
        while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
            const unsigned char* t = sqlite3_column_text(st, 0);
            const std::string addr = t ? printable(reinterpret_cast<const char*>(t)) : "";
            const unsigned char* sv = sqlite3_column_text(st, 2);
            std::string svc = sv ? printable(reinterpret_cast<const char*>(sv)) : "";
            if (!valid_service_name(svc)) svc = d.owner;  // untagged: its database's service, else none
            if (only && svc != service) continue;
            Acc& a = got[addr];
            a.r.addr = addr;
            const bool has_khz = sqlite3_column_type(st, 1) != SQLITE_NULL;
            const double khz = sqlite3_column_double(st, 1);
            const double end = sqlite3_column_double(st, 3);
            if (!svc.empty() && end > a.svc_end) {
                a.svc_end = end;
                a.r.service = svc;
            }
            if (end > a.best_end) {
                a.best_end = end;
                a.r.last = end;
                a.r.channel = has_khz ? names.name(khz) : "";
            }
            if (has_khz) a.chans.insert(std::llround(khz * 1000));
            a.r.n24 += sqlite3_column_int64(st, 4);
            a.r.n += sqlite3_column_int64(st, 5);
            if (sqlite3_column_type(st, 6) != SQLITE_NULL) {
                const double s = sqlite3_column_double(st, 6);
                if (!a.r.has_sinad || s > a.r.sinad) a.r.sinad = s;
                a.r.has_sinad = true;
            }
        }
        if (rc == SQLITE_DONE) {
            source = "lqa";
            srcs.emplace_back(d.owner, d.file);
            for (auto& [key, g] : got) {
                Acc& a = acc[key];
                a.r.addr = g.r.addr;
                if (!g.r.service.empty() && g.svc_end > a.svc_end) {
                    a.svc_end = g.svc_end;
                    a.r.service = g.r.service;
                }
                if (g.best_end > a.best_end) {
                    a.best_end = g.best_end;
                    a.r.last = g.r.last;
                    a.r.channel = g.r.channel;
                }
                a.chans.insert(g.chans.begin(), g.chans.end());
                a.r.n24 += g.r.n24;
                a.r.n += g.r.n;
                if (g.r.has_sinad && (!a.r.has_sinad || g.r.sinad > a.r.sinad)) {
                    a.r.sinad = g.r.sinad;
                    a.r.has_sinad = true;
                }
            }
        } else {
            add_why(label + " is unreadable: " + sqlite3_errmsg(db));
        }
        sqlite3_finalize(st);
        sqlite3_close(db);
    }
    std::string lwhy;
    std::vector<LogRead> logs = read_logs(core, p, only, names, &lwhy);
    if (!source.empty()) {
        // The legacy LQA databases have no whole-signal score. Enrich their
        // station rows with measurements in the same service's recent logs.
        for (const auto& lr : logs) {
            for (const auto& t : lr.txs) {
                if (t.start < kMinUnix || (only && t.service != service)) continue;
                auto found = acc.find(t.caller);
                if (found != acc.end())
                    keep_best_score(found->second.r.best_signal_sinad_score, t.best_signal_sinad_score);
            }
        }
        for (auto& [key, a] : acc) {
            a.r.channels = static_cast<long long>(a.chans.size());
            rows.push_back(a.r);
        }
    } else {
        // No database readable: the word logs, as gale_term.py's Stations.
        if (!logs.empty()) {
            source = "word log";
            std::map<std::string, Row> by;
            std::map<std::string, std::set<long long>> chans;
            std::map<std::string, double> svc_end;
            for (auto& lr : logs) {
                srcs.emplace_back(lr.service, lr.log.file);
                for (auto& t : lr.txs) {
                    if (t.caller.empty() || t.start < kMinUnix) continue;
                    if (only && t.service != service) continue;
                    const std::string& key = t.caller;
                    Row& r = by[key];
                    r.addr = t.caller;
                    if (!t.service.empty() && (!svc_end.count(key) || t.end > svc_end[key])) {
                        svc_end[key] = t.end;
                        r.service = t.service;
                    }
                    if (t.end >= r.last) {
                        r.last = t.end;
                        r.channel = dial_name(names, t.khz, t.label);
                    }
                    ++r.n;
                    if (t.start > now - 86400) ++r.n24;
                    double s = t.words ? t.sinad_sum / t.words : 0;
                    if (!r.has_sinad || s > r.sinad) r.sinad = s;
                    r.has_sinad = true;
                    keep_best_score(r.best_signal_sinad_score, t.best_signal_sinad_score);
                    chans[key].insert(std::llround(t.khz * 1000));
                }
            }
            for (auto& [key, r] : by) {
                r.channels = static_cast<long long>(chans[key].size());
                rows.push_back(r);
            }
            if (!why.empty()) add_why("the word log is read");
        } else {
            add_why(why.empty() ? "no LQA database and " + lwhy : lwhy);
        }
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.last > b.last; });
    if (static_cast<int>(rows.size()) > limit) rows.resize(static_cast<size_t>(limit));
    JsonWriter w;
    w.begin_object().field("ok", true).field("available", !source.empty()).field("source", source);
    svc_fields(w, service);
    if (!why.empty()) w.field("why", why);
    write_sources(w, srcs);
    w.field("favourites_file", ffound).begin_array("stations");
    std::set<std::string> heard;
    for (auto& r : rows) {
        heard.insert(r.addr);
        w.begin_object()
            .field("address", r.addr)
            .field("name", favs.count(r.addr) ? favs[r.addr] : "")
            .field("favourite", favs.count(r.addr) > 0)
            .field("last_heard", rounded(r.last))
            .field("last_channel", r.channel)
            .field("heard_24h", r.n24)
            .field("heard", r.n)
            .field("channels", r.channels);
        svc_fields(w, r.service);
        if (r.has_sinad) w.raw("best_sinad", one_decimal(r.sinad));
        else w.field_null("best_sinad");
        w.raw("best_signal_sinad_score", score_text(r.best_signal_sinad_score));
        w.end_object();
    }
    for (auto& [a, name] : favourites)
        if (!heard.count(a))
            w.begin_object()
                .field("address", a)
                .field("name", name)
                .field("favourite", true)
                .field_null("last_heard")
                .field("last_channel", "")
                .field("heard_24h", 0)
                .field("heard", 0)
                .field("channels", 0)
                .field_null("best_sinad")
                .raw("best_signal_sinad_score", score_text(kUnknownSignalSinad))
                .field_null("service")
                .field_null("world")
                .end_object();
    w.end_array();
    write_store(w, p);
    w.end_object();
    return w.str();
}

std::string radio_state(const std::string& source);
void write_radios(JsonWriter& w, AleHost& core);

std::string station_health(AleHost& core) {
    Paths p = paths();
    double now = now_d();
    JsonWriter w;
    w.begin_object().field("ok", true);
    // Clock: WWV first, then GPS (gale_term.py panel_clock, read_gps).
    JsonValue clock, gps;
    double cmt = 0, gmt = 0;
    std::string cwhy, gwhy;
    bool have_clock = read_json_file(join(p.wwv_dir, "clock.json"), &clock, &cmt, &cwhy);
    bool wwv_ok = have_clock && is_true(clock, "confirmed") && num(clock, "t_unix") && num(clock, "utc_minus_anchor_s");
    bool have_gps = read_json_file(p.gps, &gps, &gmt, &gwhy);
    double gage = 0;
    bool gfresh = false;
    if (have_gps) {
        const JsonValue* hn = num(gps, "host_ns");
        gage = now - (hn ? hn->n / 1e9 : gmt);
        gfresh = gage <= kGpsStaleS;
    }
    bool gps_time = have_gps && gfresh && !str(gps, "utc").empty();
    // Not fitted (the station as built): no scanner hears WWV and no clock
    // file; no GPS status file ever written. Each says so in its why.
    std::error_code fec;
    const bool wwv_fitted = scanner_fitted(core).fitted || have_clock;
    const bool gps_fitted = have_gps || fs::exists(p.gps, fec);
    if (!wwv_fitted) cwhy = "no WWV receiver is fitted: no scanner hears WWV";
    if (!gps_fitted) gwhy = "no GPS is read: no GPS status file";
    w.begin_object("clock").field("set_by", wwv_ok ? "wwv" : gps_time ? "gps" : "none");
    w.begin_object("wwv").field("fix", wwv_ok).field("fitted", wwv_fitted);
    if (wwv_ok) {
        double age = now - num(clock, "t_unix")->n;
        w.field("fixed_at", rounded(num(clock, "t_unix")->n))
            .field("age_s", rounded(age))
            .field("stale", age > kClockMaxH * 3600)
            .raw("offset_ms", one_decimal(num(clock, "utc_minus_anchor_s")->n * 1e3));
        if (auto x = num(clock, "sigma_ms")) w.raw("sigma_ms", one_decimal(x->n));
        if (auto x = num(clock, "count_ppm")) {
            char b[32];
            std::snprintf(b, sizeof b, "%.2f", x->n);
            w.raw("tcxo_ppm", b);
        }
    } else {
        w.field("why", have_clock ? "not confirmed" : cwhy);
    }
    // A block in progress: anchor.json newer than clock.json, wwv_live.log written lately.
    {
        struct stat a {}, l {};
        bool sync = ::stat(join(p.wwv_dir, "anchor.json").c_str(), &a) == 0 &&
                    ::stat(join(p.wwv_dir, "wwv_live.log").c_str(), &l) == 0 &&
                    (!have_clock || static_cast<double>(a.st_mtime) > cmt) &&
                    now - static_cast<double>(l.st_mtime) < kWwvLiveS;
        w.field("sync_running", sync);
        if (sync) w.field("sync_min", rounded((now - static_cast<double>(a.st_mtime)) / 60));
    }
    // The newest fix in clock_history.jsonl.
    {
        std::string text;
        if (read_tail(join(p.wwv_dir, "clock_history.jsonl"), 64 * 1024, &text)) {
            std::istringstream in(text);
            std::string line, last;
            int bad = 0;
            while (std::getline(in, line)) {
                JsonValue r;
                if (parse_json(line, r) && r.is_object() && num(r, "t_unix")) last = line;
                else if (!line.empty()) ++bad;
            }
            JsonValue r;
            if (!last.empty() && parse_json(last, r)) {
                w.begin_object("last_fix").field("t", rounded(num(r, "t_unix")->n));
                if (auto b = r.get("block"); b && b->type == JsonValue::Type::Number) w.field("block", rounded(b->n));
                if (auto e = num(r, "count_err_ms")) {
                    char b[32];
                    std::snprintf(b, sizeof b, "%.2f", e->n);
                    w.raw("count_err_ms", b);
                }
                if (auto h = num(r, "count_hours")) {
                    char b[32];
                    std::snprintf(b, sizeof b, "%.2f", h->n);
                    w.raw("count_hours", b);
                }
                w.end_object();
            } else {
                w.field_null("last_fix");
            }
            if (bad) w.field("history_bad_lines", bad);
        } else {
            w.field_null("last_fix");
        }
    }
    w.end_object();  // wwv
    w.begin_object("gps").field("available", have_gps).field("fitted", gps_fitted);
    if (!have_gps) {
        w.field("why", gwhy);
    } else {
        w.field("fresh", gfresh).field("age_s", rounded(gage)).field("fix", is_true(gps, "fix"));
        if (auto s = gps.get("sats"); s && s->type == JsonValue::Type::Number) w.field("sats", rounded(s->n));
        else w.field_null("sats");
        w.field("source", printable(str(gps, "source")));
        if (auto x = num(gps, "host_minus_utc_ms")) {
            char b[32];
            std::snprintf(b, sizeof b, "%.3f", x->n);
            w.raw("host_minus_utc_ms", b);
        }
        if (auto x = num(gps, "uncertainty_ms")) {
            char b[32];
            std::snprintf(b, sizeof b, "%.3f", x->n);
            w.raw("uncertainty_ms", b);
        }
        if (auto x = num(gps, "pps_age_s")) w.raw("pps_age_s", one_decimal(x->n));
        const JsonValue* dev = gps.get("device");
        if (dev && dev->is_object() && is_false(*dev, "connected")) w.field("device_connected", false);
        else if (dev && dev->is_object() && is_true(*dev, "connected")) w.field("device_connected", true);
    }
    w.end_object();  // gps
    // No clock source fitted (no scanner, neither file): set_by none is no fault.
    {
        const Fitted cf = clock_fitted(core);
        w.field("fitted", cf.fitted);
        if (!cf.fitted) w.field("why", cf.why);
    }
    w.end_object();  // clock
    // Health check (ale_health.py).
    {
        JsonValue h;
        double mt = 0;
        std::string why;
        w.begin_object("health");
        if (read_json_file(p.health, &h, &mt, &why)) {
            double age = now - (num(h, "t") ? num(h, "t")->n : mt);
            std::string state = str(h, "state");
            w.field("available", true)
                .field("state", state.empty() ? "?" : printable(state))
                .field("age_s", rounded(age))
                .field("stale", age > kHealthStaleS);
            w.begin_array("problems");
            if (const JsonValue* pr = h.get("problems"); pr && pr->is_array())
                for (auto& x : pr->arr)
                    if (x.type == JsonValue::Type::String) w.field("", printable(x.s));
            w.end_array();
        } else {
            w.field("available", false).field("why", why);
        }
        w.end_object();
    }
    // The minute sampler publishes only the current idle CPU notice.
    {
        constexpr double idle_cpu_stale_s = 120;
        JsonValue notice;
        double mt = 0;
        std::string why;
        if (read_json_file(p.idle_cpu, &notice, &mt, &why)) {
            const auto* t = num(notice, "t");
            if (t && t->n > 0 && std::floor(t->n) <= now && now - t->n <= idle_cpu_stale_s) {
                const auto process = str(notice, "process");
                w.begin_object("idle_cpu").raw("sampled_at", num_text(std::floor(t->n)));
                if (!process.empty()) w.field("process", printable(process).substr(0, 80));
                w.end_object();
            }
        }
    }
    // Engine (ale-engine --status).
    {
        JsonValue e;
        double mt = 0;
        std::string why;
        w.begin_object("engine");
        if (read_json_file(p.engine_status, &e, &mt, &why)) {
            double age = now - (num(e, "t") ? num(e, "t")->n : mt);
            w.field("available", true).field("age_s", rounded(age)).field("stale", age > kEngineStaleS);
            w.field("connected", is_true(e, "connected"));
            if (auto lf = num(e, "last_frame")) w.field("last_frame_age_s", rounded(now - lf->n));
            const JsonValue* fe = e.get("front_end");
            for (const char* k : {"overloads_total", "gap_visits", "local_visits"})
                if (fe && fe->is_object())
                    if (auto x = num(*fe, k)) w.field(k, rounded(x->n));
        } else {
            w.field("available", false).field("why", why);
        }
        w.end_object();
    }
    // Scanner log counts (gale_term.py ScanLog).
    {
        ScanLog sl = read_scan_log(p.scan_log);
        w.begin_object("scanner_log").field("available", sl.available);
        if (!sl.available) {
            w.field("why", sl.why);
        } else {
            double age = now - sl.mtime;
            std::string state = sl.stopped ? "stopped" : age > kScanStaleS ? "stale" : "running";
            w.field("state", state).field("age_s", rounded(age)).field("since", sl.since).field("stopped", sl.stopped);
            if (sl.link.empty()) w.field_null("link");
            else w.field("link", sl.link);
            if (sl.last_visit.empty()) w.field_null("last_visit");
            else w.field("last_visit", sl.last_visit);
            w.field("overloads", sl.overloads).field("restarts", sl.restarts);
        }
        w.end_object();
    }
    // Radio: the station controller's radios (Network management), one row
    // per row of its radio table, as receivers_status gives them, in
    // `radio_table`. `radio` keeps its older shape for one release, made from
    // the same rows. With no station controller, the launcher's radio.json.
    if (GaleKey* gk = core.gale_key()) {
        ControllerStatus cs = gk->controller_status();
        w.begin_object("radio");
        if (cs.answered && !cs.radios.empty()) {
            std::string names, why;
            for (auto& r : cs.radios) {
                const std::string n = printable(r.radio);
                names += (names.empty() ? "" : ", ") + n;
                std::string line = n + ": " + (r.transmit ? "transmit" : "receive only");
                if (!r.source.empty()) line += ", " + radio_state(r.source);
                if (!r.channel.empty()) line += " on " + printable(r.channel);
                if (!r.service.empty()) line += " (" + printable(r.service) + ")";
                if (r.source.empty() && !r.why.empty()) line += ", " + no_frequency(printable(r.why));
                why += (why.empty() ? "" : "; ") + line;
            }
            w.field("available", true).field("radio", names).field("why", why).field("t", rounded(cs.at_unix));
        } else {
            w.field("available", false)
                .field("why", !cs.answered ? std::string("the station controller hasn't reported its radios yet")
                                           : std::string("the station controller's radio table has no radio"));
        }
        w.end_object();
    } else {
        JsonValue r;
        double mt = 0;
        std::string why;
        w.begin_object("radio");
        if (read_json_file(p.radio, &r, &mt, &why)) {
            w.field("available", true).field("radio", printable(str(r, "radio"))).field("why", printable(str(r, "why")));
            if (auto t = num(r, "t")) w.field("t", rounded(t->n));
        } else {
            w.field("available", false).field("why", why);
        }
        w.end_object();
    }
    w.begin_object("radio_table");
    write_radios(w, core);
    w.end_object();
    // The limits the stale marks above are judged by (SETTINGS: Stale after).
    w.begin_object("stale_after")
        .raw("clock_s", num_text(kClockMaxH * 3600))
        .raw("gps_s", num_text(kGpsStaleS))
        .raw("health_s", num_text(kHealthStaleS))
        .raw("engine_s", num_text(kEngineStaleS))
        .raw("scanner_s", num_text(kScanStaleS))
        .end_object();
    // The send queue: the folder the core writes each burst into.
    {
        std::error_code ec;
        w.begin_object("send_queue");
        if (p.outbox.empty()) w.field("available", false).field("why", "this station's link has no send queue folder");
        else if (fs::is_directory(p.outbox, ec)) w.field("available", true);
        else w.field("available", false).field("why", "no folder at " + p.outbox + " yet");
        w.end_object();
    }
    // The scanner plan the channel labels are read from.
    {
        std::error_code ec;
        ChannelNames names(core);
        w.begin_object("scan_plan").field("available", fs::is_regular_file(p.scan_plan, ec));
        if (fs::is_regular_file(p.scan_plan, ec)) w.field("labels", static_cast<long long>(names.label_count()));
        else w.field("why", "no file");
        w.end_object();
    }
    // Words in the last hour, across every service the station works: each
    // service's newest word log and the station's, a word in two counted once
    // (read_logs, as word_feed with no service).
    {
        ChannelNames names(core);
        std::string why;
        std::vector<LogRead> logs = read_logs(core, p, nullptr, names, &why);
        std::vector<Word> words;
        std::vector<std::pair<std::string, std::string>> srcs;
        bool partial = false;
        for (auto& r : logs) {
            words.insert(words.end(), r.log.words.begin(), r.log.words.end());
            srcs.emplace_back(r.service, r.log.file);
            partial = partial || (r.log.cut && !r.log.words.empty() && now - r.log.words.front().unix < 3600);
        }
        w.begin_object("words_last_hour").field("available", !logs.empty());
        if (!logs.empty()) {
            write_hour_counts(w, words, now);
            w.field("partial", partial);
        }
        write_sources(w, srcs);
        // No scanner fitted: no word log is no fault (the controller's radio table says so).
        const bool none_fitted = core.link_monitor() && core.link_monitor()->state().no_scanner;
        if (logs.empty() && none_fitted) w.field("why", kNoScannerFitted);
        else if (logs.empty() || !why.empty()) w.field("why", why);
        w.end_object();
    }
    // The scanner's own word on its state, when there is a scanner socket.
    if (LinkMonitor* lm = core.link_monitor()) {
        LinkState s = lm->state();
        w.begin_object("scanner").field("reachable", s.reachable).field("state", s.scanner).field("engine", s.engine).field(
            "clock", s.clock);
        if (s.no_scanner) w.field("fitted", false).field("why", kNoScannerFitted);
        else if (!s.reachable) w.field("why", s.error);
        w.end_object();
    } else {
        w.field_null("scanner");
    }
    w.begin_object("sources")
        .field("wwv_dir", p.wwv_dir)
        .field("gps", p.gps)
        .field("health", p.health)
        .field("engine_status", p.engine_status)
        .field("scan_log", p.scan_log)
        .field("words", p.words)
        .field("radio", core.gale_key() ? std::string("the station controller's status") : p.radio)
        .field("send_queue", p.outbox)
        .field("scan_plan", p.scan_plan)
        .end_object();
    write_store(w, p);
    w.end_object();
    return w.str();
}

// A voice decode derived from a capture, "<capture>.m<n>.melpe<rate>.wav"
// (n 1-11): a decode, not a recording.
bool voice_decode(const std::string& n) {
    const std::string tail = ".wav";
    if (n.size() <= tail.size() || n.compare(n.size() - tail.size(), tail.size(), tail) != 0) return false;
    const std::string s = n.substr(0, n.size() - tail.size());
    const size_t mel = s.rfind(".melpe");
    if (mel == std::string::npos) return false;
    const std::string rate = s.substr(mel + 6);
    if (rate.empty() || rate.find_first_not_of("0123456789") != std::string::npos) return false;
    const size_t m = s.rfind(".m", mel - 1);
    if (m == std::string::npos || m == 0 || mel == 0) return false;
    const std::string k = s.substr(m + 2, mel - m - 2);
    if (k.empty() || k.size() > 2 || k.find_first_not_of("0123456789") != std::string::npos || k[0] == '0') return false;
    const int v = std::atoi(k.c_str());
    return v >= 1 && v <= 11;
}

// A number then Hz, kHz or MHz (the writer refuses one; a line holding one is
// not sent on).
bool rx_freq(const std::string& s) {
    std::string l;
    for (char c : s) l += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (size_t i = l.find("hz"); i != std::string::npos; i = l.find("hz", i + 1)) {
        size_t j = i;
        if (j > 0 && (l[j - 1] == 'k' || l[j - 1] == 'm')) --j;
        while (j > 0 && l[j - 1] == ' ') --j;
        if (j > 0 && std::isdigit(static_cast<unsigned char>(l[j - 1]))) return true;
    }
    return false;
}


// A capture's opaque id (docs/api.md, captures_list): "c" and 16 hex digits of
// the sha256 of its name. The name holds the dial; the id holds none of it. A
// radio's FLAC recording hashes its name with ".flac", so it never takes a
// scanner capture's id.
std::string capture_id(const std::string& base) { return "c" + sha256_hex(base).substr(0, 16); }

// ---- Where recordings are read (captures_list, capture_audio, rx_log's ref) --
//
// The scanner's capture folders: --captures and --captures-fallback, then each
// service's (data.captures, and captures/ in data.fallback). Each radio's
// recordings folders (Paths::radio_recordings, and those found under the
// terminal dir). No folder, radio or receiver is named here: the radios' names
// are the station controller's.

struct RecFolder {
    std::string dir;
    std::string service;  // the service whose folder it is; "" for none
    bool fallback = false;
    bool radio = false;  // a radio's recordings folder (its listings in captures/)
    bool there = false;
    // The store folder of its store-and-fallback pair: a fallback's is the
    // folder its captures move into when the store is back; any other's is
    // its own.
    std::string pair;
};

struct Recording {
    std::string dir, base;  // the sound file's folder, its name with no extension
    bool flac = false;
    size_t folder = 0;  // index into the folder list
    std::string id() const { return capture_id(flac ? base + ".flac" : base); }
    fs::path sound() const { return fs::path(dir) / (base + (flac ? ".flac" : ".wav")); }
    fs::path sidecar() const { return fs::path(dir) / (base + ".json"); }
};

std::string norm_dir(const std::string& d) {
    std::string s = fs::path(d).lexically_normal().string();
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

bool has_suffix(const std::string& s, const std::string& t) {
    return s.size() >= t.size() && s.compare(s.size() - t.size(), t.size(), t) == 0;
}

// A recording's path in a listing: relative, inside the folder, and there.
bool listed_recording(const fs::path& folder, const std::string& rel) {
    if (rel.empty() || rel[0] == '/' || !has_suffix(rel, ".flac")) return false;
    for (auto& part : fs::path(rel))
        if (part == "..") return false;
    std::error_code ec;
    return fs::is_regular_file(folder / rel, ec);
}

// A radio's recordings folder: captures/ in it holds a listing
// (NAME.modems.json) whose `recording` is a file under the folder. A few
// listings are read; the first that names one settles it.
bool is_radio_folder(const fs::path& d) {
    std::error_code ec;
    const fs::path c = d / "captures";
    if (!fs::is_directory(c, ec)) return false;
    int read = 0;
    for (auto& e : fs::directory_iterator(c, ec)) {
        const std::string n = e.path().filename().string();
        if (n.empty() || n[0] == '.' || !has_suffix(n, ".modems.json")) continue;
        JsonValue v;
        double mt = 0;
        std::string why;
        if (read_json_file(e.path().string(), &v, &mt, &why) && listed_recording(d, str(v, "recording"))) return true;
        if (++read >= 20) break;
    }
    return false;
}

// radios: false leaves out the radios' recordings folders (and so reads no
// folder under terminal_dir): the scanner's capture folders only.
std::vector<RecFolder> rec_folders(const Services* all, const Paths& p, bool radios = true) {
    std::vector<RecFolder> out;
    std::set<std::string> seen;
    auto service_of = [&](const std::string& d, bool fb) -> std::string {
        if (all)
            for (const Service* x : all->all()) {
                const std::string f = fb ? service_captures_fallback(p, *x) : service_captures(p, *x);
                if (!f.empty() && norm_dir(f) == norm_dir(d)) return x->name;
            }
        return "";
    };
    auto add = [&](const std::string& dir, const std::string& svc, bool fb, bool radio, const std::string& pair) {
        if (dir.empty() || !seen.insert(norm_dir(dir)).second) return;
        std::error_code ec;
        RecFolder f{dir, svc, fb, radio, fs::is_directory(dir, ec), pair.empty() ? dir : pair};
        out.push_back(f);
    };
    add(p.captures, service_of(p.captures, false), false, false, "");
    add(p.captures_fallback, service_of(p.captures_fallback, true), true, false, p.captures);
    if (all)
        for (const Service* x : all->all()) {
            const std::string store = service_captures(p, *x);
            add(store, x->name, false, false, "");
            add(service_captures_fallback(p, *x), x->name, true, false, store);
        }
    if (!radios) return out;
    for (auto& d : p.radio_recordings) add(d, "", false, true, "");
    std::error_code ec;
    if (!p.terminal_dir.empty() && fs::is_directory(p.terminal_dir, ec)) {
        std::vector<std::string> found;
        for (auto& e : fs::directory_iterator(p.terminal_dir, ec)) {
            const std::string n = e.path().filename().string();
            if (n.empty() || n[0] == '.' || !e.is_directory(ec) || seen.count(norm_dir(e.path().string()))) continue;
            if (is_radio_folder(e.path())) found.push_back(e.path().string());
        }
        std::sort(found.begin(), found.end());
        for (auto& d : found) add(d, "", false, true, "");
    }
    return out;
}

std::vector<RecFolder> rec_folders(AleHost& core, const Paths& p) { return rec_folders(core.services(), p); }

// NAME.flac files in `dir` and in the folders below it, two down at most;
// never in captures/ (the listings) or a hidden folder.
void scan_flac(const std::string& dir, int depth, size_t folder, std::vector<Recording>* out) {
    std::error_code ec;
    for (auto& e : fs::directory_iterator(dir, ec)) {
        const std::string n = e.path().filename().string();
        if (n.empty() || n[0] == '.') continue;
        if (e.is_directory(ec)) {
            if (depth < 2 && !(depth == 0 && n == "captures")) scan_flac(e.path().string(), depth + 1, folder, out);
        } else if (n.size() > 5 && has_suffix(n, ".flac") && e.is_regular_file(ec)) {
            out->push_back({dir, n.substr(0, n.size() - 5), true, folder});
        }
    }
}

// Every recording in the folders, in folder order. A scanner capture is
// NAME.wav (not a voice decode); a radio's is NAME.flac anywhere below its
// folder but captures/, two folders down at most. A name already listed is
// listed once, from the first folder that has it (the store before its fallback).
std::vector<Recording> recordings(const std::vector<RecFolder>& folders) {
    std::vector<Recording> out;
    std::set<std::string> seen;
    for (size_t i = 0; i < folders.size(); ++i) {
        const RecFolder& f = folders[i];
        if (!f.there) continue;
        std::vector<Recording> here;
        std::error_code ec;
        if (!f.radio) {
            for (auto& e : fs::directory_iterator(f.dir, ec)) {
                std::string n = e.path().filename().string();
                if (n.size() > 4 && has_suffix(n, ".wav") && !voice_decode(n) && e.is_regular_file(ec))
                    here.push_back({f.dir, n.substr(0, n.size() - 4), false, i});
            }
        } else {
            scan_flac(f.dir, 0, i, &here);
        }
        std::sort(here.begin(), here.end(), [](const Recording& a, const Recording& b) { return a.base < b.base; });
        for (auto& r : here)
            if (seen.insert(r.id()).second) out.push_back(r);
    }
    return out;
}

std::optional<Recording> recording_by_id(const std::vector<RecFolder>& folders, const std::string& id) {
    if (id.size() != 17 || id[0] != 'c') return std::nullopt;
    for (auto& r : recordings(folders))
        if (r.id() == id) return r;
    return std::nullopt;
}

// The listing of a radio's recording: captures/NAME.modems.json, else its
// newest republished one (NAME.rN.modems.json). "" for none.
std::string radio_listing(const RecFolder& f, const std::string& base) {
    std::error_code ec;
    const fs::path c = fs::path(f.dir) / "captures";
    if (fs::is_regular_file(c / (base + ".modems.json"), ec)) return (c / (base + ".modems.json")).string();
    std::string best;
    long best_n = -1;
    for (auto& e : fs::directory_iterator(c, ec)) {
        const std::string n = e.path().filename().string();
        if (n.rfind(base + ".r", 0) != 0 || !has_suffix(n, ".modems.json")) continue;
        const std::string k = n.substr(base.size() + 2, n.size() - base.size() - 2 - 12);
        if (k.empty() || k.find_first_not_of("0123456789") != std::string::npos || k.size() > 6) continue;
        if (std::stol(k) > best_n) {
            best_n = std::stol(k);
            best = e.path().string();
        }
    }
    return best;
}

// The listing beside a recording: a scanner capture's NAME.modems.json, a
// radio recording's as above. "" for none.
std::string listing_of(const std::vector<RecFolder>& folders, const Recording& r) {
    if (r.flac) return radio_listing(folders[r.folder], r.base);
    std::error_code ec;
    const fs::path l = fs::path(r.dir) / (r.base + ".modems.json");
    return fs::is_regular_file(l, ec) ? l.string() : "";
}

// A folder name as the radio table's recordings_dir allows it
// (station-controller.md): lower-case letters, digits, _ and -, at most 32,
// starting with a letter or digit.
bool recordings_dir_name(const std::string& n) {
    if (n.empty() || n.size() > 32) return false;
    for (size_t i = 0; i < n.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(n[i]);
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        if (!alnum && (i == 0 || (c != '_' && c != '-'))) return false;
    }
    return true;
}

std::string name_list(const std::vector<std::string>& v) {
    std::string o;
    for (size_t i = 0; i < v.size(); ++i) o += (i ? (i + 1 == v.size() ? " and " : ", ") : "") + v[i];
    return o;
}

// The radios the folders' recordings came from. The scanner's captures: the
// receive-only radio its own driver runs (a status row with a `services`
// list), when there is one such. Each radio recordings folder's (Data link):
// the radio table's row whose recordings_dir is the folder's own name, a row
// with none reading as kLegacyRecordingsDir (station-controller.md, "Each
// radio's recordings folder"); of several such rows, those that set it
// outright, then those the controller drives by CAT (a status row with no
// `services` list); the one left. A folder no row names: the station's one
// radio the controller drives by CAT, when it has exactly one. "" where that
// does not settle it, with a why naming the folder. No radio or folder name
// is built in here: both come from the table and the status.
struct RecRadios {
    std::string scanner, scanner_why;
    std::vector<std::string> of, why_of;  // by folder index; "" for a scanner folder
    const std::string& radio(const std::vector<RecFolder>& folders, size_t i) const {
        return folders[i].radio ? of[i] : scanner;
    }
    const std::string& why(const std::vector<RecFolder>& folders, size_t i) const {
        return folders[i].radio ? why_of[i] : scanner_why;
    }
};
RecRadios rec_radios(AleHost& core, const std::vector<RecFolder>& folders) {
    RecRadios out;
    out.of.assign(folders.size(), "");
    out.why_of.assign(folders.size(), "");
    GaleKey* gk = core.gale_key();
    ControllerStatus cs;
    if (gk) cs = gk->controller_status();
    const std::string status_why = !gk ? "no station controller is set up for this station (controller-socket)"
                                       : "the station controller hasn't reported its radios yet";
    std::vector<std::string> own_driver, cat;
    for (auto& r : cs.radios) {
        if (r.no_cat && !r.transmit) own_driver.push_back(printable(r.radio));
        if (!r.no_cat) cat.push_back(printable(r.radio));
    }
    std::sort(cat.begin(), cat.end());
    if (!cs.answered) out.scanner_why = status_why;
    else if (own_driver.size() == 1) out.scanner = own_driver[0];
    else out.scanner_why = "the station controller's status names no single radio for the scanner's captures";
    const RadioTable table = radio_table();
    for (size_t i = 0; i < folders.size(); ++i) {
        if (!folders[i].radio) continue;
        const std::string name = fs::path(norm_dir(folders[i].dir)).filename().string();
        std::vector<const TableRadio*> rows;
        for (auto& r : table.radios)
            if (!r.recordings_dir.empty() && r.recordings_dir == name) rows.push_back(&r);
        if (rows.size() > 1 && std::any_of(rows.begin(), rows.end(), [](const TableRadio* r) { return r->recordings_dir_set; }))
            rows.erase(std::remove_if(rows.begin(), rows.end(), [](const TableRadio* r) { return !r->recordings_dir_set; }),
                       rows.end());
        if (rows.size() > 1) {
            std::vector<const TableRadio*> by_cat;
            for (auto* r : rows)
                if (std::find(cat.begin(), cat.end(), r->radio) != cat.end()) by_cat.push_back(r);
            if (!by_cat.empty()) rows = by_cat;
        }
        if (rows.size() == 1) {
            out.of[i] = rows[0]->radio;
            continue;
        }
        const std::string folder = "the recordings folder " + printable(name);
        if (rows.size() > 1) {
            std::vector<std::string> n;
            for (auto* r : rows) n.push_back(r->radio);
            out.why_of[i] = folder + " is named by more than one radio-table row (" + name_list(n) +
                            ": recordings_dir), so which radio made it is not settled";
            continue;
        }
        const std::string unnamed = folder + " is named by no radio-table row (recordings_dir" +
                                    (table.read ? std::string() : ": " + table.why) + ")";
        if (!cs.answered) out.why_of[i] = unnamed + ", and " + status_why;
        else if (cat.size() == 1) out.of[i] = cat[0];
        else if (cat.empty()) out.why_of[i] = unnamed + ", and the station controller drives no radio by CAT";
        else out.why_of[i] = unnamed + ", and the station controller drives more than one radio by CAT (" +
                             name_list(cat) + ")";
    }
    return out;
}

// ---- Stream heads: the receive event log's word for each radio -------------
//
// A decoder heads its streams with its own word (rx-events.md: HEAD:LABEL),
// which need not be its radio's name (Har's 857Draws recorder heads them
// ft897). The radio of a head is read from the recordings: the stream of a
// radio recordings folder's newest listings, for the radio rec_radios names
// for that folder. Nothing here names a radio or a head.

// The head of a stream (up to its first ':'), when it is a plain word
// (letters, digits, _ . -, at most 64, no frequency); "" otherwise.
std::string stream_head(const std::string& s) {
    const std::string h = s.substr(0, s.find(':'));
    if (h.empty() || h.size() > 64 || rx_freq(h)) return "";
    for (unsigned char c : h)
        if (!std::isalnum(c) && c != '_' && c != '.' && c != '-') return "";
    return h;
}

struct StreamHeads {
    std::map<std::string, std::string> radio_of;            // head -> radio
    std::map<std::string, std::vector<std::string>> heads;  // radio -> its heads, newest listing first
    std::string radio(const std::string& stream) const {
        auto it = radio_of.find(stream_head(stream));
        return it == radio_of.end() ? "" : it->second;
    }
    // The stream headed by its radio's name; "" when no radio has its head.
    std::string radio_stream(const std::string& stream) const {
        const std::string r = radio(stream);
        if (r.empty()) return "";
        const size_t c = stream.find(':');
        return c == std::string::npos ? r : r + stream.substr(c);
    }
};

constexpr int kHeadListings = 8;  // newest listings read per radio recordings folder

// `names`: every radio the station has (the controller's status, the radio
// table). A head carried by two radios' recordings is no one's; a radio's own
// name, as a head, is that radio's unless recordings give it to another.
StreamHeads stream_heads(AleHost& core, const Paths& p, const std::vector<std::string>& names) {
    StreamHeads out;
    const std::vector<RecFolder> folders = rec_folders(core, p);
    const RecRadios radios = rec_radios(core, folders);
    std::map<std::string, std::set<std::string>> claims;  // head -> radios
    // Each radio's listings, from every folder that is its, newest first
    // across them (a name starts with its UTC start).
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> listings;  // radio -> (name, path)
    for (size_t i = 0; i < folders.size(); ++i) {
        const RecFolder& f = folders[i];
        if (!f.radio || !f.there || radios.of[i].empty()) continue;
        std::vector<std::pair<std::string, std::string>> ls;
        std::error_code ec;
        for (auto& e : fs::directory_iterator(fs::path(f.dir) / "captures", ec)) {
            const std::string n = e.path().filename().string();
            if (!n.empty() && n[0] != '.' && has_suffix(n, ".modems.json")) ls.push_back({n, e.path().string()});
        }
        std::sort(ls.rbegin(), ls.rend());
        if (ls.size() > static_cast<size_t>(kHeadListings)) ls.resize(kHeadListings);
        auto& all = listings[radios.of[i]];
        all.insert(all.end(), ls.begin(), ls.end());
    }
    for (auto& [radio, ls] : listings) {
        std::stable_sort(ls.begin(), ls.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        for (auto& l : ls) {
            JsonValue v;
            double mt = 0;
            std::string why;
            if (!read_json_file(l.second, &v, &mt, &why)) continue;
            const std::string h = stream_head(str(v, "stream"));
            if (h.empty()) continue;
            claims[h].insert(radio);
            auto& hs = out.heads[radio];
            if (std::find(hs.begin(), hs.end(), h) == hs.end()) hs.push_back(h);
        }
    }
    for (auto& [h, rs] : claims) {
        if (rs.size() == 1) continue;
        for (auto& r : rs) {
            auto& hs = out.heads[r];
            hs.erase(std::remove(hs.begin(), hs.end(), h), hs.end());
        }
    }
    for (auto& [h, rs] : claims)
        if (rs.size() == 1) out.radio_of[h] = *rs.begin();
    for (auto& n : names)
        if (!n.empty() && !claims.count(n)) out.radio_of.emplace(n, n);
    return out;
}

// Every radio's name: the controller's status rows, then the radio table's.
std::vector<std::string> radio_names(AleHost& core, const RadioTable& table) {
    std::vector<std::string> out;
    if (GaleKey* gk = core.gale_key())
        for (auto& r : gk->controller_status().radios) out.push_back(printable(r.radio));
    for (auto& r : table.radios)
        if (std::find(out.begin(), out.end(), r.radio) == out.end()) out.push_back(r.radio);
    return out;
}

// An ISO UTC time (2026-11-29T00:34:13.837Z) as Unix seconds, or -1.
long long iso_unix(const std::string& s) {
    struct tm tm {};
    const char* e = strptime(s.c_str(), "%Y-%m-%dT%H:%M:%S", &tm);
    if (!e) return -1;
    return static_cast<long long>(timegm(&tm));
}

uint32_t le32(const unsigned char* b) {
    return static_cast<uint32_t>(b[0]) | static_cast<uint32_t>(b[1]) << 8 | static_cast<uint32_t>(b[2]) << 16 |
           static_cast<uint32_t>(b[3]) << 24;
}
uint16_t le16(const unsigned char* b) { return static_cast<uint16_t>(b[0] | b[1] << 8); }

// A PCM WAV's layout, read from its header: where the samples are and their form.
struct WavInfo {
    int rate = 0, channels = 0, bits = 0;
    uint64_t data_at = 0, data_bytes = 0;
};

// The WAV's header, read only. Empty why: playable (16-bit PCM, 1 or 2
// channels, 1000 to 192000 Hz).
bool read_wav_info(std::ifstream& f, uint64_t file_size, WavInfo* w, std::string* why) {
    unsigned char h[12];
    if (!f.read(reinterpret_cast<char*>(h), 12) || std::memcmp(h, "RIFF", 4) != 0 || std::memcmp(h + 8, "WAVE", 4) != 0) {
        *why = "not playable: not a RIFF WAVE file";
        return false;
    }
    uint64_t at = 12;
    bool fmt = false;
    int format = 0;
    while (at + 8 <= file_size) {
        unsigned char c[8];
        f.seekg(static_cast<std::streamoff>(at));
        if (!f.read(reinterpret_cast<char*>(c), 8)) break;
        uint64_t len = le32(c + 4);
        if (std::memcmp(c, "fmt ", 4) == 0) {
            unsigned char b[40] = {};
            size_t n = static_cast<size_t>(std::min<uint64_t>(len, sizeof b));
            if (n < 16 || !f.read(reinterpret_cast<char*>(b), static_cast<std::streamsize>(n))) break;
            format = le16(b);
            w->channels = le16(b + 2);
            w->rate = static_cast<int>(le32(b + 4));
            w->bits = le16(b + 14);
            // WAVE_FORMAT_EXTENSIBLE: the sub-format's first two bytes.
            if (format == 0xFFFE && n >= 26) format = le16(b + 24);
            fmt = true;
        } else if (std::memcmp(c, "data", 4) == 0) {
            if (!fmt) break;
            w->data_at = at + 8;
            // A header written before the length was known says 0 or more
            // than is there: the samples are what the file holds.
            uint64_t have = file_size - w->data_at;
            w->data_bytes = (len == 0 || len > have) ? have : len;
            if (format != 1 || w->bits != 16 || w->channels < 1 || w->channels > 2 || w->rate < 1000 ||
                w->rate > 192000) {
                *why = "not playable: the core plays 16-bit PCM WAV, 1 or 2 channels, 1000 to 192000 Hz";
                return false;
            }
            return true;
        }
        at += 8 + len + (len & 1);
    }
    *why = "not playable: no sound data in the file";
    return false;
}

constexpr double kAudioMaxS = 60;           // max_s at most
constexpr double kAudioDefaultS = 30;
constexpr uint64_t kAudioMaxBytes = 720 * 1024;  // base64 of it stays under the 1 MiB frame

std::string capture_audio(AleHost& core, std::map<std::string, std::string>& req) {
    Paths p = paths();
    const std::string id = req["id"];
    if (id.empty()) return error_reply("id: the recording's id, as captures_list gives it");
    double from = 0, max_s = kAudioDefaultS;
    if (!req["from_s"].empty() && (!plain_decimal(req["from_s"], &from) || from < 0 || !std::isfinite(from)))
        return error_reply("from_s: seconds from the start, 0 or more");
    if (!req["max_s"].empty() && (!plain_decimal(req["max_s"], &max_s) || max_s <= 0 || !std::isfinite(max_s)))
        return error_reply("max_s: above 0 (at most 60 are sent)");
    max_s = std::min(max_s, kAudioMaxS);
    const std::vector<RecFolder> folders = rec_folders(core, p);
    auto c = recording_by_id(folders, id);
    if (!c) return error_reply("id: no recording with that id");
    std::error_code ec;
    // No sidecar yet (or, for a radio's recording, one not closed): its
    // recorder is still writing it, or it was cut off.
    JsonValue side;
    double mt = 0;
    std::string why;
    if (!fs::is_regular_file(c->sidecar(), ec)) return error_reply("that recording is still being written");
    if (c->flac && read_json_file(c->sidecar().string(), &side, &mt, &why) && is_false(side, "closed"))
        return error_reply("that recording is still being written");
    int rate = 0, channels = 0;
    uint64_t frames = 0, first = 0, want = 0;
    std::string pcm;
    if (c->flac) {
        flac::Reader r;
        if (!r.open(c->sound().string(), &why)) return error_reply(why);
        rate = r.info().rate;
        channels = r.info().channels;
        frames = r.info().frames;
        if (frames == 0)
            if (auto n = num(side, "frames"); n && n->n > 0) frames = static_cast<uint64_t>(n->n);
        if (frames == 0) return error_reply("not playable: the recording does not say its length");
        const uint64_t frame = static_cast<uint64_t>(channels) * 2;
        first = std::min<uint64_t>(frames, static_cast<uint64_t>(std::floor(from * rate)));
        want = std::min<uint64_t>(static_cast<uint64_t>(std::floor(max_s * rate)), kAudioMaxBytes / frame);
        want = std::min<uint64_t>(want, frames - first);
        if (want && !r.read(first, want, &pcm, &why)) return error_reply(why);
        want = pcm.size() / frame;
        // A recording whose frames stop short of its length ends there.
        if (want == 0 && first < frames) frames = first;
    } else {
        const fs::path wav = c->sound();
        uint64_t size = fs::file_size(wav, ec);
        if (ec) return error_reply("that recording can't be read now");
        std::ifstream f(wav, std::ios::binary);  // read only
        if (!f) return error_reply("that recording can't be read now");
        WavInfo w;
        if (!read_wav_info(f, size, &w, &why)) return error_reply(why);
        rate = w.rate;
        channels = w.channels;
        const uint64_t frame = static_cast<uint64_t>(w.channels) * 2;
        frames = w.data_bytes / frame;
        first = std::min<uint64_t>(frames, static_cast<uint64_t>(std::floor(from * w.rate)));
        want = static_cast<uint64_t>(std::floor(max_s * w.rate));
        want = std::min<uint64_t>(want, kAudioMaxBytes / frame);
        want = std::min<uint64_t>(want, frames - first);
        pcm.assign(static_cast<size_t>(want * frame), '\0');
        if (want) {
            f.seekg(static_cast<std::streamoff>(w.data_at + first * frame));
            if (!f.read(pcm.data(), static_cast<std::streamsize>(pcm.size())))
                return error_reply("that recording can't be read now");
        }
    }
    JsonWriter o;
    o.begin_object()
        .field("ok", true)
        .field("id", id)
        .field("rate", rate)
        .field("channels", channels)
        .raw("from_s", num_text(static_cast<double>(first) / rate))
        .raw("seconds", num_text(static_cast<double>(want) / rate))
        .raw("total_s", num_text(static_cast<double>(frames) / rate))
        .field("done", first + want >= frames)
        .field("pcm", base64_encode(pcm));
    write_store(o, p);
    o.end_object();
    return o.str();
}

// A text from a recorder's file, passed on only when it names no dial.
std::string no_dial_text(const std::string& s) { return rx_freq(s) ? "" : printable(s); }

std::string captures_list(AleHost& core, std::map<std::string, std::string>& req) {
    Paths p = paths();
    int limit = int_arg(req, "limit", 20, 1, 200);
    ChannelNames names(core);
    JsonWriter w;
    w.begin_object().field("ok", true);
    std::error_code ec;
    const std::vector<RecFolder> folders = rec_folders(core, p);
    const RecRadios radios = rec_radios(core, folders);
    bool any = false, any_fb = false;
    for (auto& f : folders) {
        any = any || f.there;
        any_fb = any_fb || (f.fallback && f.there);
    }
    auto write_folders = [&] {
        w.begin_array("folders");
        for (auto& f : folders) {
            w.begin_object().field("kind", f.radio ? "radio" : "scanner");
            text_or_null(w, "service", f.service);
            const size_t i = static_cast<size_t>(&f - folders.data());
            text_or_null(w, "source", radios.radio(folders, i));
            if (f.radio && radios.of[i].empty()) w.field("source_why", radios.why_of[i]);
            w.field("fallback", f.fallback).field("there", f.there).end_object();
        }
        w.end_array();
    };
    if (!any) {
        w.field("available", false)
            .field("why", "no capture or recording folder is there (captures: " + p.captures + ")")
            .begin_array("captures")
            .end_array();
        write_folders();
        write_store(w, p);
        w.end_object();
        return w.str();
    }
    std::vector<Recording> all = recordings(folders);
    std::stable_sort(all.begin(), all.end(), [](const Recording& a, const Recording& b) { return a.base > b.base; });
    w.field("available", true).field("total", static_cast<long long>(all.size()));
    // The station's own two folders, as before.
    const bool fb_set = !p.captures_fallback.empty() && p.captures_fallback != p.captures;
    if (fb_set)
        w.field("store_folder", fs::is_directory(p.captures, ec)).field("fallback_folder",
                                                                         fs::is_directory(p.captures_fallback, ec));
    // source_why only when a recording has no radio named: a name missing for
    // folders with no recording in them (a station with no scanner, its
    // captures folder empty) leaves every row with a source.
    {
        std::vector<std::string> whys;
        for (auto& r : all)
            if (radios.radio(folders, r.folder).empty()) {
                const std::string& y = radios.why(folders, r.folder);
                if (std::find(whys.begin(), whys.end(), y) == whys.end()) whys.push_back(y);
            }
        if (!whys.empty()) {
            std::string y;
            for (auto& x : whys) y += (y.empty() ? "" : "; ") + x;
            w.field("source_why", y);
        }
    }
    write_folders();
    std::map<std::string, std::set<std::string>> files;  // folder -> its files, read once each
    auto files_of = [&](const std::string& d) -> const std::set<std::string>& {
        auto it = files.find(d);
        if (it != files.end()) return it->second;
        auto& here = files[d];
        for (auto& e : fs::directory_iterator(d, ec)) here.insert(e.path().filename().string());
        return here;
    };
    w.begin_array("captures");
    for (size_t i = 0; i < all.size() && static_cast<int>(i) < limit; ++i) {
        const Recording& r = all[i];
        const RecFolder& f = folders[r.folder];
        // The id is of the file's own name; the name shown has its dial named.
        w.begin_object().field("id", r.id()).field("name", name_dials(r.base, names));
        const std::string source = radios.radio(folders, r.folder);
        text_or_null(w, "source", source);
        if (f.radio && source.empty()) w.field("source_why", radios.why_of[r.folder]);
        if (fb_set || any_fb) w.field("fallback", f.fallback);
        auto sz = fs::file_size(r.sound(), ec);
        if (ec) w.field_null("size");
        else w.field("size", static_cast<long long>(sz));
        JsonValue d;
        double mt = 0;
        std::string why, service;
        const bool side = read_json_file(r.sidecar().string(), &d, &mt, &why);
        if (side) service = str(d, "service");
        JsonValue lst;
        const std::string lpath = r.flac ? radio_listing(f, r.base) : "";
        const bool listed = !lpath.empty() && read_json_file(lpath, &lst, &mt, &why);
        if (service.empty() && listed) service = str(lst, "service");
        if (service.empty()) service = f.service;
        svc_fields(w, valid_service_name(service) ? service : "");
        if (r.flac) {
            const std::string stream = listed ? no_dial_text(str(lst, "stream")) : "";
            text_or_null(w, "stream", stream);
            // The same stream headed by the radio that made it (the decoder's
            // own head need not be its radio's name).
            const size_t c = stream.find(':');
            text_or_null(w, "radio_stream",
                         stream.empty() || source.empty() || stream_head(stream).empty()
                             ? ""
                             : source + (c == std::string::npos ? "" : stream.substr(c)));
        }
        if (side && !(r.flac && is_false(d, "closed"))) {
            w.field("open", false);
            if (r.flac) {
                if (long long t = iso_unix(str(d, "start_utc")); t > 0) w.field("start", t);
                if (auto s = num(d, "seconds")) w.raw("seconds", one_decimal(s->n));
                w.field("trigger", no_dial_text(str(d, "kind")));
                if (std::string label = no_dial_text(str(d, "label")); !label.empty()) w.field("channel", label);
            } else {
                if (auto t = num(d, "utc_start_unix")) w.field("start", rounded(t->n));
                if (auto s = num(d, "seconds")) w.raw("seconds", one_decimal(s->n));
                w.field("trigger", printable(str(d, "trigger")));
                std::string label = str(d, "label");
                if (label.empty())
                    if (auto k = num(d, "khz")) label = names.name(k->n);
                w.field("channel", printable(label));
                if (auto x = d.get("window"); x && x->type == JsonValue::Type::Number) w.field("window", rounded(x->n));
                std::string ck = str(d, "clock");
                if (ck == "wwv" || ck == "host") w.field("clock", ck);
                if (auto x = num(d, "lost_s")) w.raw("lost_s", one_decimal(x->n));
            }
        } else {
            w.field("open", true);  // no sidecar yet (or not closed): still being written, or cut off
        }
        int payloads = 0;
        if (r.flac) {
            w.field("modems", listed);
            const std::set<std::string>& here = files_of((fs::path(f.dir) / "captures").string());
            for (auto it = here.lower_bound(r.base + "."); it != here.end() && it->rfind(r.base + ".", 0) == 0; ++it)
                if (has_suffix(*it, ".bin")) ++payloads;
        } else {
            const std::set<std::string>& here = files_of(r.dir);
            w.field("modems", here.count(r.base + ".modems.json") > 0);
            for (auto it = here.lower_bound(r.base + "."); it != here.end() && it->rfind(r.base + ".", 0) == 0; ++it)
                if (has_suffix(*it, ".bin")) ++payloads;
        }
        w.field("payloads", payloads).end_object();
    }
    w.end_array();
    write_store(w, p);
    w.end_object();
    return w.str();
}

// ---- rx_log: the receive event log (greybeard-ale docs/rx-events.md) --------
//
// The decoders write it; the core reads it and passes lines on. Never written.

constexpr uint64_t kRxReadBytes = 4u << 20;  // a list or tail read, both folders together
constexpr uint64_t kRxRefBytes = 16u << 20;  // a ref read
constexpr int kRxMaxLimit = 500;

// The schema's fields, in the writer's order. Nothing else is passed on.
const char* const kRxFields[] = {"t",     "stream", "src",    "event",  "waveform", "mode", "quality_db",
                                 "eom",   "bytes",  "sha256", "result", "why",      "ref",  "decoder"};

struct RxLine {
    std::string t, stream, result, ref, json;
    uint64_t seq = 0;  // read order across both folders: a later write has a higher seq
};

// One log line as the reply carries it, or false (not a schema line, or
// holding a frequency).
bool rx_line(const std::string& text, RxLine* out) {
    JsonValue v;
    if (!parse_json(text, v) || !v.is_object()) return false;
    for (const char* k : {"t", "stream", "event"}) {
        const JsonValue* x = v.get(k);
        if (!x || x->type != JsonValue::Type::String || x->s.empty()) return false;
    }
    JsonWriter w;
    w.begin_object();
    for (const char* k : kRxFields) {
        const JsonValue* x = v.get(k);
        if (!x) continue;
        if (x->type == JsonValue::Type::String) {
            if (rx_freq(x->s)) return false;
            w.field(k, printable(x->s));
        } else if (x->type == JsonValue::Type::Number && std::isfinite(x->n)) {
            w.raw(k, num_text(x->n));
        } else if (x->type == JsonValue::Type::Bool) {
            w.field(k, x->b);
        }
    }
    w.end_object();
    out->t = printable(str(v, "t"));
    out->stream = printable(str(v, "stream"));
    out->result = printable(str(v, "result"));
    out->ref = printable(str(v, "ref"));
    out->json = w.str();
    return true;
}

// A folder's day files, rx-YYYYMMDD.jsonl, by day (oldest first).
std::vector<std::pair<std::string, std::string>> rx_days(const std::string& dir) {
    std::vector<std::pair<std::string, std::string>> out;  // (day, path)
    std::error_code ec;
    if (dir.empty() || !fs::is_directory(dir, ec)) return out;
    for (auto& e : fs::directory_iterator(dir, ec)) {
        std::string n = e.path().filename().string();
        if (n.size() != 17 || n.rfind("rx-", 0) != 0 || n.compare(11, 6, ".jsonl") != 0) continue;
        std::string day = n.substr(3, 8);
        if (day.find_first_not_of("0123456789") != std::string::npos || !e.is_regular_file(ec)) continue;
        out.emplace_back(day, e.path().string());
    }
    std::sort(out.begin(), out.end());
    return out;
}

// Where a folder's newest day file had got to: its day and the byte after its
// last whole line.
struct RxMark {
    std::string day;  // "" none
    uint64_t at = 0;
};

// The event log's folders (rx_log), each once: modem-rx ("m"), then
// modem-rx beside each radio recordings folder (each
// "x" and 8 hex digits of its path's sha256, so a cursor keeps naming the same
// folder), then modem-rx-fallback ("f").
struct RxFolder {
    std::string dir, key;
    bool there = false;
};

// The cursor: "m=DAY.AT;f=DAY.AT", then ";KEY=DAY.AT" for each other folder.
std::string rx_cursor(const std::vector<RxFolder>& fs_, const std::map<std::string, RxMark>& marks) {
    auto one = [](const RxMark& x) { return (x.day.empty() ? std::string("0") : x.day) + "." + std::to_string(x.at); };
    auto at = [&](const std::string& k) {
        auto it = marks.find(k);
        return it == marks.end() ? RxMark{} : it->second;
    };
    std::string s = "m=" + one(at("m")) + ";f=" + one(at("f"));
    for (auto& f : fs_)
        if (f.key != "m" && f.key != "f") s += ";" + f.key + "=" + one(at(f.key));
    return s;
}
// An older reply's cursor ("m=...;f=...") parses as before; a folder it does
// not name is read whole.
bool rx_parse_cursor(const std::string& c, std::map<std::string, RxMark>* marks) {
    auto one = [](const std::string& s, RxMark* x) {
        size_t dot = s.find('.');
        if (dot == std::string::npos) return false;
        std::string day = s.substr(0, dot), at = s.substr(dot + 1);
        if (day != "0" && (day.size() != 8 || day.find_first_not_of("0123456789") != std::string::npos)) return false;
        if (at.empty() || at.size() > 15 || at.find_first_not_of("0123456789") != std::string::npos) return false;
        x->day = day == "0" ? "" : day;
        x->at = std::stoull(at);
        return true;
    };
    if (c.size() > 1024) return false;
    std::istringstream in(c);
    std::string part;
    int n = 0;
    while (std::getline(in, part, ';')) {
        const size_t eq = part.find('=');
        if (eq == std::string::npos) return false;
        const std::string k = part.substr(0, eq);
        const bool other = k.size() == 9 && k[0] == 'x' && k.find_first_not_of("0123456789abcdef", 1) == std::string::npos;
        if ((n == 0 && k != "m") || (n == 1 && k != "f") || (n > 1 && !other) || marks->count(k)) return false;
        RxMark m;
        if (!one(part.substr(eq + 1), &m)) return false;
        (*marks)[k] = m;
        ++n;
    }
    return n >= 2;
}

// Reads one folder's lines, newest day first, each day from `from` (the
// cursor's day: its offset; a later day: 0) to its last whole line, while
// *budget lasts. Days before `from.day` aren't read. *mark: where the newest
// file had got to. *cut: lines were left unread for the budget.
void rx_read_folder(const std::string& dir, const RxMark& from, uint64_t* budget, std::vector<RxLine>* out,
                    uint64_t* seq, RxMark* mark, bool* cut, int* dropped) {
    auto days = rx_days(dir);
    bool newest = true;
    for (auto it = days.rbegin(); it != days.rend(); ++it) {
        if (!from.day.empty() && it->first < from.day) break;
        if (*budget == 0) {  // nothing read here, so the mark stays where it was
            *cut = true;
            break;
        }
        std::error_code ec;
        uint64_t size = fs::file_size(it->second, ec);
        if (ec) continue;
        uint64_t start = (!from.day.empty() && it->first == from.day && from.at <= size) ? from.at : 0;
        std::ifstream f(it->second, std::ios::binary);
        if (!f) continue;
        uint64_t len = size - start;
        bool cut_here = false;
        if (len > *budget) {
            start = size - *budget;
            len = *budget;
            cut_here = true;
        }
        std::string text(static_cast<size_t>(len), '\0');
        f.seekg(static_cast<std::streamoff>(start));
        if (len && !f.read(text.data(), static_cast<std::streamsize>(len))) continue;
        *budget -= len;
        size_t last_nl = text.rfind('\n');
        if (newest) {
            mark->day = it->first;
            mark->at = last_nl == std::string::npos ? start : start + last_nl + 1;
            newest = false;
        }
        if (last_nl == std::string::npos) text.clear();
        else text.resize(last_nl + 1);  // a line still being written waits for the next read
        size_t b = 0;
        if (cut_here) {  // the cut fell inside a line: from the next whole one
            size_t nl = text.find('\n');
            b = nl == std::string::npos ? text.size() : nl + 1;
        }
        // In file order, so seq follows the writes.
        std::vector<RxLine> here;
        while (b < text.size()) {
            size_t e = text.find('\n', b);
            std::string line = text.substr(b, e - b);
            b = e + 1;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;
            RxLine l;
            if (rx_line(line, &l)) here.push_back(std::move(l));
            else ++*dropped;
        }
        // Older days are read later but written earlier: they go in front,
        // so *out is in write order and seq (below) follows it.
        out->insert(out->begin(), here.begin(), here.end());
        if (cut_here) {
            *cut = true;
            break;
        }
    }
    for (auto& l : *out)
        if (l.seq == 0) l.seq = ++*seq;
}

bool rx_stream_matches(const std::string& stream, const std::string& want) {
    return want.empty() || stream == want || (stream.size() > want.size() && stream.compare(0, want.size(), want) == 0 &&
                                              stream[want.size()] == ':');
}

// The lines, each as written and then the radio its head is, by its name in
// the controller's radio table (radio, radio_stream; null when none is).
std::string rx_lines_json(const std::vector<const RxLine*>& lines, const StreamHeads& sh) {
    std::string s = "[";
    for (size_t i = 0; i < lines.size(); ++i) {
        const RxLine& l = *lines[i];
        JsonWriter w;
        w.begin_object();
        text_or_null(w, "radio", sh.radio(l.stream));
        text_or_null(w, "radio_stream", sh.radio_stream(l.stream));
        w.end_object();
        const std::string add = w.str();  // {"radio":...,"radio_stream":...}
        std::string one = l.json;
        one.pop_back();  // its '}'
        s += (i ? "," : "") + one + (one.size() > 1 ? "," : "") + add.substr(1);
    }
    return s + "]";
}

// The recording a burst came from: a recording whose name starts with the
// ref's UTC start (a recorder names a recording by its start, then a tag). Of
// those, the first whose listing's stream is the burst's stream, else the
// first. The burst's place in it is from that listing: the Nth verdict of the
// ref's waveform (rx-events.md: the burst's index among that waveform's).
void write_ref_capture(JsonWriter& w, AleHost& core, const Paths& p, const std::string& ref, const std::string& source) {
    const size_t hash = ref.find('#');
    const std::string start = ref.substr(0, hash);
    const std::vector<RecFolder> folders = rec_folders(core, p);
    std::optional<Recording> hit;
    JsonValue listing;
    bool listed = false;
    if (start.size() == 16 && start[8] == 'T' && start[15] == 'Z')
        for (auto& r : recordings(folders)) {
            if (r.base.rfind(start + "_", 0) != 0) continue;
            const std::string l = listing_of(folders, r);
            JsonValue v;
            double mt = 0;
            std::string why;
            const bool ok = !l.empty() && read_json_file(l, &v, &mt, &why);
            const std::string stream = ok ? str(v, "stream") : "";
            if (ok && !source.empty() && stream.substr(0, stream.find(':')) == source) {
                hit = r;
                listing = v;
                listed = true;
                break;
            }
            if (!hit) {
                hit = r;
                listing = v;
                listed = ok;
            }
        }
    if (!hit) {
        w.field_null("capture").field("why", "the recording it came from is not in the capture or recording folders the "
                                             "core reads");
        return;
    }
    ChannelNames names(core);
    const RecRadios radios = rec_radios(core, folders);
    w.begin_object("capture").field("id", hit->id()).field("source", printable(source));
    text_or_null(w, "radio", radios.radio(folders, hit->folder));
    JsonValue d;
    double mt = 0;
    std::string why;
    const bool side = read_json_file(hit->sidecar().string(), &d, &mt, &why);
    long long t0 = -1;
    if (side && hit->flac) t0 = iso_unix(str(d, "start_utc"));
    else if (side && num(d, "utc_start_unix")) t0 = rounded(num(d, "utc_start_unix")->n);
    if (t0 <= 0) {
        struct tm tm {};
        if (strptime(start.c_str(), "%Y%m%dT%H%M%SZ", &tm)) t0 = static_cast<long long>(timegm(&tm));
    }
    if (t0 > 0) w.field("start", t0);
    if (side) {
        if (auto s = num(d, "seconds")) w.raw("seconds", one_decimal(s->n));
        std::string label = no_dial_text(str(d, "label"));
        if (label.empty() && !hit->flac)
            if (auto k = num(d, "khz")) label = names.name(k->n);
        if (!label.empty()) w.field("channel", printable(label));
    }
    // Where in the recording the burst is.
    const std::string burst = hash == std::string::npos ? "" : ref.substr(hash + 1);
    const size_t dot = burst.rfind('.');
    const JsonValue* vs = listed ? listing.get("verdicts") : nullptr;
    bool placed = false;
    if (vs && vs->is_array() && dot != std::string::npos && dot + 1 < burst.size() && burst.size() - dot <= 4 &&
        burst.find_first_not_of("0123456789", dot + 1) == std::string::npos) {
        const std::string wf = burst.substr(0, dot);
        const int nth = std::atoi(burst.c_str() + dot + 1);
        int k = 0;
        for (auto& v : vs->arr) {
            if (!v.is_object() || str(v, "waveform") != wf || ++k != nth) continue;
            const JsonValue* a = num(v, "start_s");
            const JsonValue* b = num(v, "end_s");
            if (a && a->n >= 0) {
                w.raw("burst_start_s", one_decimal(a->n));
                if (b && b->n >= a->n) w.raw("burst_end_s", one_decimal(b->n));
                placed = true;
            }
            break;
        }
    }
    if (!placed) w.field_null("burst_start_s").field_null("burst_end_s");
    w.end_object();
}

// The event log's folders, each once (RxFolder). Every decoder writes the
// log in the station's folder on the store, beside the radios' recordings
// folders (rx-events.md, "Where it goes"), so modem-rx is looked for there
// too: a station that sets only radio-recordings is read where its decoders
// write. *radio_there: a radio recordings folder is there.
std::vector<RxFolder> rx_folders(AleHost& core, const Paths& p, bool* radio_there) {
    std::vector<RxFolder> out;
    std::set<std::string> seen;
    std::error_code ec;
    auto add = [&](const std::string& dir, const std::string& key) {
        if (dir.empty() || !seen.insert(norm_dir(dir)).second) return;
        out.push_back({dir, key.empty() ? "x" + sha256_hex(norm_dir(dir)).substr(0, 8) : key, fs::is_directory(dir, ec)});
    };
    add(p.modem_rx, "m");
    const std::string fb = p.modem_rx_fallback;
    const bool fb_own = !fb.empty() && seen.insert(norm_dir(fb)).second;  // its own place, last
    *radio_there = false;
    for (auto& f : rec_folders(core, p)) {
        if (!f.radio) continue;
        *radio_there = *radio_there || f.there;
        const fs::path parent = fs::path(norm_dir(f.dir)).parent_path();
        if (!parent.empty()) add((parent / "modem-rx").string(), "");
    }
    if (fb_own) {
        seen.erase(norm_dir(fb));
        add(fb, "f");
    }
    return out;
}

std::string rx_log(AleHost& core, std::map<std::string, std::string>& req) {
    Paths p = paths();
    bool radio_there = false;
    const std::vector<RxFolder> folders = rx_folders(core, p, &radio_there);
    bool any_there = false, fb_set = false, main_there = false, fb_there = false;
    for (auto& f : folders) {
        any_there = any_there || f.there;
        if (f.key == "m") main_there = f.there;
        if (f.key == "f") fb_set = true, fb_there = f.there;
    }
    const bool by_ref = req.count("ref") && !req["ref"].empty();
    JsonWriter w;
    if (!any_there && !(radio_there && !by_ref)) {
        std::string where;
        for (auto& f : folders) where += (where.empty() ? "" : ", ") + f.dir;
        w.begin_object().field("ok", true).field("available", false).field("why", "no modem-rx folder at " + where);
        if (by_ref) w.field("ref", printable(req["ref"]));
        w.begin_array("lines").end_array();
        write_store(w, p);
        w.end_object();
        return w.str();
    }
    const RadioTable table = radio_table();
    const StreamHeads sh = stream_heads(core, p, radio_names(core, table));
    if (by_ref) {
        const std::string ref = req["ref"];
        if (ref.size() > 100) return error_reply("ref: no burst with that ref in the log");
        RxMark from;  // the ref's day on: a verdict may come the next day
        if (ref.size() >= 8 && ref.substr(0, 8).find_first_not_of("0123456789") == std::string::npos)
            from.day = ref.substr(0, 8);
        uint64_t budget = kRxRefBytes, seq = 0;
        std::vector<RxLine> all;
        bool cut = false;
        int dropped = 0;
        for (auto& f : folders) {
            if (!f.there) continue;
            std::vector<RxLine> here;
            RxMark m;
            rx_read_folder(f.dir, from, &budget, &here, &seq, &m, &cut, &dropped);
            all.insert(all.end(), here.begin(), here.end());
        }
        std::vector<const RxLine*> hit;
        for (auto& l : all)
            if (l.ref == ref) hit.push_back(&l);
        if (hit.empty()) return error_reply("ref: no burst with that ref in the log");
        std::stable_sort(hit.begin(), hit.end(), [](const RxLine* a, const RxLine* b) {
            return a->t != b->t ? a->t < b->t : a->seq < b->seq;
        });
        std::string source = hit.front()->stream.substr(0, hit.front()->stream.find(':'));
        w.begin_object().field("ok", true).field("available", true).field("ref", printable(ref)).raw(
            "lines", rx_lines_json(hit, sh));
        write_ref_capture(w, core, p, ref, source);
        write_store(w, p);
        w.end_object();
        return w.str();
    }
    int limit = int_arg(req, "limit", 100, 1, kRxMaxLimit);
    const std::string stream = req["stream"], result = req["result"];
    std::map<std::string, RxMark> from;
    const bool tail = req.count("since") && !req["since"].empty();
    if (tail && !rx_parse_cursor(req["since"], &from))
        return error_reply("since: a cursor from an earlier rx_log reply");
    // A tail read starts each folder at its cursor; a folder the cursor never
    // saw (day 0, or not named) is read whole, within the budget.
    uint64_t budget = kRxReadBytes, seq = 0;
    std::vector<RxLine> all;
    std::map<std::string, RxMark> marks = from;
    bool cut = false;
    int dropped = 0;
    for (auto& f : folders) {
        if (!f.there) continue;
        std::vector<RxLine> here;
        RxMark start = tail && from.count(f.key) ? from[f.key] : RxMark{};
        RxMark m = start;
        rx_read_folder(f.dir, start, &budget, &here, &seq, &m, &cut, &dropped);
        marks[f.key] = m;
        all.insert(all.end(), here.begin(), here.end());
    }
    std::vector<const RxLine*> hit;
    for (auto& l : all) {
        if (!result.empty() && l.result != result) continue;
        const std::string rs = stream.empty() ? "" : sh.radio_stream(l.stream);
        if (rx_stream_matches(l.stream, stream) || (!rs.empty() && rx_stream_matches(rs, stream))) hit.push_back(&l);
    }
    std::stable_sort(hit.begin(), hit.end(), [](const RxLine* a, const RxLine* b) {
        return a->t != b->t ? a->t > b->t : a->seq > b->seq;
    });
    const bool more = hit.size() > static_cast<size_t>(limit) || cut;
    if (hit.size() > static_cast<size_t>(limit)) hit.resize(static_cast<size_t>(limit));
    w.begin_object()
        .field("ok", true)
        .field("available", true)
        .raw("lines", rx_lines_json(hit, sh))
        .field("cursor", rx_cursor(folders, marks))
        .field("more", more);
    if (!any_there) w.field("why", "no receive event has been written yet: the decoders make the log's folder with "
                                  "its first line");
    if (dropped) w.field("dropped", dropped);
    if (fb_set) w.field("store_folder", main_there).field("fallback_folder", fb_there);
    write_store(w, p);
    w.end_object();
    return w.str();
}

// ---- receivers_status: where each receiver is, as its driver reports it ------
//
// The core decides nothing here. The radio the scanner runs is the scanner's
// status (link-socket); every other radio its row of the station controller's
// (controller-socket); both are polled already. Rows are the controller's
// radios, by its names: no radio or stream head is named here.

// The controller's source in the station's words: net, parked, claimed, else as it is.
std::string radio_state(const std::string& source) {
    static const std::map<std::string, std::string> kStates = {
        {"schedule", "net"}, {"park", "parked"}, {"claim", "claimed"}};
    auto st = kStates.find(source);
    return st != kStates.end() ? st->second : printable(source);
}

const TableRadio* table_row(const RadioTable& t, const std::string& radio) {
    for (auto& r : t.radios)
        if (r.radio == radio) return &r;
    return nullptr;
}

// The radio the scanner runs: the receiver the controller's scan_status
// names, else the one status row its own driver runs (a `services` list),
// else the one receive-only status row that names a driver, else the radio
// table's one receive-only row. "" for none, and on a station with no scanner.
std::string scanner_radio(AleHost& core, const std::vector<ControllerRadio>& rows, const RadioTable& t) {
    if (LinkMonitor* lm = core.link_monitor()) {
        LinkState s = lm->state();
        if (s.no_scanner) return "";
        if (!s.radio.empty()) return printable(s.radio);
    }
    auto only = [](const std::vector<std::string>& v) { return v.size() == 1 ? v[0] : std::string(); };
    std::vector<std::string> own, rx_driver, rx_table;
    for (auto& r : rows) {
        if (r.no_cat && !r.transmit) own.push_back(printable(r.radio));
        if (!r.transmit && !r.driver.empty()) rx_driver.push_back(printable(r.radio));
    }
    for (auto& r : t.radios)
        if (!r.transmit && r.receive) rx_table.push_back(r.radio);
    if (!only(own).empty()) return only(own);
    if (!only(rx_driver).empty()) return only(rx_driver);
    return rows.empty() ? only(rx_table) : "";
}

// The scanner's state, from its status (as scanner_status reads it).
void write_scanner_state(JsonWriter& w, AleHost& core) {
    LinkMonitor* lm = core.link_monitor();
    if (!lm) {
        w.field("available", false).field("why", "no scanner socket is set (link-socket)");
        return;
    }
    LinkState s = lm->state();
    if (!s.reachable || s.raw.empty()) {
        std::string why = s.polled_at == 0 ? "the scanner hasn't answered yet" : "the scanner isn't answering";
        if (!s.error.empty()) why += ": " + no_frequency(printable(s.error));
        w.field("available", false).field("why", why);
        return;
    }
    JsonValue v;
    parse_json(s.raw, v);
    std::string state = s.scanner == "scan" ? "scanning" : printable(s.scanner);
    long long window = 0;
    if (auto x = num(v, "window")) window = rounded(x->n);
    std::string plan = no_frequency(printable(s.plan));
    std::string label = plan.empty() ? "" : plan + (window > 0 ? ":" + std::to_string(window) : "");
    std::string why;
    if (s.scanner == "scan") {
        why = "scanning plan " + (plan.empty() ? std::string("(unnamed)") : plan) +
              (window > 0 ? ", window " + std::to_string(window) : "");
    } else if (s.scanner == "held" || s.scanner == "recording") {
        const JsonValue* h = v.get("hold");
        long long hw = window, left = -1;
        if (h && h->is_object()) {
            if (auto x = num(*h, "window")) hw = rounded(x->n);
            if (auto x = num(*h, "left_s")) left = rounded(x->n);
        }
        why = std::string(s.scanner == "held" ? "held" : "recording") + " on window " + std::to_string(hw) +
              (left >= 0 ? ", " + std::to_string(left) + " s left" : "");
    } else {
        why = "the scanner says " + state;
    }
    w.field("available", true).field("state", state).field("label", label).field("why", why);
}

// A radio's state from its own row of the controller's status (row null: the
// controller has not reported it).
void write_radio_state(JsonWriter& w, AleHost& core, const ControllerRadio* r, const ControllerStatus& cs) {
    GaleKey* gk = core.gale_key();
    if (!gk) {
        w.field("available", false).field("why", "no station controller is set up for this station (controller-socket)");
        return;
    }
    if (!r || !cs.last_ok) {
        std::string lwhy, last = gk->last_state(&lwhy);
        std::string why = last.empty() || !cs.answered
                              ? "the station controller hasn't reported the radio yet"
                              : "the station controller hasn't reported the radio (" + printable(last) +
                                    (lwhy.empty() ? "" : ": " + no_frequency(printable(lwhy))) + ")";
        w.field("available", false).field("why", why);
        return;
    }
    if (r->channel.empty()) {
        w.field("available", false)
            .field("why", "the station controller reports no channel for this radio yet" +
                              (r->why.empty() ? std::string() : ": " + no_frequency(printable(r->why))));
        return;
    }
    std::string label = printable(r->channel);
    w.field("available", true).field("state", radio_state(r->source)).field("label", label);
    if (!r->service.empty()) w.field("service", printable(r->service));
    std::string why;
    if (r->source == "schedule") why = "on the scheduled net channel";
    else if (r->source == "park") why = "holding its park channel";
    else if (r->source == "claim") why = "on the channel a claim asked for";
    else why = "where the station controller put it";
    w.field("why", why);
    if (!r->since.empty()) w.field("since", printable(r->since));
}

// Why a row has no mode, as far as the row lets the core tell
// (station-controller.md: radioMode is null for a row with no CAT, a CAT radio
// before its first tune, and one whose CAT stopped after CAT-DESYNC).
std::string mode_why(const ControllerRadio& r) {
    if (!r.mode_key) return "the station controller's status does not report a mode";
    if (r.no_cat) return "no mode is read: the station controller has no CAT on this radio, its driver runs it";
    if (r.why.find("CAT-DESYNC") != std::string::npos)
        return "no mode: CAT stopped after CAT-DESYNC, until the station controller restarts and tunes it";
    if (r.driver_key && r.channel.empty()) return "no mode yet: the station controller has not tuned this radio yet";
    return "no mode: the station controller has not tuned this radio yet, or its CAT stopped (CAT-DESYNC)";
}

// One row per row of the controller's status.radios (Network management):
// what it reports, nothing decided here. No row assumes a single radio.
void write_radios(JsonWriter& w, AleHost& core) {
    GaleKey* gk = core.gale_key();
    ControllerStatus cs;
    if (gk) cs = gk->controller_status();
    w.begin_array("radios");
    const RadioTable table = radio_table();
    const std::string scanner = scanner_radio(core, cs.radios, table);
    for (auto& r : cs.radios) {
        const std::string name = printable(r.radio);
        // role (one release) says only whether it transmits; roles what it
        // does, by the radio table's transmit and receive columns.
        w.begin_object().field("radio", name).field("role", r.transmit ? "transmit" : "receive");
        const TableRadio* tr = table_row(table, name);
        w.begin_array("roles");
        if (tr) {
            if (tr->transmit) w.field("", "transmit");
            if (tr->receive) w.field("", "receive");
        } else {
            w.field("", r.transmit ? "transmit" : "receive");
        }
        w.end_array().field("roles_from", tr ? "radio table" : "status");
        if (!tr)
            w.field("roles_why",
                    (table.read ? "the radio table has no row " + name : table.why) +
                        ": the station controller's status says only whether the radio transmits");
        w.field("transmit", r.transmit);
        // The radio table's columns where it has the row; the status's driver otherwise.
        if (tr) w.field("receive", tr->receive);
        else w.field_null("receive");
        text_or_null(w, "ptt", tr ? tr->ptt : "");
        w.field("scans", !scanner.empty() && name == scanner);
        text_or_null(w, "driver", tr && !tr->driver.empty() ? tr->driver : r.driver);
        text_or_null(w, "channel", r.channel);
        text_or_null(w, "service", r.service);
        text_or_null(w, "state", r.source.empty() ? "" : radio_state(r.source));
        text_or_null(w, "since", r.since);
        if (r.has_mode) {
            w.field("mode", printable(r.mode));
        } else {
            w.field_null("mode").field("mode_why", mode_why(r));
        }
        if (r.has_claim) {
            w.begin_object("claim");
            text_or_null(w, "claim", r.claim);
            text_or_null(w, "owner", r.claim_owner);
            text_or_null(w, "service", r.claim_service);
            text_or_null(w, "kind", r.claim_kind);
            if (r.has_claim_priority) w.field("priority", rounded(r.claim_priority));
            else w.field_null("priority");
            text_or_null(w, "since", r.claim_since);
            w.field("keyed", r.claim_keyed).end_object();
        } else {
            w.field_null("claim");
        }
        w.field("keyed", r.keyed).field("why", printable(r.why)).field("age_s", rounded(cs.age_s));
        w.end_object();
    }
    w.end_array();
    if (cs.answered) {
        w.field("status_at", rounded(cs.at_unix)).field("status_age_s", rounded(cs.age_s));
    } else {
        w.field_null("status_at").field_null("status_age_s");
    }
    w.field("status_ok", cs.last_ok);
    if (!gk) {
        w.field("radios_why", "no station controller is set up for this station (controller-socket)");
    } else if (!cs.answered) {
        w.field("radios_why", cs.why.empty() ? std::string("the station controller hasn't answered yet")
                                             : "the station controller hasn't reported its radios: " +
                                                   no_frequency(printable(cs.why)));
    } else if (!cs.last_ok && !cs.why.empty()) {
        w.field("radios_why", "the last status read gave nothing: " + no_frequency(printable(cs.why)));
    }
}

std::string receivers_status(AleHost& core) {
    Paths p = paths();
    JsonWriter w;
    w.begin_object().field("ok", true);
    write_radios(w, core);
    // One row per radio that receives, keyed by the radio's name; receiver
    // (one release) is the stream head its recordings carry, else its name.
    GaleKey* gk = core.gale_key();
    ControllerStatus cs;
    if (gk) cs = gk->controller_status();
    const RadioTable table = radio_table();
    const StreamHeads sh = stream_heads(core, p, radio_names(core, table));
    const std::string scanner = scanner_radio(core, cs.radios, table);
    auto row = [&](const std::string& name, const ControllerRadio* r) {
        auto it = sh.heads.find(name);
        const std::vector<std::string> none;
        const std::vector<std::string>& heads = it == sh.heads.end() ? none : it->second;
        w.begin_object().field("radio", name).field("receiver", heads.empty() ? name : heads[0]);
        w.begin_array("streams");
        for (auto& h : heads) w.field("", h);
        w.end_array();
        if (!scanner.empty() && name == scanner) write_scanner_state(w, core);
        else write_radio_state(w, core, r, cs);
        w.end_object();
    };
    w.begin_array("receivers");
    bool any = false;
    if (!cs.radios.empty()) {
        for (auto& r : cs.radios) {
            const std::string name = printable(r.radio);
            const TableRadio* tr = table_row(table, name);
            if (tr && !tr->receive) continue;
            row(name, &r);
            any = true;
        }
    } else {
        for (auto& r : table.radios) {
            if (!r.receive) continue;
            row(r.radio, nullptr);
            any = true;
        }
    }
    w.end_array();
    if (!any) {
        std::string why = !gk ? "no station controller is set up for this station (controller-socket)"
                          : !cs.answered ? "the station controller hasn't reported its radios yet"
                                         : "the station controller reports no radio that receives";
        if (cs.radios.empty() && !table.read) why += "; " + table.why;
        w.field("receivers_why", why);
    }
    write_store(w, p);
    w.end_object();
    return w.str();
}

}  // namespace

// ---- public -------------------------------------------------------------------

Paths Paths::resolved() const {
    Paths r = *this;
    std::string g = gale_dir.empty() ? "." : gale_dir;
    r.gale_dir = g;
    auto def = [&](std::string& v, const std::string& name) {
        if (v.empty()) v = join(g, name);
    };
    def(r.words, "words");
    def(r.scan_log, "ale-scan.log");
    def(r.wwv_dir, "wwv");
    def(r.gps, "gps/status.json");
    def(r.health, "health.json");
    def(r.idle_cpu, "idle-cpu.json");
    def(r.engine_status, "engine_status.json");
    def(r.lqa_db, "lqa.sqlite");
    def(r.favourites, "favourites.txt");
    def(r.own, "own_address.txt");
    if (r.terminal_dir.empty()) r.terminal_dir = g;
    def(r.scan_plan, "plans/scan.plan");
    def(r.radio, "radio.json");
    def(r.captures, "captures");
    def(r.modem_rx, "modem-rx");
    return r;
}

Paths paths_from_settings() {
    Paths p;
    auto v = [](const char* key) { return settings::value(key); };
    p.gale_dir = v("gale-dir");
    p.words = v("words");
    p.scan_log = v("scan-log");
    p.wwv_dir = v("wwv-dir");
    p.gps = v("gps-status");
    p.health = v("health-file");
    p.idle_cpu = v("idle-cpu-file");
    p.engine_status = v("engine-status");
    p.lqa_db = v("lqa-db");
    p.favourites = v("favourites");
    p.own = v("own-address");
    p.scan_plan = v("scan-plan");
    p.radio = v("radio-file");
    p.captures = v("captures");
    p.captures_fallback = v("captures-fallback");
    p.store_root = v("store-root");
    p.terminal_dir = v("terminal-dir");
    p.modem_rx = v("modem-rx");
    p.modem_rx_fallback = v("modem-rx-fallback");
    p.radio_table = v("radio-table");
    p.outbox = v("outbox");
    // Any number, separated by commas (as the command line takes them).
    std::istringstream rr(v("radio-recordings"));
    for (std::string one; std::getline(rr, one, ',');)
        if (!one.empty()) p.radio_recordings.push_back(one);
    if (p.radio_table.empty()) p.radio_table = "/etc/greybeard-ale/radios.json";  // the station controller's own default
    return p;
}

void set_paths(const Paths& p) {
    std::lock_guard<std::mutex> g(g_mu);
    g_paths = p;
}

Paths paths() {
    std::lock_guard<std::mutex> g(g_mu);
    return g_paths.resolved();
}

const char* const kLegacyRecordingsDir = "rx897";

RadioTable radio_table() {
    RadioTable t;
    const Paths p = paths();
    if (p.radio_table.empty()) {
        t.why = "no radio table is set (radio-table)";
        return t;
    }
    JsonValue v;
    double mt = 0;
    std::string why;
    const JsonValue* rows = nullptr;
    if (!read_json_file(p.radio_table, &v, &mt, &why)) {
        t.why = "the radio table at " + p.radio_table + ": " + why;
        return t;
    }
    if (!(rows = v.get("radios")) || !rows->is_array()) {
        t.why = "the radio table at " + p.radio_table + " has no radios list";
        return t;
    }
    for (auto& r : rows->arr) {
        if (!r.is_object() || str(r, "radio").empty()) continue;
        TableRadio x;
        x.radio = printable(str(r, "radio"));
        x.driver = printable(str(r, "driver"));
        x.ptt = printable(str(r, "ptt"));
        x.transmit = is_true(r, "transmit");
        // `receive` as the row says it; a row that leaves it out receives
        // unless its hfChannelType says it can't (simplex, duplex and listen
        // all receive).
        if (const JsonValue* rv = r.get("receive"); rv && rv->type == JsonValue::Type::Bool) {
            x.receive = rv->b;
        } else {
            const std::string ct = str(r, "hfChannelType");
            x.receive = ct == "simplex" || ct == "duplex" || ct == "listen";
        }
        if (const JsonValue* rd = r.get("recordings_dir"); rd && rd->type != JsonValue::Type::Null) {
            x.recordings_dir_set = true;
            if (rd->type == JsonValue::Type::String && recordings_dir_name(rd->s)) x.recordings_dir = rd->s;
        } else {
            x.recordings_dir = kLegacyRecordingsDir;
        }
        t.radios.push_back(x);
    }
    t.read = true;
    return t;
}

Fitted scanner_fitted(AleHost& core) {
    Fitted f;
    if (LinkMonitor* lm = core.link_monitor(); lm && lm->state().no_scanner) {
        f.fitted = false;
        f.why = kNoScannerFitted;
    }
    return f;
}

Fitted clock_fitted(AleHost& core) {
    Fitted f;
    if (scanner_fitted(core).fitted) return f;
    const Paths p = paths();
    std::error_code ec;
    if (fs::exists(join(p.wwv_dir, "clock.json"), ec) || fs::exists(p.gps, ec)) return f;
    f.fitted = false;
    f.why = "no clock source is fitted: no scanner hears WWV and no GPS is read";
    return f;
}

Fitted gale_key_fitted(AleHost& core) {
    Fitted f;
    if (!core.gale_key()) {
        f.fitted = false;
        f.why = "no gale-key: no station controller is set up for this station";
        return f;
    }
    const RadioTable t = radio_table();
    if (!t.read) return f;  // not known: as before
    for (auto& r : t.radios)
        if (r.ptt == "gale-key") return f;
    f.fitted = false;
    f.why = "no gale-key: the station controller keys this station's radios";
    return f;
}

bool parse_word(const std::string& line, Word* w) {
    JsonValue v;
    if (!parse_json(line, v) || !v.is_object()) return false;
    const JsonValue *u = num(v, "unix"), *k = num(v, "khz"), *s = num(v, "sinad");
    const JsonValue *t = v.get("type"), *c = v.get("chars"), *word = v.get("word");
    if (!u || !k || !s || !t || t->type != JsonValue::Type::String || !c || c->type != JsonValue::Type::String) return false;
    if (!word || word->type != JsonValue::Type::String || word->s.empty()) return false;
    std::string hx = word->s;
    if (hx.size() > 2 && hx[0] == '0' && (hx[1] == 'x' || hx[1] == 'X')) hx = hx.substr(2);
    if (hx.empty()) return false;
    for (char ch : hx)
        if (!std::isxdigit(static_cast<unsigned char>(ch))) return false;
    w->unix = u->n;
    w->khz = k->n;
    w->sinad = s->n;
    const JsonValue* score = num(v, "signal_sinad_score");
    w->signal_sinad_score = kUnknownSignalSinad;
    if (score && score->n >= 0 && score->n < kUnknownSignalSinad &&
        std::floor(score->n) == score->n && is_true(v, "signal_sinad_valid"))
        w->signal_sinad_score = static_cast<int>(score->n);
    w->type = t->s;
    w->chars = c->s;
    w->engine = str(v, "engine");
    // The word's service: `service`, else `world` for one release. A value that
    // is no service's name is none.
    w->service = str(v, "service");
    if (w->service.empty()) w->service = str(v, "world");
    if (!valid_service_name(w->service)) w->service.clear();
    // The channel-table label of the channel the radio was on (gale-rx); a row
    // without one is named by its dial through the scan plan.
    w->label = str(v, "label");
    w->gap = is_true(v, "gap");
    const JsonValue* win = num(v, "window");
    w->window = win ? static_cast<int>(win->n) : 0;
    return true;
}

namespace {

bool is_ascii64(const std::string& c) {
    for (unsigned char ch : c)
        if (ch < 0x20 || ch > 0x5F) return false;
    return true;
}

std::string clean_amd(const std::string& m) {
    std::string o;
    for (char c : m)
        if (c != '@') o += c;
    while (!o.empty() && o.back() == ' ') o.pop_back();
    return o;
}

// lqa_db.py AddressScan, MessageScan (AMD texts only) and classify().
void analyse(Transmission& t, const std::vector<Word>& ws) {
    static const std::set<std::string> addr_types = {"TO", "TIS", "TWAS", "FROM", "THRU"}, ext = {"DATA", "REP"};
    // Addresses.
    std::optional<std::pair<std::string, std::string>> cur, prev;
    auto close = [&](const std::pair<std::string, std::string>& g) {
        std::string a = g.second;
        while (!a.empty() && a.back() == '@') a.pop_back();
        a.erase(std::remove(a.begin(), a.end(), '@'), a.end());
        if (!a.empty() && (t.groups.empty() || t.groups.back() != std::make_pair(g.first, a))) t.groups.emplace_back(g.first, a);
    };
    for (auto& w : ws) {
        std::pair<std::string, std::string> tc{w.type, w.chars};
        if (ext.count(w.type) && prev == tc) continue;
        prev = tc;
        if (addr_types.count(w.type)) {
            if (cur) close(*cur);
            cur = tc;
        } else if (ext.count(w.type) && cur) {
            cur->second += w.chars;
        } else {
            if (cur) close(*cur);
            cur.reset();
        }
    }
    if (cur) close(*cur);
    // AMD texts.
    std::optional<std::string> m;
    std::set<std::string> seen;
    auto close_m = [&](const std::string& x) {
        std::string c = clean_amd(x);
        if (!c.empty() && seen.insert(c).second) t.amd.push_back(c);
    };
    for (auto& w : ws) {
        if (w.type == "CMD") {
            if (m) close_m(*m);
            m.reset();
            if (w.chars.size() == 3 && is_ascii64(w.chars)) m = w.chars;
        } else if (ext.count(w.type) && m) {
            *m += w.chars;
        } else {
            if (m) close_m(*m);
            m.reset();
        }
    }
    if (m) close_m(*m);
    // classify().
    for (auto it = t.groups.rbegin(); it != t.groups.rend(); ++it)
        if (it->first == "TIS" || it->first == "TWAS" || it->first == "FROM") {
            t.caller = it->second;
            break;
        }
    std::set<std::string> called;
    bool twas = false;
    for (auto& g : t.groups) {
        if (g.first == "TO") called.insert(g.second);
        if (g.first == "TWAS") twas = true;
    }
    for (auto& a : called) {
        bool prefix = false;
        for (auto& b : called)
            if (b != a && b.rfind(a, 0) == 0) prefix = true;
        if (!prefix) t.called.push_back(a);
    }
    if (!t.caller.empty() && t.called.empty()) t.kind = "sounding";
    else if (!t.called.empty() && !t.caller.empty()) t.kind = "call";
    else if (!t.called.empty()) t.kind = "call-partial";
    else t.kind = "unknown";
    if (twas && !t.called.empty()) t.kind = "call-end";
}

}  // namespace

std::vector<Transmission> group_words(const std::vector<Word>& words) {
    std::vector<Transmission> out;
    std::map<long long, std::vector<Word>> open;  // by channel (Hz)
    auto close = [&](long long k) {
        auto it = open.find(k);
        if (it == open.end() || it->second.empty()) return;
        auto& ws = it->second;
        Transmission t;
        t.khz = ws.front().khz;
        t.start = ws.front().unix;
        t.end = ws.back().unix;
        t.words = static_cast<int>(ws.size());
        for (auto& w : ws) {
            t.sinad_sum += w.sinad;
            if (w.signal_sinad_valid()) t.signal_sinad_score = w.signal_sinad_score;
            keep_best_score(t.best_signal_sinad_score, w.signal_sinad_score);
            t.gaps += w.gap;
            if (t.service.empty()) t.service = w.service;
            if (t.label.empty()) t.label = w.label;
        }
        analyse(t, ws);
        out.push_back(std::move(t));
        open.erase(it);
    };
    for (auto& w : words) {
        long long k = std::llround(w.khz * 1000);
        auto it = open.find(k);
        if (it != open.end() && !it->second.empty() && w.unix - it->second.back().unix > kGapS) close(k);
        open[k].push_back(w);
    }
    std::vector<long long> ks;
    for (auto& [k, v] : open) ks.push_back(k);
    for (auto k : ks) close(k);
    std::stable_sort(out.begin(), out.end(), [](const Transmission& a, const Transmission& b) { return a.start < b.start; });
    return out;
}

std::vector<Transmission> merge_duplicates(const std::vector<Transmission>& txs) {
    std::vector<Transmission> out;
    for (auto& t : txs) {
        Transmission* same = nullptr;
        if (!t.caller.empty())
            for (auto& k : out)
                if (k.caller == t.caller && std::llround(k.khz * 1000) == std::llround(t.khz * 1000) &&
                    t.start <= k.end + kGapS && k.start <= t.end + kGapS) {
                    same = &k;
                    break;
                }
        if (!same) {
            out.push_back(t);
            continue;
        }
        Transmission& k = *same;
        k.start = std::min(k.start, t.start);
        k.end = std::max(k.end, t.end);
        for (auto& c : t.called)
            if (std::find(k.called.begin(), k.called.end(), c) == k.called.end()) k.called.push_back(c);
        if (k.kind == "call-partial" && t.kind == "call") k.kind = t.kind;
        if (k.service.empty()) k.service = t.service;
        if (k.label.empty()) k.label = t.label;
        if (t.signal_sinad_score != kUnknownSignalSinad &&
            (k.signal_sinad_score == kUnknownSignalSinad || t.words > k.words))
            k.signal_sinad_score = t.signal_sinad_score;
        keep_best_score(k.best_signal_sinad_score, t.best_signal_sinad_score);
        if (t.words > k.words) {  // the fuller report's counts
            k.words = t.words;
            k.sinad_sum = t.sinad_sum;
            k.gaps = t.gaps;
        }
    }
    return out;
}

std::string newest_words_file(const std::string& prefix) {
    std::error_code ec;
    if (fs::is_regular_file(prefix, ec)) return prefix;
    fs::path pp(prefix);
    fs::path dir = pp.has_parent_path() ? pp.parent_path() : fs::path(".");
    std::string stem = pp.filename().string() + "-";
    std::string best;
    if (fs::is_directory(dir, ec))
        for (auto& e : fs::directory_iterator(dir, ec)) {
            std::string n = e.path().filename().string();
            if (n.rfind(stem, 0) == 0 && n.size() > stem.size() + 6 && n.compare(n.size() - 6, 6, ".jsonl") == 0 &&
                e.is_regular_file(ec) && n > best)
                best = n;
        }
    if (!best.empty()) return (dir / best).string();
    if (fs::is_regular_file(prefix + ".jsonl", ec)) return prefix + ".jsonl";
    return "";
}

ScanLog read_scan_log(const std::string& path, size_t backlog) {
    ScanLog s;
    std::string text;
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        s.why = "no scanner log at " + path;
        return s;
    }
    if (!read_tail(path, backlog, &text, &s.mtime)) {
        s.why = "can't read " + path;
        return s;
    }
    s.available = true;
    std::istringstream in(text);
    std::string line;
    const std::string say = "[ale_scan_gangleri] ";
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind(say, 0) == 0 && line.size() > say.size() + 21 && line[say.size() + 19] == 'Z' &&
            line[say.size() + 20] == ' ') {
            std::tm tm{};
            if (strptime(line.substr(say.size(), 20).c_str(), "%Y-%m-%dT%H:%M:%SZ", &tm)) {
                long long t = static_cast<long long>(timegm(&tm));
                std::string msg = line.substr(say.size() + 21);
                if (msg.rfind("starting ale-scan", 0) == 0 || msg.rfind("schedule mode", 0) == 0) {
                    s.since = t;
                    s.stopped = 0;
                    s.overloads = s.restarts = 0;
                    s.link.clear();
                    s.last_visit.clear();
                } else if (msg.rfind("stopped", 0) == 0) {
                    s.stopped = t;
                }
                continue;
            }
        }
        if (line.find("ale-scan: decoding on engine") != std::string::npos) s.link = "up";
        else if (line.find("; decoding here") != std::string::npos ||
                 line.find("WWV block: engine link lost") != std::string::npos)
            s.link = "down";
        else if (line.find("ADC overload DETECTED") != std::string::npos) ++s.overloads;
        else if (line.find("rsp2 timeline restart") != std::string::npos) ++s.restarts;
        else {
            // ", (engine|local), peak -?[0-9.]+ dBFS" at the end of the line.
            const std::string tail = " dBFS";
            if (line.size() > tail.size() && line.compare(line.size() - tail.size(), tail.size(), tail) == 0) {
                for (const char* kind : {"engine", "local"}) {
                    std::string pre = std::string(", ") + kind + ", peak ";
                    size_t at = line.rfind(pre);
                    if (at == std::string::npos) continue;
                    std::string v = line.substr(at + pre.size(), line.size() - tail.size() - at - pre.size());
                    if (!v.empty() && v[0] == '-') v = v.substr(1);
                    bool ok = !v.empty() && v.find_first_not_of("0123456789.") == std::string::npos;
                    if (ok) s.last_visit = kind;
                }
            }
        }
    }
    return s;
}

ChannelNames::ChannelNames(AleHost& core) : core_(core) {
    Paths p = paths();
    std::ifstream f(p.scan_plan);
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream s(line);
        std::string key;
        s >> key;
        if (key == "record" || key == "voice") {
            std::string tok;
            while (s >> tok) {
                size_t c = tok.find(':');
                if (c == std::string::npos || c + 1 >= tok.size()) continue;
                int64_t hz = std::atoll(tok.substr(0, c).c_str());
                if (hz > 0) labels_[hz] = printable(tok.substr(c + 1));
            }
        } else if (key == "chan") {
            // chan DIAL_HZ LABEL SERVICE [plus] [auto] (greybeard-ale docs/station-controller.md)
            double hz = 0;
            std::string label, svc;
            s >> hz >> label >> svc;
            int64_t h = std::llround(hz);
            if (h <= 0) continue;
            if (!label.empty() && label != "-" && !labels_.count(h)) labels_[h] = printable(label);
            if (valid_service_name(svc)) services_[h] = svc;
        } else if (key == "window") {
            double center = 0, d;
            s >> center;
            std::vector<int64_t> dials;
            while (s >> d) dials.push_back(std::llround(d));
            windows_.push_back(dials);
        }
    }
}

std::string ChannelNames::name(double khz) const { return name_hz(std::llround(khz * 1000)); }

std::string ChannelNames::name_hz(int64_t hz) const {
    // The core's plan holds no dial (labels only): a dial a scanner's file
    // gives is named by that scanner's own plan, never by the core's.
    for (auto& [h, l] : labels_)
        if (std::llabs(h - hz) <= 1) return l;
    for (size_t w = 0; w < windows_.size(); ++w)
        for (size_t c = 0; c < windows_[w].size(); ++c)
            if (std::llabs(windows_[w][c] - hz) <= 1) return "W" + std::to_string(w + 1) + "C" + std::to_string(c + 1);
    return "unlisted";
}

std::string ChannelNames::service(double khz) const {
    int64_t hz = std::llround(khz * 1000);
    for (auto& [h, w] : services_)
        if (std::llabs(h - hz) <= 1) return w;
    // Else the core's plan channel with the scanner plan's label for that dial.
    if (ChannelPlan* plan = core_.channel_plan())
        for (auto& [h, l] : labels_)
            if (std::llabs(h - hz) <= 1)
                if (auto c = plan->by_label(l)) return c->world;
    return "";
}

namespace {

// The channels of a status reply, the same from either scanner (ask 38):
// "channels" the names, "channel_labels" the labels, "channel_count" how many.
// An older scanner's channels_khz goes; a newer one's channel_labels stays.
void same_channels(JsonValue& v, const ChannelNames& names) {
    if (!v.is_object()) return;
    auto lab = v.obj.find("channel_labels");
    auto khz = v.obj.find("channels_khz");
    JsonValue out, labels;
    out.type = labels.type = JsonValue::Type::Array;
    auto text = [](const std::string& s) {
        JsonValue x;
        x.type = JsonValue::Type::String;
        x.s = s;
        return x;
    };
    const JsonValue* win = v.get("window");
    const long long w = win && win->type == JsonValue::Type::Number ? std::llround(win->n) : 0;
    if (lab != v.obj.end() && lab->second.is_array()) {
        for (size_t i = 0; i < lab->second.arr.size(); ++i) {
            const JsonValue& l = lab->second.arr[i];
            if (l.type == JsonValue::Type::String && !l.s.empty()) {
                out.arr.push_back(text(printable(l.s)));
                labels.arr.push_back(text(printable(l.s)));
            } else {
                out.arr.push_back(text("W" + std::to_string(w) + "C" + std::to_string(i + 1)));
                labels.arr.push_back(JsonValue{});
            }
        }
    } else if (khz != v.obj.end() && khz->second.is_array()) {
        // A dial named nowhere takes its place in the running window, as a
        // channel with no label does above; "unlisted" only with no window.
        for (size_t i = 0; i < khz->second.arr.size(); ++i) {
            const JsonValue& e = khz->second.arr[i];
            std::string n = e.type == JsonValue::Type::Number ? names.name(e.n) : std::string();
            if (n == "unlisted" && w > 0) {
                out.arr.push_back(text("W" + std::to_string(w) + "C" + std::to_string(i + 1)));
                labels.arr.push_back(JsonValue{});
                continue;
            }
            JsonValue x = n.empty() ? JsonValue{} : text(n);
            out.arr.push_back(x);
            labels.arr.push_back(x);
        }
    } else {
        return;
    }
    JsonValue count;
    count.type = JsonValue::Type::Number;
    count.n = static_cast<double>(out.arr.size());
    v.obj.erase("channels_khz");
    v.obj["channels"] = out;
    v.obj["channel_labels"] = labels;
    v.obj["channel_count"] = count;
}

}  // namespace

std::string name_channels(const std::string& reply_json, const ChannelNames& names) {
    JsonValue v;
    if (!parse_json(reply_json, v)) return "null";
    same_channels(v, names);
    std::string o;
    emit(v, names, o);
    return o;
}

// A table's data folder: "<terminal>/" is the station's directory on the
// store, any other relative path is under GALE-DIR.
static fs::path data_folder(const Paths& p, std::string place) {
    static const std::string head = "<terminal>/";
    fs::path base = p.gale_dir;
    if (place.rfind(head, 0) == 0 || place == "<terminal>") {
        base = p.terminal_dir.empty() ? p.gale_dir : p.terminal_dir;
        place = place == "<terminal>" ? "" : place.substr(head.size());
    }
    if (place.empty()) return base;
    fs::path f(place);
    return f.is_absolute() ? f : base / f;
}

std::string service_words(const Paths& p, const Service& sv) {
    if (auto it = p.service_words.find(sv.name); it != p.service_words.end() && !it->second.empty()) return it->second;
    // data.word_log is a folder; its day files are words-*.
    return (data_folder(p, sv.word_log) / "words").string();
}

std::string service_lqa(const Paths& p, const Service& sv) {
    // data.store is the service's folder; ale_records_station.sh keeps its LQA
    // database in lqa/ there (greybeard-ale docs/services.md, Data).
    if (sv.store.empty()) return "";
    return (data_folder(p, sv.store) / "lqa" / "lqa.sqlite").string();
}

std::string service_captures(const Paths& p, const Service& sv) {
    if (sv.captures.empty()) return "";
    return data_folder(p, sv.captures).string();
}

std::string service_captures_fallback(const Paths& p, const Service& sv) {
    if (sv.fallback.empty()) return "";
    return (data_folder(p, sv.fallback) / "captures").string();
}

std::vector<ListingFolder> listing_folders(const Services* services, const Paths& p) {
    std::vector<ListingFolder> out;
    for (auto& f : rec_folders(services, p))
        out.push_back({f.radio ? (fs::path(f.dir) / "captures").string() : f.dir, f.radio ? f.dir : f.pair, f.radio});
    return out;
}

std::vector<ListingFolder> decode_folders(const Services* services, const Paths& p) {
    std::vector<ListingFolder> out;
    for (auto& f : rec_folders(services, p, false))
        if (!f.radio) out.push_back({f.dir, f.pair, false});
    return out;
}

std::string service_own(const Paths& p, const Service& sv) {
    if (auto it = p.service_own.find(sv.name); it != p.service_own.end() && !it->second.empty()) return it->second;
    if (sv.identity_file.empty()) return "";
    fs::path f(sv.identity_file);
    return (f.is_absolute() ? f : fs::path(p.gale_dir) / f).string();
}

std::map<std::string, KnownCall> service_calls(const Services* services) {
    static std::mutex mu;
    static std::string key;
    static std::map<std::string, KnownCall> cached;
    static const Services* cached_for = nullptr;
    static std::chrono::steady_clock::time_point checked;
    if (!services) return {};
    // Asked on every frame heard and every automatic send: the files are looked
    // at again at most once a second.
    {
        std::lock_guard<std::mutex> g(mu);
        const auto now = std::chrono::steady_clock::now();
        if (cached_for == services && now - checked < std::chrono::seconds(1)) return cached;
        checked = now;
        cached_for = services;
    }
    Paths p = paths();
    auto stamp = [](const std::string& f) {
        std::error_code ec;
        if (f.empty() || !fs::exists(f, ec)) return std::string("-");
        auto t = fs::last_write_time(f, ec).time_since_epoch().count();
        return std::to_string(t) + "/" + std::to_string(fs::file_size(f, ec));
    };
    struct Src {
        std::string service, own, log;
    };
    std::vector<Src> srcs;
    std::string k;
    for (const Service* x : services->all()) {
        Src s{x->name, service_own(p, *x), newest_words_file(service_words(p, *x))};
        k += s.service + ":" + s.own + "=" + stamp(s.own) + ";" + s.log + "=" + stamp(s.log) + "|";
        srcs.push_back(s);
    }
    std::lock_guard<std::mutex> g(mu);
    if (k == key) return cached;
    auto plain = [](std::string a) {
        a.erase(std::remove(a.begin(), a.end(), '@'), a.end());
        return a;
    };
    std::map<std::string, KnownCall> out;
    std::set<std::string> clash;
    auto put = [&](const std::string& call, const std::string& svc, const std::string& why) {
        const std::string c = plain(call);
        if (c.empty()) return;
        auto it = out.find(c);
        if (it != out.end() && it->second.service != svc) clash.insert(c);
        else if (it == out.end() || why.rfind("this station", 0) == 0) out[c] = {svc, why};
    };
    for (auto& s : srcs) {
        if (!s.log.empty()) {
            Paths q = p;
            q.words = s.log;
            WordLog L = read_word_log(q);
            for (auto& t : group_words(L.words)) {
                if (!t.service.empty() && t.service != s.service) continue;
                const std::string why = "heard in the " + s.service + " service's word log";
                put(t.caller, s.service, why);
                for (auto& c : t.called) put(c, s.service, why);
            }
        }
        if (!s.own.empty()) {
            bool found = false;
            for (auto& [a, n] : load_addresses(s.own, &found)) put(a, s.service, "this station's own call in the " + s.service + " service");
        }
    }
    for (auto& c : clash) out.erase(c);
    key = k;
    cached = out;
    return out;
}

namespace {

// ---- each service's identity (ask 33) --------------------------------------
// One address per line, 1-15 of A-Z 0-9 @, written whole (temp file, rename),
// file 600 and folder 700; then the station controller (or, before the core
// moves, the scanner's own socket) is told to read it again. No address: a
// service with listen_only_without_call listens only. Never the station's own
// address file.

bool same_file(const std::string& a, const std::string& b) {
    std::error_code e1, e2;
    fs::path x = fs::weakly_canonical(a, e1), y = fs::weakly_canonical(b, e2);
    return !e1 && !e2 && x == y;
}

// The service identity_get/identity_set work on: the request's, else (one
// release) the one service whose table names an identity file.
const Service* identity_service(AleHost& core, std::map<std::string, std::string>& req, std::string* err) {
    const Services* all = core.services();
    const std::string name = req["service"];
    Paths p = paths();
    if (name.empty()) {
        const Service* only = nullptr;
        int n = 0;
        if (all)
            for (const Service* x : all->all())
                if (!service_own(p, *x).empty()) only = x, ++n;
        if (n == 1) return only;
        *err = "identity_set: name the service";
        return nullptr;
    }
    const Service* sv = all ? all->find(name) : nullptr;
    if (!sv) {
        *err = "refused: " + no_table(name);
        return nullptr;
    }
    if (service_own(p, *sv).empty()) {
        *err = "the " + name + " service keys without a call of its own: its calls are the station's own address";
        return nullptr;
    }
    return sv;
}

void write_identity(JsonWriter& w, AleHost& core, const Service& sv) {
    Paths p = paths();
    const std::string file = service_own(p, sv);
    bool found = false;
    auto own = load_addresses(file, &found);
    std::error_code ec;
    const bool there = fs::exists(file, ec);
    svc_fields(w, sv.name);
    w.field("file_found", found).begin_array("addresses");
    for (auto& [a, n] : own) w.field("", a);
    w.end_array().field("listen_only", core.services() && core.services()->listen_only(sv, p.gale_dir));
    if (there && !found) w.field("own_error", "can't read the identity file");
    else w.field_null("own_error");
}

std::string identity_get(AleHost& core, std::map<std::string, std::string>& req) {
    std::string err;
    JsonWriter w;
    w.begin_object().field("ok", true);
    if (!req["service"].empty()) {
        const Service* sv = identity_service(core, req, &err);
        if (!sv) return error_reply(err);
        write_identity(w, core, *sv);
        w.end_object();
        return w.str();
    }
    Paths p = paths();
    std::vector<const Service*> with;
    if (const Services* all = core.services())
        for (const Service* x : all->all())
            if (!service_own(p, *x).empty()) with.push_back(x);
    w.begin_array("identities");
    for (const Service* x : with) {
        w.begin_object();
        write_identity(w, core, *x);
        w.end_object();
    }
    w.end_array();
    if (with.empty() && core.identity_from_station_file()) {
        // No service tables: the identity is the station file's call and the
        // own-address file (own-address).
        bool found = false;
        auto own = load_addresses(p.own, &found);
        w.field("station", core.station()).field("file_found", found).begin_array("addresses");
        for (auto& [a, n] : own) w.field("", a);
        w.end_array();
    }
    if (with.size() == 1) write_identity(w, core, *with.front());  // one release: the old top-level fields
    w.end_object();
    return w.str();
}

// The addresses given to identity_set, checked: "" with *got, or the error.
std::string identity_parse(std::map<std::string, std::string>& req, std::vector<std::string>* got_out) {
    if (!req.count("addresses")) return "addresses: the calls this station answers to in the service, "
                                        "separated by spaces or commas (empty: none)";
    std::vector<std::string> got;
    std::set<std::string> seen;
    std::string text = req["addresses"], tok;
    auto take = [&]() -> std::string {
        if (tok.empty()) return "";
        std::string a = tok;
        tok.clear();
        for (auto& c : a) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        bool ok = a.size() <= 15;
        for (char c : a)
            if (!std::isupper(static_cast<unsigned char>(c)) && !std::isdigit(static_cast<unsigned char>(c)) && c != '@')
                ok = false;
        if (!ok) return "\"" + printable(a) + "\" isn't an address: 1 to 15 of A-Z, 0-9 and @";
        if (seen.insert(a).second) got.push_back(a);
        return "";
    };
    for (char c : text) {
        if (c == ' ' || c == ',' || c == '\n' || c == '\r' || c == '\t' || c == ';') {
            std::string e = take();
            if (!e.empty()) return e;
        } else {
            tok += c;
        }
    }
    if (std::string e = take(); !e.empty()) return e;
    if (got.size() > 32) return "at most 32 addresses";
    *got_out = got;
    return "";
}

std::string identity_set(AleHost& core, std::map<std::string, std::string>& req) {
    std::vector<std::string> got;
    if (std::string e = identity_parse(req, &got); !e.empty()) return error_reply(e);
    std::string why;
    const Service* sv = identity_service(core, req, &why);
    if (!sv) return error_reply(why);
    Paths p = paths();
    const std::string own_file = service_own(p, *sv);
    if (same_file(own_file, p.own))
        return error_reply("the " + sv->name + " service's identity file is the station's own-address file: each "
                           "service keeps its own (--" + sv->name + "-own-address)");
    fs::path file(own_file), dir = file.parent_path();
    std::error_code ec;
    if (!dir.empty()) {
        fs::create_directories(dir, ec);
        if (ec) return error_reply("can't make " + dir.string() + ": " + ec.message());
        ::chmod(dir.c_str(), 0700);
    }
    std::string tmp = file.string() + ".new";
    {
        int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0) return error_reply("can't write " + tmp);
        std::string body = "# The " + sv->name + " service's own calls, one per line (written by the station's settings).\n";
        for (auto& a : got) body += a + "\n";
        bool ok = ::write(fd, body.data(), body.size()) == static_cast<ssize_t>(body.size());
        ok = ::fsync(fd) == 0 && ok;
        ::close(fd);
        ::chmod(tmp.c_str(), 0600);
        if (!ok) {
            fs::remove(tmp, ec);
            return error_reply("can't write " + tmp);
        }
    }
    fs::rename(tmp, file, ec);
    if (ec) return error_reply("can't write " + file.string() + ": " + ec.message());
    JsonWriter w;
    w.begin_object().field("ok", true);
    svc_fields(w, sv->name);
    w.begin_array("addresses");
    for (auto& a : got) w.field("", a);
    w.end_array().field("listen_only", core.services()->listen_only(*sv, p.gale_dir));
    // The scanner reads it again now, or at its next start: through the station
    // controller (scan_identity), else the scanner's own socket (reload-identity).
    LinkMonitor* lm = core.link_monitor();
    std::string reply, err;
    JsonValue v;
    const bool via = lm && lm->via_controller();
    std::string ask = "reload-identity";
    if (via) {
        JsonWriter q;
        q.begin_object().field("cmd", "scan_identity").field("service", sv->name).end_object();
        ask = q.str();
    }
    if (lm && unix_request(lm->state().socket, ask, 3000, &reply, &err) && parse_json(reply, v) &&
        v.is_object()) {
        const JsonValue* ok = v.get("ok");
        bool took = ok && ok->type == JsonValue::Type::Bool && ok->b;
        w.field("scanner_reloaded", took);
        if (took) {
            w.begin_array("scanner_own");
            if (const JsonValue* o = v.get("own"); o && o->is_array())
                for (auto& e : o->arr)
                    if (e.type == JsonValue::Type::String) w.field("", printable(e.s));
            w.end_array();
            const JsonValue* oe = v.get("own_error");
            if (oe && oe->type == JsonValue::Type::String) w.field("scanner_own_error", printable(oe->s));
            else w.field_null("scanner_own_error");
        } else {
            w.field("note", "saved; the scanner refused the reload (" +
                                printable(str(v, via ? "reason" : "error")) + "), so it reads the file at its next start");
        }
        lm->poll_once();
    } else {
        w.field("scanner_reloaded", false)
            .field("note", lm ? "saved; the scanner didn't answer, so it reads the file at its next start"
                              : "saved; no scanner socket is set, so the scanner reads the file at its next start");
    }
    w.end_object();
    return w.str();
}

}  // namespace

std::string identity_check(AleHost& core, std::map<std::string, std::string>& req) {
    std::vector<std::string> got;
    if (std::string e = identity_parse(req, &got); !e.empty()) return error_reply(e);
    std::string why;
    const Service* sv = identity_service(core, req, &why);
    if (!sv) return error_reply(why);
    JsonWriter w;
    w.begin_object().field("ok", true);
    svc_fields(w, sv->name);
    w.begin_array("addresses");
    for (auto& a : got) w.field("", a);
    w.end_array()
        .field("listen_only", got.empty() && sv->listen_only_without_call)
        .field("written", false)
        .field("scanner_reloaded", false)
        .field("note", "practice: these addresses are checked only. The identity file belongs to the whole "
                       "box, not the practice station, so training never changes it; turn training off to set them")
        .end_object();
    return w.str();
}

std::optional<std::string> handle(AleHost& core, const std::string& cmd, std::map<std::string, std::string>& req) {
    if (cmd == "scanner_status") return scanner_status(core);
    if (cmd == "identity_get") return identity_get(core, req);
    if (cmd == "identity_set") return identity_set(core, req);
    LinkMonitor* lm = core.link_monitor();
    const bool via = lm && lm->via_controller();
    // Through the station controller: scan_* orders, one JSON object each.
    auto order = [&](JsonWriter& q) {
        q.end_object();
        return scanner_order(core, q.str());
    };
    if (cmd == "scanner_release") {
        if (!via) return scanner_order(core, "release");
        JsonWriter q;
        q.begin_object().field("cmd", "scan_release");
        return order(q);
    }
    if (cmd == "scanner_hold") {
        double win = 0;
        if (!plain_decimal(req["window"], &win) || win < 1 || win != std::floor(win) || win > 999999)
            return error_reply("window: the plan window to hold, a whole number from 1 (scanner_status windows)");
        std::string line = "hold " + num_text(win);
        double secs = 0;
        if (req.count("seconds") && !req["seconds"].empty()) {
            if (!plain_decimal(req["seconds"], &secs) || secs <= 0 || secs > 900)
                return error_reply("seconds: above 0 and at most 900 (every hold ends; without it, 600)");
            line += " " + req["seconds"];
        }
        if (!via) return scanner_order(core, line);
        // The window by the plan the receiver runs now, so a hold aimed at a
        // window of a plan since changed is refused by the controller.
        JsonWriter q;
        q.begin_object()
            .field("cmd", "scan_hold")
            .field("plan", lm->state().plan)
            .field("window", static_cast<long long>(win));
        if (secs > 0) q.raw("seconds", num_text(secs));
        return order(q);
    }
    if (cmd == "scanner_record") {
        std::string ch = req["channel"];
        double s = 0;
        if (!plain_decimal(req["seconds"], &s) || s <= 0 || s > 900)
            return error_reply("seconds: above 0 and at most 900");
        if (ch.empty()) return error_reply("channel: the channel to record, by its name");
        if (via) {
            // By label and service: the controller finds the receiver and the window.
            std::string svc = req["service"];
            ChannelPlan* plan = core.channel_plan();
            auto c = plan ? plan->get(ch) : std::nullopt;
            if (svc.empty() && c) svc = c->world;
            if (svc.empty()) return error_reply("service: name the channel's service (no channel " + printable(ch) + " in the channel plan)");
            if (!valid_channel_label(ch) && !valid_designator(ch)) return error_reply("channel: no channel named " + printable(ch));
            JsonWriter q;
            q.begin_object().field("cmd", "scan_record").field("channel", c ? c->name : ch).field("service", svc).raw(
                "seconds", num_text(s));
            return order(q);
        }
        // The scanner takes its own label, or a dial in kHz. A designator in
        // the station's channel plan, or a "W<w>C<c>" place, is looked up here
        // and goes to the local socket as kHz only; any other name goes to the
        // scanner as its own label.
        Paths p = paths();
        std::string target;
        // A designator in the station's channel plan, or a "W<w>C<c>" place:
        // the kHz go to the local socket only.
        std::optional<int64_t> want;
        // A channel in the core's plan goes as its label (the scanner's own
        // name for it): the core holds no dial for it.
        if (ChannelPlan* plan = core.channel_plan())
            if (auto c = plan->get(ch)) ch = c->label.empty() ? c->name : c->label;
        if (ch.size() >= 4 && (ch[0] == 'W' || ch[0] == 'w')) {
            size_t cpos = ch.find_first_of("Cc");
            try {
                if (cpos != std::string::npos && cpos > 1) {
                    int w = std::stoi(ch.substr(1, cpos - 1)), c = std::stoi(ch.substr(cpos + 1));
                    std::ifstream f(p.scan_plan);
                    std::string line;
                    int wi = 0;
                    while (std::getline(f, line)) {
                        std::istringstream ls(line);
                        std::string key;
                        ls >> key;
                        if (key != "window") continue;
                        ++wi;
                        if (wi != w) continue;
                        double center, d;
                        ls >> center;
                        int ci = 0;
                        while (ls >> d)
                            if (++ci == c) want = std::llround(d);
                    }
                }
            } catch (...) {
            }
        }
        if (want) {
            char b[32];
            std::snprintf(b, sizeof b, "%.3f", static_cast<double>(*want) / 1000.0);
            target = b;
        } else if (valid_token(ch)) {
            target = ch;
        }
        if (target.empty()) return error_reply("channel: no channel named " + printable(ch));
        return scanner_order(core, "record " + target + " " + req["seconds"]);
    }
    // scanner_plan retires: the scan set comes from the tables and the services worked.
    if (cmd == "scanner_plan") return error_reply("the scan plan comes from the service tables");
    if (cmd == "scanner_trim") {
        // The trim is the scanner's (greybeard-ale docs/amateur-world.md):
        // the core forwards the order and passes the reply on.
        std::string on = req["on"];
        for (auto& c : on) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const bool yes = on == "y" || on == "yes" || on == "true" || on == "on";
        const bool no = on == "n" || on == "no" || on == "false" || on == "off";
        if (!yes && !no) return error_reply("on: Y to trim a service's scan, N to scan all its channels again");
        if (!via) return scanner_order(core, yes ? "trim on" : "trim off");
        // The trim belongs to a service's table: the request's service, else the
        // one service worked whose table has a trim rule.
        std::string svc = req["service"];
        if (svc.empty()) {
            int n = 0;
            if (const Services* all = core.services())
                for (const Service* x : all->all())
                    if (!x->trim.empty() && core.service_on(x->name)) svc = x->name, ++n;
            if (n != 1) return error_reply("service: name the service to trim");
        }
        JsonWriter q;
        q.begin_object().field("cmd", "scan_trim").field("service", svc).field("on", yes);
        return order(q);
    }
    if (cmd == "word_feed") return word_feed(core, req);
    if (cmd == "station_health") return station_health(core);
    if (cmd == "captures_list") return captures_list(core, req);
    if (cmd == "capture_audio") return capture_audio(core, req);
    if (cmd == "rx_log") return rx_log(core, req);
    if (cmd == "receivers_status") return receivers_status(core);
    if (cmd == "heard_stations") return heard_stations(core, req);
    return std::nullopt;
}

}  // namespace sv
}  // namespace pna
