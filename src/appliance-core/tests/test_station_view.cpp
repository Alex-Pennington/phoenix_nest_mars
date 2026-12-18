// The radio side for gale-web (station_view.h): scanner status and orders,
// word feed, station health, captures and heard stations, read from files laid
// out as greybeard-ale writes them. Every frequency here is made up for the
// test; the point of most checks is that none comes out of port 4100.
#include "../src/api_server.h"
#include "../src/core.h"
#include "../src/link_monitor.h"
#include "../src/loopback_modem.h"
#include "../src/ops.h"
#include "../src/station_view.h"
#include "check.h"
#include "services_fixture.h"

#include <sqlite3.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

using namespace pna;
namespace fs = std::filesystem;

static bool contains(const std::string& s, const std::string& w) { return s.find(w) != std::string::npos; }
static JsonValue parsed(const std::string& s) {
    JsonValue v;
    parse_json(s, v);
    return v;
}
static bool okv(const JsonValue& v) {
    auto o = v.get("ok");
    return o && o->type == JsonValue::Type::Bool && o->b;
}
static std::string str(const JsonValue& v, const std::string& k) {
    auto x = v.get(k);
    return x && x->type == JsonValue::Type::String ? x->s : "";
}
static bool bl(const JsonValue& v, const std::string& k) {
    auto x = v.get(k);
    return x && x->type == JsonValue::Type::Bool && x->b;
}
static double nm(const JsonValue& v, const std::string& k) {
    auto x = v.get(k);
    return x && x->type == JsonValue::Type::Number ? x->n : -1;
}
static const JsonValue& sub(const JsonValue& v, const std::string& k) {
    static JsonValue none;
    auto x = v.get(k);
    return x ? *x : none;
}
static void write(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << s;
}
// The made-up dials (kHz). None may come out of port 4100, in kHz, Hz or MHz,
// as a number or inside text, and no key may name one.
static const double kF[] = {13579.246, 17531.864, 17532.975, 4864.213, 13582.468};
static bool freq_free(const JsonValue& v) {
    switch (v.type) {
        case JsonValue::Type::Number:
            for (double f : kF)
                if (std::fabs(v.n - f) < 0.6 || std::fabs(v.n - f * 1000) < 600 || std::fabs(v.n - f / 1000) < 0.0006)
                    return false;
            return true;
        case JsonValue::Type::String:
            for (double f : kF) {
                char a[32], b[32];
                std::snprintf(a, sizeof a, "%.0f", f * 1000);
                std::snprintf(b, sizeof b, "%.1f", f);
                if (contains(v.s, a) || contains(v.s, b)) return false;
            }
            return true;
        case JsonValue::Type::Array:
            for (auto& e : v.arr)
                if (!freq_free(e)) return false;
            return true;
        case JsonValue::Type::Object:
            for (auto& [k, e] : v.obj) {
                if (contains(k, "khz") || contains(k, "hz") || contains(k, "freq") || !freq_free(e)) return false;
            }
            return true;
        default:
            return true;
    }
}
static bool no_freq(const std::string& s) {
    JsonValue v;
    return parse_json(s, v) && freq_free(v);
}

// Stands in for ale-scan --control: answers status with `status`, and each
// order with an ok order line, keeping the lines it was sent.
class Scanner {
public:
    explicit Scanner(std::string path) : path_(std::move(path)) {
        ::unlink(path_.c_str());
        fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        std::memcpy(a.sun_path, path_.c_str(), path_.size());
        ::bind(fd_, reinterpret_cast<sockaddr*>(&a), sizeof a);
        ::listen(fd_, 8);
        th_ = std::thread([this] { run(); });
    }
    ~Scanner() {
        stop_ = true;
        ::shutdown(fd_, SHUT_RDWR);
        ::close(fd_);
        th_.join();
        ::unlink(path_.c_str());
    }
    void set_status(const std::string& s) {
        std::lock_guard<std::mutex> g(mu_);
        status_ = s;
    }
    std::vector<std::string> orders() {
        std::lock_guard<std::mutex> g(mu_);
        return orders_;
    }

private:
    void run() {
        while (!stop_) {
            int c = ::accept(fd_, nullptr, nullptr);
            if (c < 0) continue;
            char buf[600];
            ssize_t n = ::recv(c, buf, sizeof buf, 0);
            if (n > 0) {
                std::string line(buf, static_cast<size_t>(n));
                while (!line.empty() && line.back() == '\n') line.pop_back();
                std::string r;
                {
                    std::lock_guard<std::mutex> g(mu_);
                    if (line == "status") r = status_;
                    else {
                        orders_.push_back(line);
                        if (line.rfind("plan nope", 0) == 0) r = R"({"ok":false,"error":"plan: no plan nope in the plan directory"})";
                        else if (line == "reload-identity") r = R"({"ok":true,"own":["N0CALL","N0CALL@"],"own_error":null,"listen_only":false})";
                        else if (line.rfind("hold", 0) == 0) r = R"({"ok":true,"order":"hold window 2 for 60 s","window":2,"seconds":60})";
                        else r = R"({"ok":true,"order":")" + line.substr(0, line.find(' ')) + R"("})";
                    }
                }
                r += "\n";
                ::send(c, r.data(), r.size(), MSG_NOSIGNAL);
            }
            ::close(c);
        }
    }
    std::string path_;
    int fd_ = -1;
    std::thread th_;
    std::atomic<bool> stop_{false};
    std::mutex mu_;
    std::string status_ = R"({"ok":true,"state":"scan"})";
    std::vector<std::string> orders_;
};

static const char* kPlan =
    "# test plan, made-up dials\n"
    "rate 2000000\n"
    "window 13600000 13579246 13582468\n"
    "window 17550000 17531864 17532975\n"
    "record 17532975:NETB\n"
    "record 13579246:P1\n";

static std::string word(double unix, double khz, const char* type, const char* chars, double sinad = 12.5,
                        int window = 1, bool gap = false, const char* engine = "local") {
    char b[400];
    std::snprintf(b, sizeof b,
                  R"({"unix":%.3f,"khz":%.3f,"type":"%s","chars":"%s","word":"a1b2c3","sinad":%.1f,"fec":0,)"
                  R"("votes":3,"engine":"%s","gap":%s,"window":%d,"tx":0,"clock":"wwv","offset_hz":12.0})",
                  unix, khz, type, chars, sinad, engine, gap ? "true" : "false", window);
    return b;
}

static std::string with_signal_score(std::string row, int score, bool valid = true) {
    row.pop_back();
    return row + ",\"signal_sinad_score\":" + std::to_string(score) +
           ",\"signal_sinad_valid\":" + (valid ? "true}" : "false}");
}

static void units() {
    // Defaults under gale-dir.
    sv::Paths p;
    p.gale_dir = "/x/local";
    auto r = p.resolved();
    CHECK(r.words == "/x/local/words" && r.scan_log == "/x/local/ale-scan.log" && r.wwv_dir == "/x/local/wwv");
    CHECK(r.gps == "/x/local/gps/status.json" && r.lqa_db == "/x/local/lqa.sqlite" && r.captures == "/x/local/captures");
    CHECK(r.scan_plan == "/x/local/plans/scan.plan" && r.store_root.empty());
    sv::Paths q;
    CHECK(q.resolved().words == "words" && q.resolved().gale_dir == ".");

    // The same transmission reported twice is one (scanner_status's incoming).
    {
        auto tx = [](double khz, double a, double b, const char* caller, std::vector<std::string> called,
                     const char* kind, const char* svc, int words) {
            sv::Transmission t;
            t.khz = khz;
            t.start = a;
            t.end = b;
            t.caller = caller;
            t.called = std::move(called);
            t.kind = kind;
            t.service = svc;
            t.words = words;
            return t;
        };
        // Two logs, one call: the second log has it whole, the first only its head.
        auto m = sv::merge_duplicates({tx(7000.0, 100.0, 101.0, "AB1XY", {"CD2ZZ"}, "call-partial", "", 2),
                                       tx(7000.0, 100.0, 103.0, "AB1XY", {"CD2ZZ", "EF3"}, "call", "amateur", 6),
                                       // the same caller on another channel, and later on this one: other transmissions
                                       tx(7100.0, 100.0, 103.0, "AB1XY", {"CD2ZZ"}, "call", "", 4),
                                       tx(7000.0, 110.0, 112.0, "AB1XY", {"CD2ZZ"}, "call", "", 4),
                                       // no caller: never taken for another
                                       tx(7000.0, 100.0, 101.0, "", {"CD2ZZ"}, "call-partial", "", 2),
                                       tx(7000.0, 100.0, 101.0, "", {"CD2ZZ"}, "call-partial", "", 2)});
        CHECK(m.size() == 5);
        if (m.size() == 5) {
            CHECK(m[0].start == 100.0 && m[0].end == 103.0 && m[0].kind == "call" && m[0].service == "amateur");
            CHECK(m[0].called.size() == 2 && m[0].words == 6);
            CHECK(m[1].khz == 7100.0 && m[2].start == 110.0 && m[3].caller.empty() && m[4].caller.empty());
        }
        // Reported twice by one log: kept once; the first's service stands.
        m = sv::merge_duplicates({tx(7000.0, 100.0, 103.0, "AB1XY", {"CD2ZZ"}, "call", "mars", 6),
                                  tx(7000.0, 100.0, 103.0, "AB1XY", {"CD2ZZ"}, "call", "amateur", 6)});
        CHECK(m.size() == 1 && m[0].service == "mars");
    }

    // A word is valid only as gale_term.py's valid_word.
    sv::Word w;
    CHECK(sv::parse_word(word(1.8e9, 10000.0, "TIS", "AB1"), &w) && w.type == "TIS" && w.window == 1 && w.engine == "local");
    CHECK(!sv::parse_word(R"({"unix":1,"khz":1,"type":"TO","chars":"X","word":"zz","sinad":1})", &w));
    CHECK(!sv::parse_word(R"({"unix":"1","khz":1,"type":"TO","chars":"X","word":"aa","sinad":1})", &w));
    CHECK(!sv::parse_word("not json", &w));
    // A row may carry its channel's label (gale-rx); an old row has none.
    CHECK(sv::parse_word(word(1.8e9, 10000.0, "TIS", "AB1"), &w) && w.label.empty());
    {
        std::string l = word(1.8e9, 10000.0, "TIS", "AB1");
        l.insert(1, R"("label":"CH-A",)");
        CHECK(sv::parse_word(l, &w) && w.label == "CH-A" && w.khz == 10000.0);
    }

    // Words into transmissions: a sounding, then a call with an AMD text, on
    // another channel interleaved, and a gap that splits the first channel.
    std::vector<sv::Word> ws;
    double t0 = 1.8e9;
    for (auto& l : {word(t0, 10000, "TIS", "AB1"), word(t0 + 0.4, 10000, "DATA", "XY@"), word(t0 + 0.5, 12000, "TO", "CD2"),
                    word(t0 + 0.8, 12000, "DATA", "ZZ@"), word(t0 + 0.9, 12000, "CMD", "HEL"),
                    word(t0 + 1.0, 12000, "DATA", "LO "), word(t0 + 1.1, 12000, "TIS", "AB1"),
                    word(t0 + 1.2, 12000, "DATA", "XY@"), word(t0 + 5, 10000, "TWAS", "AB1"),
                    word(t0 + 5.3, 10000, "TO", "EF3")}) {
        sv::Word x;
        CHECK(sv::parse_word(l, &x));
        ws.push_back(x);
    }
    auto txs = sv::group_words(ws);
    CHECK(txs.size() == 3);
    if (txs.size() == 3) {
        CHECK(txs[0].caller == "AB1XY" && txs[0].called.empty() && txs[0].kind == "sounding" && txs[0].words == 2);
        CHECK(txs[1].caller == "AB1XY" && txs[1].called.size() == 1 && txs[1].called[0] == "CD2ZZ" && txs[1].kind == "call");
        CHECK(txs[1].amd.size() == 1 && txs[1].amd[0] == "HELLO");
        CHECK(txs[2].kind == "call-end" && txs[2].caller == "AB1");
    }
}

static std::string api(Core& c, const std::string& line) { return ApiServer::handle(c, line); }

int main() {
    units();
    fs::path dir = fs::temp_directory_path() / ("pna_sv_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::path gale = dir / "local";
    fs::create_directories(gale);
    auto core = std::make_unique<Core>(on_mars_link(CoreConfig{"STA-A", (dir / "STA-A.db").string(), 3, 1, true}),
                                       std::make_unique<LoopbackModem>(0));
    core->set_services(test_services());
    auto ops = std::make_shared<Ops>("STA-A", (dir / "STA-A.db").string());
    core->set_ops(ops);
    {
        Channel c;
        c.name = "P1";
        c.world = "mars";
        std::string err;
        CHECK(ops->channels().put(c, &err));
    }

    // ---- nothing there at all: the store not mounted ----------------------
    sv::Paths p;
    p.gale_dir = (dir / "no-store").string();
    p.store_root = (dir / "no-store").string();
    sv::set_paths(p);
    for (const char* cmd : {"scanner_status", "word_feed", "station_health", "captures_list", "heard_stations"}) {
        std::string r = api(*core, std::string(R"({"cmd":")") + cmd + "\"}");
        JsonValue v = parsed(r);
        CHECK(okv(v));
        CHECK(sub(v, "store").is_object() && !bl(sub(v, "store"), "mounted") && contains(str(sub(v, "store"), "why"), "no store"));
        if (std::string(cmd) != "scanner_status" && std::string(cmd) != "station_health") CHECK(!bl(v, "available"));
    }
    {
        JsonValue v = parsed(api(*core, R"({"cmd":"station_health"})"));
        CHECK(!bl(sub(v, "health"), "available") && str(sub(v, "health"), "why") == "no file");
        CHECK(!bl(sub(v, "scanner_log"), "available") && str(sub(v, "clock"), "set_by") == "none");
        v = parsed(api(*core, R"({"cmd":"scanner_status"})"));
        CHECK(!bl(v, "source") && str(v, "view") == "no scanner");
        v = parsed(api(*core, R"({"cmd":"scanner_hold","window":"1"})"));
        CHECK(!okv(v) && contains(str(v, "error"), "link-socket"));
    }
    // A store folder with no drive on it says so.
    fs::create_directories(dir / "store");
    p.store_root = (dir / "store").string();
    sv::set_paths(p);
    {
        JsonValue v = parsed(api(*core, R"({"cmd":"captures_list"})"));
        CHECK(!bl(sub(v, "store"), "mounted") && contains(str(sub(v, "store"), "why"), "no drive is mounted"));
    }

    // ---- the files, as greybeard-ale writes them -------------------------
    p = sv::Paths{};
    p.gale_dir = gale.string();
    sv::set_paths(p);
    write(gale / "plans/scan.plan", kPlan);
    write(gale / "own_address.txt", "# ours\nCD2ZZ\n");
    write(gale / "favourites.txt", "AB1XY Bob\nQQ9 Far away\nbad/address\n");
    double now = static_cast<double>(std::time(nullptr));
    std::string words;
    // An older day file, then today's: the newest is read.
    write(gale / "words-20200101.jsonl", word(now - 99999, 13579.246, "TIS", "OLD") + "\n");
    for (auto& l : {word(now - 30, 13579.246, "TIS", "AB1"), word(now - 29.6, 13579.246, "DATA", "XY@"),
                    // The terminal's own engine decoded this call, the overflow engine the
                    // gap word (phoenix_nest_mars#3, ask 12); the rest are ale-scan's fallback.
                    word(now - 20, 17531.864, "TO", "CD2", 9.0, 2, false, "station"),
                    word(now - 19.6, 17531.864, "DATA", "ZZ@", 9.0, 2, false, "station"),
                    word(now - 19.5, 17531.864, "TIS", "AB1", 9.0, 2, false, "station"),
                    word(now - 19.2, 17531.864, "DATA", "XY@", 9.0, 2, false, "station"),
                    word(now - 10, 4864.213, "TIS", "GH4", 5.0, 3, true, "remote"), word(now - 2, 17532.975, "TIS", "AB1", 20.0, 2),
                    word(now - 1.8, 17532.975, "DATA", "XY@", 20.0, 2)})
        words += l + "\n";
    words += "garbage line\n";
    write(gale / "words-20991231.jsonl", words);

    // Channel names: the scanner plan's label, place, unlisted. The core's own
    // plan holds no dial (labels only), so it names none.
    {
        sv::ChannelNames n(*core);
        CHECK(n.name(13579.246) == "P1");
        CHECK(n.name(17532.975) == "NETB");
        CHECK(n.name(17531.864) == "W2C1");
        CHECK(n.name(13582.468) == "W1C2");
        CHECK(n.name(4864.213) == "unlisted");
        std::string named = sv::name_channels(
            R"({"ok":true,"channels_khz":[13579.246,13582.468],"hold":{"window":1,"record_khz":13579.246,"record_label":"x"},"offset_hz":3,"peak_khz":17532.975,"freq_mhz":13.579246,"note":"hi"})",
            n);
        JsonValue v = parsed(named);
        CHECK(no_freq(named));
        CHECK(sub(v, "channels").is_array() && sub(v, "channels").arr.size() == 2 && sub(v, "channels").arr[1].s == "W1C2");
        CHECK(str(sub(v, "hold"), "record_label") == "x" && str(v, "peak_label") == "NETB" && str(v, "note") == "hi");
        // A running plan's dial with no name anywhere: its place in the
        // running window, as with channel_labels, never "unlisted".
        named = sv::name_channels(R"({"ok":true,"window":3,"channels_khz":[13579.246,4864.213]})", n);
        v = parsed(named);
        CHECK(no_freq(named));
        CHECK(sub(v, "channels").is_array() && sub(v, "channels").arr.size() == 2 &&
              sub(v, "channels").arr[0].s == "P1" && sub(v, "channels").arr[1].s == "W3C2");
        CHECK(sub(v, "channel_labels").is_array() && sub(v, "channel_labels").arr.size() == 2 &&
              sub(v, "channel_labels").arr[0].s == "P1" && sub(v, "channel_labels").arr[1].type == JsonValue::Type::Null);
    }

    // ---- word feed ----------------------------------------------------------
    {
        const std::string scored =
            with_signal_score(word(now - 50, 13579.246, "TIS", "AB1", 2), 30) + "\n" +
            with_signal_score(word(now - 49.6, 13579.246, "TIS", "AB1", 3), 8) + "\n" +
            with_signal_score(word(now - 40, 13579.246, "TIS", "AB1", 29), 12) + "\n" +
            with_signal_score(word(now - 30, 13579.246, "TIS", "AB1", 25), 31, false) + "\n" +
            word(now - 20, 13579.246, "TIS", "QQ9", 30) + "\n";
        const auto log = gale / "words-20991231.jsonl";
        write(log, scored);
        JsonValue v = parsed(api(*core, R"({"cmd":"word_feed"})"));
        const JsonValue txs = sub(v, "transmissions");
        CHECK(txs.arr.size() == 4);
        if (txs.arr.size() == 4) {
            CHECK(nm(txs.arr[0], "signal_sinad_score") == 31);  // old row
            CHECK(nm(txs.arr[1], "signal_sinad_score") == 31);  // explicit unknown
            CHECK(nm(txs.arr[2], "signal_sinad_score") == 12 && nm(txs.arr[2], "sinad") == 29);
            CHECK(nm(txs.arr[3], "signal_sinad_score") == 8);  // latest valid in the group
        }
        CHECK(nm(sub(v, "last_word"), "signal_sinad_score") == 31);
        CHECK(sub(sub(v, "last_word"), "signal_sinad_valid").type == JsonValue::Type::Bool &&
              !bl(sub(v, "last_word"), "signal_sinad_valid"));
        write(log, scored + with_signal_score(word(now - 10, 13579.246, "TIS", "QQ9"), 0) + "\n");
        v = parsed(api(*core, R"({"cmd":"word_feed"})"));
        CHECK(nm(sub(v, "last_word"), "signal_sinad_score") == 0 && bl(sub(v, "last_word"), "signal_sinad_valid"));
        v = parsed(api(*core, R"({"cmd":"heard_stations"})"));
        CHECK(sub(v, "stations").arr.size() == 3);  // two heard addresses and one unheard favourite
        for (const JsonValue& row : sub(v, "stations").arr) {
            if (str(row, "address") == "AB1") CHECK(nm(row, "best_signal_sinad_score") == 30);
            if (str(row, "address") == "QQ9") CHECK(nm(row, "best_signal_sinad_score") == 0);
            if (str(row, "address") == "AB1XY") CHECK(nm(row, "best_signal_sinad_score") == 31);
        }
        write(log, words);
    }
    {
        std::string r = api(*core, R"({"cmd":"word_feed"})");
        JsonValue v = parsed(r);
        CHECK(okv(v) && bl(v, "available") && str(v, "source") == "words-20991231.jsonl" && no_freq(r));
        JsonValue tx = sub(v, "transmissions");
        CHECK(tx.is_array() && tx.arr.size() == 4);
        if (tx.arr.size() == 4) {
            CHECK(str(tx.arr[0], "channel") == "NETB" && str(tx.arr[0], "kind") == "sounding" && bl(tx.arr[0], "open"));
            CHECK(str(tx.arr[1], "channel") == "unlisted" && nm(tx.arr[1], "gaps") == 1);
            CHECK(str(tx.arr[2], "channel") == "W2C1" && str(tx.arr[2], "kind") == "call" && str(tx.arr[2], "caller") == "AB1XY");
            CHECK(str(tx.arr[3], "channel") == "P1" && str(tx.arr[3], "kind") == "sounding" && !bl(tx.arr[3], "open"));
        }
        CHECK(str(sub(v, "incoming"), "caller") == "AB1XY" && str(sub(v, "incoming"), "channel") == "W2C1");
        CHECK(str(sub(v, "last_word"), "channel") == "NETB" && nm(sub(v, "last_word"), "window") == 2);
        JsonValue lh = sub(v, "last_hour");
        CHECK(nm(lh, "words") == 9 && nm(lh, "gaps") == 1 && nm(lh, "local") == 4);
        CHECK(nm(lh, "station") == 4 && nm(lh, "remote") == 1 && nm(lh, "primary") == 5);
        v = parsed(api(*core, R"({"cmd":"word_feed","limit":"1"})"));
        CHECK(sub(v, "transmissions").arr.size() == 1);
        // Not ours: no incoming.
        write(gale / "own_address.txt", "ZZZ\n");
        v = parsed(api(*core, R"({"cmd":"word_feed"})"));
        CHECK(sub(v, "incoming").type == JsonValue::Type::Null);
        write(gale / "own_address.txt", "CD2ZZ\n");
    }

    // ---- word feed: a row's own label names its channel ---------------------
    {
        // gale-rx's rows carry the channel-table label of the channel the radio
        // was on. It names the word even where the plan names the dial
        // otherwise (W2C1, NETB); an empty label, or none, falls back to the plan.
        auto labelled = [](std::string l, const char* label) {
            l.insert(1, std::string(R"("label":")") + label + "\",");
            return l;
        };
        std::string lw;
        for (auto& l : {labelled(word(now - 30, 13579.246, "TIS", "AB1"), ""),
                        word(now - 29.6, 13579.246, "DATA", "XY@"),
                        labelled(word(now - 20, 17531.864, "TO", "CD2"), "CH-A"),
                        labelled(word(now - 19.6, 17531.864, "DATA", "ZZ@"), "CH-A"),
                        labelled(word(now - 19.5, 17531.864, "TIS", "AB1"), "CH-A"),
                        labelled(word(now - 19.2, 17531.864, "DATA", "XY@"), "CH-A"),
                        labelled(word(now - 2, 17532.975, "TIS", "AB1", 20.0, 2), "CH-B"),
                        labelled(word(now - 1.8, 17532.975, "DATA", "XY@", 20.0, 2), "CH-B")})
            lw += l + "\n";
        write(gale / "words-20991231.jsonl", lw);
        std::string r = api(*core, R"({"cmd":"word_feed"})");
        JsonValue v = parsed(r);
        CHECK(okv(v) && no_freq(r));
        JsonValue tx = sub(v, "transmissions");
        CHECK(tx.is_array() && tx.arr.size() == 3);
        if (tx.arr.size() == 3) {
            CHECK(str(tx.arr[0], "channel") == "CH-B");
            CHECK(str(tx.arr[1], "channel") == "CH-A" && str(tx.arr[1], "caller") == "AB1XY");
            CHECK(str(tx.arr[2], "channel") == "P1");
        }
        CHECK(str(sub(v, "incoming"), "caller") == "AB1XY" && str(sub(v, "incoming"), "channel") == "CH-A");
        CHECK(str(sub(v, "last_word"), "channel") == "CH-B");
        // The newest word without a label: named by its dial through the plan.
        write(gale / "words-20991231.jsonl", lw + word(now - 1, 17532.975, "DATA", "ZZ@", 20.0, 2) + "\n");
        v = parsed(api(*core, R"({"cmd":"word_feed"})"));
        CHECK(str(sub(v, "last_word"), "channel") == "NETB");
        write(gale / "words-20991231.jsonl", words);
    }

    // ---- worlds (ask 38): channel labels, chan lines, amateur words -----------
    {
        // A newer scanner's status: a count, labels (null: none) and worlds, no kHz.
        sv::ChannelNames n(*core);
        std::string named = sv::name_channels(
            R"({"ok":true,"window":2,"channels":3,"channel_labels":["NETB",null,"07DALE"],)"
            R"("channel_worlds":["mars","mars","amateur"],"world":"both","hold":{"window":2,"record_channel":1,"record_label":"NETB"}})",
            n);
        JsonValue v = parsed(named);
        CHECK(no_freq(named));
        JsonValue ch = sub(v, "channels"), lb = sub(v, "channel_labels");
        CHECK(ch.is_array() && ch.arr.size() == 3 && ch.arr[0].s == "NETB" && ch.arr[1].s == "W2C2" && ch.arr[2].s == "07DALE");
        CHECK(lb.is_array() && lb.arr.size() == 3 && lb.arr[1].type == JsonValue::Type::Null && lb.arr[2].s == "07DALE");
        CHECK(nm(v, "channel_count") == 3 && str(v, "world") == "both" && sub(v, "channel_worlds").arr.size() == 3);
        CHECK(nm(sub(v, "hold"), "record_channel") == 1 && str(sub(v, "hold"), "record_label") == "NETB");
        // An older one's channels_khz comes out the same way.
        v = parsed(sv::name_channels(R"({"ok":true,"window":1,"channels_khz":[13579.246,13582.468]})", n));
        CHECK(sub(v, "channels").arr.size() == 2 && sub(v, "channel_labels").arr[0].s == "P1" && nm(v, "channel_count") == 2);
        CHECK(!v.get("channels_khz"));

        // chan lines name a channel and give its world.
        write(gale / "plans/scan.plan", std::string(kPlan) + "chan 4864213 07DALE amateur plus auto\n");
        sv::ChannelNames n2(*core);
        CHECK(n2.name(4864.213) == "07DALE" && n2.service(4864.213) == "amateur" && n2.service(17532.975).empty());

        // A service's words: their own log (its table's data.word_log folder)
        // and their own addresses (its identity file).
        fs::create_directories(gale / "amateur/words");
        std::string aw;
        for (auto& l : {word(now - 8, 4864.213, "TO", "N0C", 9.0, 1), word(now - 7.6, 4864.213, "DATA", "ALL", 9.0, 1),
                        word(now - 7.4, 4864.213, "TIS", "K0T", 9.0, 1), word(now - 7.2, 4864.213, "DATA", "EST", 9.0, 1)})
            aw += l + "\n";
        write(gale / "amateur/words/words-20991231.jsonl", aw);
        write(gale / "amateur/own_address.txt", "N0CALL\n");
        v = parsed(api(*core, R"({"cmd":"word_feed","world":"amateur"})"));
        CHECK(okv(v) && str(v, "world") == "amateur" && str(v, "service") == "amateur" && bl(v, "identity_file"));
        CHECK(sub(v, "transmissions").arr.size() == 1);
        if (sub(v, "transmissions").arr.size() == 1) {
            JsonValue t = sub(v, "transmissions").arr[0];
            CHECK(str(t, "world") == "amateur" && str(t, "channel") == "07DALE" && str(t, "caller") == "K0TEST");
        }
        CHECK(str(sub(v, "incoming"), "caller") == "K0TEST" && str(sub(v, "incoming"), "world") == "amateur");
        CHECK(str(sub(v, "last_word"), "world") == "amateur");
        // The station's own log names no service of its own: each row has its
        // words', else its channel's, else none; never a default.
        v = parsed(api(*core, R"({"cmd":"word_feed"})"));
        CHECK(v.get("service") && v.get("service")->type == JsonValue::Type::Null);
        CHECK(str(sub(v, "transmissions").arr[0], "service") != "amateur");
        CHECK(!okv(parsed(api(*core, R"({"cmd":"word_feed","world":"hfn"})"))));

        // No service: every service's log and the station's, merged (Data link
        // layer). The amateur call comes in with its own service; the counts,
        // last word and incoming cover both logs; sources names each.
        CHECK(str(v, "source") == "words-20991231.jsonl");
        CHECK(sub(v, "sources").is_array() && sub(v, "sources").arr.size() == 2);
        {
            int ham = 0;
            for (auto& t : sub(v, "transmissions").arr)
                if (str(t, "caller") == "K0TEST") {
                    ++ham;
                    CHECK(str(t, "service") == "amateur" && str(t, "channel") == "07DALE");
                }
            CHECK(ham == 1);
            CHECK(sub(v, "transmissions").arr.size() == 5);
            bool sta = false, am = false;
            for (auto& s : sub(v, "sources").arr) {
                sta = sta || (s.get("service") && s.get("service")->type == JsonValue::Type::Null);
                am = am || str(s, "service") == "amateur";
            }
            CHECK(sta && am);
        }
        CHECK(nm(sub(v, "last_hour"), "words") == 13);
        CHECK(str(sub(v, "last_word"), "channel") == "NETB");
        CHECK(str(sub(v, "incoming"), "caller") == "K0TEST" && str(sub(v, "incoming"), "service") == "amateur");
        // The newest first across the logs: the amateur call (now - 8) sits
        // between the station's unlisted sounding (now - 10) and NETB (now - 2).
        if (sub(v, "transmissions").arr.size() == 5) {
            CHECK(str(sub(v, "transmissions").arr[0], "channel") == "NETB");
            CHECK(str(sub(v, "transmissions").arr[1], "caller") == "K0TEST");
        }
        // A word in two logs counts once, from the service's log: no
        // transmission is doubled and none mixes the logs.
        write(gale / "words-20991231.jsonl", words + aw);
        v = parsed(api(*core, R"({"cmd":"word_feed"})"));
        {
            int ham = 0;
            for (auto& t : sub(v, "transmissions").arr)
                if (str(t, "caller") == "K0TEST") {
                    ++ham;
                    CHECK(str(t, "service") == "amateur" && nm(t, "words") == 4);
                }
            CHECK(ham == 1 && nm(sub(v, "last_hour"), "words") == 13);
        }
        write(gale / "words-20991231.jsonl", words);
        // One file under two names (a service's log that is the station's) is read once.
        sv::Paths same = p;
        same.service_words["mars"] = (gale / "words").string();
        sv::set_paths(same);
        v = parsed(api(*core, R"({"cmd":"word_feed"})"));
        CHECK(sub(v, "sources").arr.size() == 2 && nm(sub(v, "last_hour"), "words") == 13);
        sv::set_paths(p);
        // With a service, that service's log only, as before.
        v = parsed(api(*core, R"({"cmd":"word_feed","service":"amateur"})"));
        CHECK(sub(v, "transmissions").arr.size() == 1 && sub(v, "sources").arr.size() == 1);
        CHECK(nm(sub(v, "last_hour"), "words") == 4);
        write(gale / "plans/scan.plan", kPlan);
        fs::remove_all(gale / "amateur");
    }

    // ---- heard stations: from the word log, then from the LQA database ------
    {
        std::string r = api(*core, R"({"cmd":"heard_stations"})");
        JsonValue v = parsed(r);
        CHECK(okv(v) && str(v, "source") == "word log" && no_freq(r));
        JsonValue st = sub(v, "stations");
        // AB1XY (heard on 3 channels, a favourite), GH4, then QQ9 (favourite, not heard).
        CHECK(st.arr.size() == 3);
        if (st.arr.size() == 3) {
            CHECK(str(st.arr[0], "address") == "AB1XY" && bl(st.arr[0], "favourite") && str(st.arr[0], "name") == "Bob");
            CHECK(nm(st.arr[0], "heard") == 3 && nm(st.arr[0], "channels") == 3 && str(st.arr[0], "last_channel") == "NETB");
            CHECK(str(st.arr[1], "address") == "GH4" && !bl(st.arr[1], "favourite"));
            CHECK(str(st.arr[2], "address") == "QQ9" && bl(st.arr[2], "favourite") && nm(st.arr[2], "heard") == 0);
        }
        // From the word log, a station's last channel is its latest
        // transmission's label when its rows carry one (as word_feed names
        // it), else the plan's name for the dial.
        {
            std::string l1 = word(now - 2, 17532.975, "TIS", "AB1", 20.0, 2), l2 = word(now - 1.8, 17532.975, "DATA", "XY@", 20.0, 2);
            l1.insert(1, R"("label":"CH-B",)");
            l2.insert(1, R"("label":"CH-B",)");
            const std::string lw = l1 + "\n" + l2 + "\n";
            write(gale / "words-20991231.jsonl", lw);
            JsonValue h = parsed(api(*core, R"({"cmd":"heard_stations"})"));
            CHECK(sub(h, "stations").arr.size() >= 1 && str(sub(h, "stations").arr[0], "address") == "AB1XY" &&
                  str(sub(h, "stations").arr[0], "last_channel") == "CH-B");
            // A newer transmission without a label, on another dial: the plan's name.
            write(gale / "words-20991231.jsonl", lw + word(now - 0.5, 17531.864, "TIS", "AB1") + "\n" +
                                                     word(now - 0.2, 17531.864, "DATA", "XY@") + "\n");
            h = parsed(api(*core, R"({"cmd":"heard_stations"})"));
            CHECK(sub(h, "stations").arr.size() >= 1 && str(sub(h, "stations").arr[0], "address") == "AB1XY" &&
                  str(sub(h, "stations").arr[0], "last_channel") == "W2C1");
            write(gale / "words-20991231.jsonl", words);
        }
        sqlite3* db = nullptr;
        CHECK(sqlite3_open((gale / "lqa.sqlite").c_str(), &db) == SQLITE_OK);
        std::string sql = "CREATE TABLE transmissions (id INTEGER PRIMARY KEY, khz REAL, start REAL, end REAL, caller TEXT, "
                          "called TEXT, kind TEXT, words INT, sinad_mean REAL);"
                          "INSERT INTO transmissions (khz,start,end,caller,sinad_mean) VALUES "
                          "(13579.246," + std::to_string(now - 100) + "," + std::to_string(now - 99) + ",'JK5',7.5),"
                          "(17532.975," + std::to_string(now - 50) + "," + std::to_string(now - 49) + ",'JK5',11.0),"
                          "(13579.246,1600000000,1600000001,'OLDTEST',1.0);";
        CHECK(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(db);
        r = api(*core, R"({"cmd":"heard_stations"})");
        v = parsed(r);
        CHECK(str(v, "source") == "lqa" && no_freq(r));
        JsonValue s2 = sub(v, "stations");
        CHECK(s2.arr.size() == 3);  // JK5, then the two favourites
        if (!s2.arr.empty()) {
            CHECK(str(s2.arr[0], "address") == "JK5" && nm(s2.arr[0], "heard") == 2 && nm(s2.arr[0], "heard_24h") == 2);
            CHECK(str(s2.arr[0], "last_channel") == "NETB" && nm(s2.arr[0], "best_sinad") == 11.0);
        }
        CHECK(!contains(r, "OLDTEST"));
        write(gale / "words-20991231.jsonl", words +
              with_signal_score(word(now - 1, 13579.246, "TIS", "JK5", 2), 17) + "\n");
        JsonValue from_db = sub(parsed(api(*core, R"({"cmd":"heard_stations"})")), "stations");
        CHECK(!from_db.arr.empty() && str(from_db.arr[0], "address") == "JK5" &&
              nm(from_db.arr[0], "best_sinad") == 11 && nm(from_db.arr[0], "best_signal_sinad_score") == 17);
        write(gale / "words-20991231.jsonl", words);
        // Untagged rows: by service, the service's own word log is read instead.
        v = parsed(api(*core, R"({"cmd":"heard_stations","service":"amateur"})"));
        CHECK(okv(v) && str(v, "service") == "amateur" && str(v, "source") != "lqa");
        // Tagged rows (lqa_db.py's `world`): one service's only, each with it.
        CHECK(sqlite3_open((gale / "lqa.sqlite").c_str(), &db) == SQLITE_OK);
        sql = "ALTER TABLE transmissions ADD COLUMN world TEXT; UPDATE transmissions SET world = 'mars';"
              "INSERT INTO transmissions (khz,start,end,caller,sinad_mean,world) VALUES "
              "(13579.246," + std::to_string(now - 30) + "," + std::to_string(now - 29) + ",'HAMTEST',5.0,'amateur');";
        CHECK(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(db);
        r = api(*core, R"({"cmd":"heard_stations","service":"amateur"})");
        v = parsed(r);
        CHECK(str(v, "source") == "lqa" && contains(r, "HAMTEST") && !contains(r, "JK5"));
        CHECK(!sub(v, "stations").arr.empty() && str(sub(v, "stations").arr[0], "service") == "amateur");
        r = api(*core, R"({"cmd":"heard_stations"})");
        CHECK(contains(r, "HAMTEST") && contains(r, "JK5"));

        // Each service's own database (data.store's lqa/lqa.sqlite), the one
        // ale_records_station.sh keeps for it (Data link layer). Its untagged
        // rows are its own service's; a station in two databases is one row.
        fs::create_directories(gale / "amateur/lqa");
        CHECK(sqlite3_open((gale / "amateur/lqa/lqa.sqlite").c_str(), &db) == SQLITE_OK);
        sql = "CREATE TABLE transmissions (id INTEGER PRIMARY KEY, khz REAL, start REAL, end REAL, caller TEXT, "
              "called TEXT, kind TEXT, words INT, sinad_mean REAL, world TEXT);"
              "INSERT INTO transmissions (khz,start,end,caller,sinad_mean,world) VALUES "
              "(4864.213," + std::to_string(now - 20) + "," + std::to_string(now - 19) + ",'K0LQA',6.0,NULL),"
              "(17532.975," + std::to_string(now - 10) + "," + std::to_string(now - 9) + ",'HAMTEST',8.0,'amateur'),"
              "(13579.246,1600000000,1600000001,'OLDHAM',1.0,'amateur');";
        CHECK(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(db);
        r = api(*core, R"({"cmd":"heard_stations"})");
        v = parsed(r);
        CHECK(str(v, "source") == "lqa" && no_freq(r) && !contains(r, "OLDHAM"));
        CHECK(sub(v, "sources").arr.size() == 2);
        {
            int ham = 0;
            for (auto& s : sub(v, "stations").arr) {
                if (str(s, "address") == "K0LQA") CHECK(str(s, "service") == "amateur" && nm(s, "heard") == 1);
                if (str(s, "address") == "JK5") CHECK(str(s, "service") == "mars" && nm(s, "heard") == 2);
                if (str(s, "address") == "HAMTEST") {
                    ++ham;
                    CHECK(str(s, "service") == "amateur" && nm(s, "heard") == 2 && nm(s, "channels") == 2);
                    CHECK(str(s, "last_channel") == "NETB" && nm(s, "best_sinad") == 8.0);
                }
            }
            CHECK(ham == 1);
            // Newest first across the databases: HAMTEST (now - 9), K0LQA (now - 19), JK5.
            CHECK(sub(v, "stations").arr.size() >= 3 && str(sub(v, "stations").arr[0], "address") == "HAMTEST" &&
                  str(sub(v, "stations").arr[1], "address") == "K0LQA" && str(sub(v, "stations").arr[2], "address") == "JK5");
        }
        // With the service: its own database and the station's rows tagged with it.
        r = api(*core, R"({"cmd":"heard_stations","service":"amateur"})");
        v = parsed(r);
        CHECK(contains(r, "K0LQA") && contains(r, "HAMTEST") && !contains(r, "JK5") && sub(v, "sources").arr.size() == 2);
        r = api(*core, R"({"cmd":"heard_stations","service":"mars"})");
        CHECK(contains(r, "JK5") && !contains(r, "K0LQA") && !contains(r, "HAMTEST"));
        // The station's database untagged: by service, the service's own still counts.
        fs::remove(gale / "lqa.sqlite");
        CHECK(sqlite3_open((gale / "lqa.sqlite").c_str(), &db) == SQLITE_OK);
        CHECK(sqlite3_exec(db, "CREATE TABLE transmissions (id INTEGER PRIMARY KEY, khz REAL, start REAL, end REAL, caller TEXT, "
                               "called TEXT, kind TEXT, words INT, sinad_mean REAL);", nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(db);
        v = parsed(api(*core, R"({"cmd":"heard_stations","service":"amateur"})"));
        CHECK(str(v, "source") == "lqa" && contains(str(v, "why"), "keeps no service") && sub(v, "sources").arr.size() == 1);
        fs::remove_all(gale / "amateur");
        fs::remove(gale / "lqa.sqlite");
    }

    // ---- station health -------------------------------------------------------
    {
        char b[600];
        std::snprintf(b, sizeof b,
                      R"({"confirmed":true,"t_unix":%.0f,"utc_minus_anchor_s":0.0021,"sigma_ms":0.4,"band_khz":13579.246,"count_ppm":-1.234})",
                      now - 600);
        write(gale / "wwv/clock.json", b);
        std::snprintf(b, sizeof b, R"({"t_unix":%.0f,"block":7,"count_err_ms":0.12,"count_hours":1.5})", now - 600);
        write(gale / "wwv/clock_history.jsonl", std::string("junk\n") + b + "\n");
        std::snprintf(b, sizeof b,
                      R"({"fix":true,"sats":9,"utc":"x","source":"pps","host_ns":%.0f,"host_minus_utc_ms":0.0123,"device":{"connected":true}})",
                      now * 1e9);
        write(gale / "gps/status.json", b);
        std::snprintf(b, sizeof b, R"({"state":"warn","problems":["disk 91%% full"],"t":%.0f})", now - 5);
        write(gale / "health.json", b);
        std::snprintf(b, sizeof b, R"({"process":"bench-worker","t":%.3f})", std::floor(now) + 0.95);
        write(gale / "idle-cpu.json", b);
        std::snprintf(b, sizeof b,
                      R"({"connected":true,"last_frame":%.0f,"t":%.0f,"front_end":{"overloads_total":2,"gap_visits":1,"local_visits":4}})",
                      now - 1, now - 1);
        write(gale / "engine_status.json", b);
        write(gale / "radio.json", R"({"t":1,"radio":"no radio","why":"no RSP2 found","commit":"x"})");
        write(gale / "ale-scan.log",
              "[ale_scan_gangleri] 2026-11-25T10:00:00Z starting ale-scan: plan x\n"
              "ADC overload DETECTED\n"
              "ale-scan: decoding on engine 127.0.0.1:7373\n"
              "rsp2 timeline restart\n"
              "visit w2, engine, peak -12.5 dBFS\n");
        std::string r = api(*core, R"({"cmd":"station_health"})");
        JsonValue v = parsed(r);
        CHECK(okv(v) && no_freq(r));
        JsonValue ck = sub(v, "clock");
        CHECK(str(ck, "set_by") == "wwv" && bl(sub(ck, "wwv"), "fix") && !bl(sub(ck, "wwv"), "stale"));
        CHECK(nm(sub(ck, "wwv"), "offset_ms") == 2.1 && nm(sub(ck, "wwv"), "tcxo_ppm") == -1.23);
        CHECK(nm(sub(sub(ck, "wwv"), "last_fix"), "block") == 7 && nm(sub(ck, "wwv"), "history_bad_lines") == 1);
        CHECK(bl(sub(ck, "gps"), "fresh") && bl(sub(ck, "gps"), "fix") && nm(sub(ck, "gps"), "sats") == 9 &&
              bl(sub(ck, "gps"), "device_connected"));
        CHECK(str(sub(v, "health"), "state") == "warn" && sub(sub(v, "health"), "problems").arr.size() == 1);
        CHECK(str(sub(v, "idle_cpu"), "process") == "bench-worker");
        std::snprintf(b, sizeof b, R"({"process":"bench-worker","t":%.0f})", now - 601);
        write(gale / "idle-cpu.json", b);
        CHECK(str(sub(parsed(api(*core, R"({"cmd":"station_health"})")), "idle_cpu"), "process").empty());
        fs::remove(gale / "idle-cpu.json");
        CHECK(bl(sub(v, "engine"), "connected") && nm(sub(v, "engine"), "overloads_total") == 2);
        JsonValue sl = sub(v, "scanner_log");
        CHECK(bl(sl, "available") && str(sl, "state") == "running" && str(sl, "link") == "up");
        CHECK(nm(sl, "overloads") == 1 && nm(sl, "restarts") == 1 && str(sl, "last_visit") == "engine");
        CHECK(str(sub(v, "radio"), "radio") == "no radio");
        JsonValue wh = sub(v, "words_last_hour");
        CHECK(nm(wh, "words") == 9 && nm(wh, "local") == 4 && nm(wh, "station") == 4 && nm(wh, "remote") == 1 &&
              nm(wh, "primary") == 5);
        CHECK(bl(wh, "available") && sub(wh, "sources").arr.size() == 1);
        // Every service the station works (Data link layer): a service's own
        // log counts too, and a word in both logs counts once.
        {
            fs::create_directories(gale / "amateur/words");
            std::string aw = word(now - 8, 4864.213, "TO", "N0C", 9.0, 1) + "\n" +
                             word(now - 7.6, 4864.213, "DATA", "ALL", 9.0, 1) + "\n" +
                             word(now - 7000, 4864.213, "TIS", "OLD", 9.0, 1) + "\n" +
                             word(now - 2, 17532.975, "TIS", "AB1", 20.0, 2) + "\n";  // the station log's too
            write(gale / "amateur/words/words-20991231.jsonl", aw);
            wh = sub(parsed(api(*core, R"({"cmd":"station_health"})")), "words_last_hour");
            CHECK(bl(wh, "available") && nm(wh, "words") == 11 && nm(wh, "local") == 6 && nm(wh, "primary") == 5);
            CHECK(sub(wh, "sources").arr.size() == 2);
            bool sta = false, am = false;
            for (auto& x : sub(wh, "sources").arr) {
                sta = sta || (x.get("service") && x.get("service")->type == JsonValue::Type::Null);
                am = am || str(x, "service") == "amateur";
            }
            CHECK(sta && am);
            // The station's log gone: the service's still counts, and why says what's missing.
            fs::rename(gale / "words-20991231.jsonl", gale / "hold.jsonl.x");
            fs::rename(gale / "words-20200101.jsonl", gale / "hold2.jsonl.x");
            wh = sub(parsed(api(*core, R"({"cmd":"station_health"})")), "words_last_hour");
            CHECK(bl(wh, "available") && nm(wh, "words") == 3 && contains(str(wh, "why"), "no word log"));
            fs::rename(gale / "hold.jsonl.x", gale / "words-20991231.jsonl");
            fs::rename(gale / "hold2.jsonl.x", gale / "words-20200101.jsonl");
            fs::remove_all(gale / "amateur");
        }
        // A stop and a stale clock.
        write(gale / "ale-scan.log", "[ale_scan_gangleri] 2026-11-25T10:00:00Z starting ale-scan\n"
                                     "[ale_scan_gangleri] 2026-11-25T11:00:00Z stopped; no plan: x\n");
        std::snprintf(b, sizeof b, R"({"confirmed":true,"t_unix":%.0f,"utc_minus_anchor_s":0.0})", now - 9 * 3600);
        write(gale / "wwv/clock.json", b);
        v = parsed(api(*core, R"({"cmd":"station_health"})"));
        CHECK(str(sub(v, "scanner_log"), "state") == "stopped" && bl(sub(sub(v, "clock"), "wwv"), "stale"));
    }

    // ---- captures --------------------------------------------------------------
    {
        fs::path cap = gale / "captures";
        write(cap / "20991231T000001Z_data.wav", std::string(1000, 'x'));
        write(cap / "20991231T000001Z_data.json",
              R"({"utc_start_unix":4102444801.5,"seconds":12.34,"trigger":"data","khz":17531.864,"window":2,"clock":"wwv","lost_s":0.0,"ale_offset_hz":30})");
        write(cap / "20991231T000001Z_data.modems.json", "{}");
        write(cap / "20991231T000001Z_data.m110a.0.bin", "x");
        write(cap / "20991231T000001Z_data.m110a.1.bin", "x");
        write(cap / "20991231T000002Z_net.wav", std::string(10, 'x'));
        write(cap / "20991231T000002Z_net.json", R"({"seconds":3,"trigger":"net","label":"NETB","khz":17532.975})");
        write(cap / "20991231T000003Z_open.wav", std::string(44, 'x'));
        // Voice decodes derived from a capture are not recordings: not listed.
        write(cap / "20991231T000001Z_data.m1.melpe2400.wav", std::string(20, 'x'));
        write(cap / "20991231T000001Z_data.m11.melpe600.wav", std::string(20, 'x'));
        std::string r = api(*core, R"({"cmd":"captures_list"})");
        JsonValue v = parsed(r);
        CHECK(okv(v) && bl(v, "available") && nm(v, "total") == 3 && no_freq(r));
        JsonValue c = sub(v, "captures");
        CHECK(c.arr.size() == 3);
        if (c.arr.size() == 3) {
            CHECK(str(c.arr[0], "name") == "20991231T000003Z_open" && bl(c.arr[0], "open"));
            CHECK(str(c.arr[1], "channel") == "NETB" && str(c.arr[1], "trigger") == "net");
            CHECK(str(c.arr[2], "channel") == "W2C1" && nm(c.arr[2], "window") == 2 && bl(c.arr[2], "modems"));
            CHECK(nm(c.arr[2], "payloads") == 2 && nm(c.arr[2], "seconds") == 12.3 && nm(c.arr[2], "size") == 1000);
        }
        // A name with the engine's dial in it: the dial is named, the id kept.
        write(cap / "20991231T000000Z_17532.975kHz_scan.wav", std::string(10, 'x'));
        write(cap / "20991231T000000Z_17532.975kHz_scan.json", R"({"seconds":1,"trigger":"scan"})");
        r = api(*core, R"({"cmd":"captures_list"})");
        v = parsed(r);
        CHECK(no_freq(r) && r.find("17532") == std::string::npos);
        {
            bool named = false;
            for (auto& x : sub(v, "captures").arr) named = named || str(x, "name") == "20991231T000000Z_NETB_scan";
            CHECK(named);
        }
        fs::remove(cap / "20991231T000000Z_17532.975kHz_scan.wav");
        fs::remove(cap / "20991231T000000Z_17532.975kHz_scan.json");
        v = parsed(api(*core, R"({"cmd":"captures_list","limit":"1"})"));
        CHECK(sub(v, "captures").arr.size() == 1);
        CHECK(!v.get("fallback_folder") && !sub(v, "captures").arr[0].get("fallback"));  // no fallback set

        // The engine's fallback folder too (phoenix_nest_mars#3, ask 11): a
        // capture only there is listed from it; one in both, once, from the store.
        fs::path fb = gale / "fallback/captures";
        write(fb / "20991231T000004Z_down.wav", std::string(500, 'x'));
        write(fb / "20991231T000004Z_down.json", R"({"seconds":2,"trigger":"data","label":"NETB"})");
        write(fb / "20991231T000004Z_down.modems.json", "{}");
        write(fb / "20991231T000004Z_down.m110a.0.bin", "x");
        write(fb / "20991231T000002Z_net.wav", std::string(10, 'x'));
        sv::Paths pf = p;
        pf.captures_fallback = fb.string();
        sv::set_paths(pf);
        r = api(*core, R"({"cmd":"captures_list"})");
        v = parsed(r);
        CHECK(okv(v) && bl(v, "available") && nm(v, "total") == 4 && no_freq(r));
        CHECK(bl(v, "store_folder") && bl(v, "fallback_folder"));
        c = sub(v, "captures");
        CHECK(c.arr.size() == 4);
        if (c.arr.size() == 4) {
            CHECK(str(c.arr[0], "name") == "20991231T000004Z_down" && bl(c.arr[0], "fallback"));
            CHECK(!bl(c.arr[0], "open") && bl(c.arr[0], "modems") && nm(c.arr[0], "payloads") == 1);
            CHECK(str(c.arr[2], "name") == "20991231T000002Z_net" && !bl(c.arr[2], "fallback"));
            CHECK(str(c.arr[2], "trigger") == "net");  // the store's copy, with its sidecar
        }
        // The station's --captures gone: the service's own folder (its
        // table's data.captures, the same folder here) is still read.
        pf.captures = (gale / "no-such-captures").string();
        sv::set_paths(pf);
        v = parsed(api(*core, R"({"cmd":"captures_list"})"));
        CHECK(okv(v) && bl(v, "available") && nm(v, "total") == 4 && !bl(v, "store_folder"));
        sv::set_paths(p);
    }

    // ---- the scanner: status and orders ----------------------------------------
    {
        std::string sock = (dir / "scan.sock").string();
        Scanner sc(sock);
        sc.set_status(
            R"({"ok":true,"state":"held","plan":"scan","windows":2,"window":2,"channels_khz":[17531.864,17532.975],"visit":3,"visit_s":1.25,"visits":40,"stream_unix":1800123456.789,"hold":{"window":2,"left_s":55.5,"record_khz":17532.975,"record_label":"operator-NETB"},"order_pending":false,"plan_pending":false,"engine":true,"visit_remote":true,"clock":"wwv","clock_counter":true,"wwv_blocks":3,"last_wwv_unix":1800123398.125,"plan_switches":0,"note":""})");
        auto lm = std::make_shared<LinkMonitor>(sock, 60000);
        lm->poll_once();
        core->set_link_monitor(lm);
        std::string r = api(*core, R"({"cmd":"scanner_status"})");
        JsonValue v = parsed(r);
        CHECK(okv(v) && bl(v, "source") && bl(v, "reachable") && no_freq(r));
        CHECK(nm(sub(v, "scanner"), "stream_unix") == 1800123456.789);
        CHECK(nm(sub(v, "scanner"), "last_wwv_unix") == 1800123398.125);
        // The call to CD2ZZ 20 s ago is ours: incoming wins over hold.
        CHECK(str(v, "view") == "incoming" && str(sub(v, "incoming"), "caller") == "AB1XY");
        CHECK(str(sub(v, "incoming"), "service").empty());
        {
            // The same call reported by a service's log too, and that log
            // holding its lines twice (a replay): one transmission, in the
            // service's log's service, ending when the call ended.
            const double end0 = nm(sub(v, "incoming"), "end");
            std::ifstream f(gale / "words-20991231.jsonl");
            std::stringstream ss;
            ss << f.rdbuf();
            write(gale / "amateur/words/words-20991231.jsonl", ss.str() + ss.str());
            // Judged once, in its service: the amateur identity file names no
            // CD2ZZ, so it is not a call to us there (no second look under the
            // station's address through the station log's copy).
            JsonValue d = parsed(api(*core, R"({"cmd":"scanner_status"})"));
            CHECK(str(d, "view") == "hold");
            write(gale / "amateur/own_address.txt", "CD2ZZ\n");
            d = parsed(api(*core, R"({"cmd":"scanner_status"})"));
            CHECK(str(d, "view") == "incoming" && str(sub(d, "incoming"), "caller") == "AB1XY");
            CHECK(str(sub(d, "incoming"), "service") == "amateur" && nm(sub(d, "incoming"), "end") == end0);
            fs::remove_all(gale / "amateur/words");
            fs::remove(gale / "amateur/own_address.txt");
        }
        JsonValue s = sub(v, "scanner");
        CHECK(str(s, "state") == "held" && nm(s, "windows") == 2 && bl(s, "engine") && str(s, "clock") == "wwv");
        CHECK(sub(s, "channels").arr.size() == 2 && sub(s, "channels").arr[0].s == "W2C1" && sub(s, "channels").arr[1].s == "NETB");
        CHECK(str(sub(s, "hold"), "record_label") == "operator-NETB" && nm(sub(s, "hold"), "left_s") == 55.5);
        write(gale / "own_address.txt", "ZZZ\n");
        v = parsed(api(*core, R"({"cmd":"scanner_status"})"));
        CHECK(str(v, "view") == "hold");

        // Orders.
        CHECK(okv(parsed(api(*core, R"({"cmd":"scanner_hold","window":"2","seconds":"60"})"))));
        CHECK(okv(parsed(api(*core, R"({"cmd":"scanner_hold","window":"1"})"))));
        CHECK(okv(parsed(api(*core, R"({"cmd":"scanner_release"})"))));
        r = api(*core, R"({"cmd":"scanner_record","channel":"P1","seconds":"30"})");
        CHECK(okv(parsed(r)) && no_freq(r));
        CHECK(okv(parsed(api(*core, R"({"cmd":"scanner_record","channel":"W2C1","seconds":"30"})"))));
        CHECK(okv(parsed(api(*core, R"({"cmd":"scanner_record","channel":"NETB","seconds":"900"})"))));
        // scanner_plan retires: the scan set comes from the tables.
        v = parsed(api(*core, R"({"cmd":"scanner_plan","name":"night.plan"})"));
        CHECK(!okv(v) && str(v, "error") == "the scan plan comes from the service tables");
        auto o = sc.orders();
        CHECK(o.size() == 6);
        if (o.size() == 6) {
            CHECK(o[0] == "hold 2 60" && o[1] == "hold 1" && o[2] == "release");
            CHECK(o[3] == "record P1 30" && o[4] == "record 17531.864 30" && o[5] == "record NETB 900");
        }
        // Refused here, never sent.
        for (const char* bad : {R"({"cmd":"scanner_hold","window":"0"})", R"({"cmd":"scanner_hold","window":"x"})",
                                R"({"cmd":"scanner_hold","window":"1","seconds":"901"})",
                                R"({"cmd":"scanner_hold","window":"1","seconds":"-5"})",
                                R"({"cmd":"scanner_record","channel":"NETB","seconds":"0"})",
                                R"({"cmd":"scanner_record","channel":"","seconds":"5"})",
                                R"({"cmd":"scanner_record","channel":"a b\nrelease","seconds":"5"})",
                                R"({"cmd":"scanner_plan","name":"../etc/passwd"})", R"({"cmd":"scanner_plan","name":"a b"})",
                                R"({"cmd":"scanner_plan"})"})
            CHECK(!okv(parsed(api(*core, bad))));
        CHECK(sc.orders().size() == 6);

        // identity_set (ask 33): the amateur file, written whole, then reload-identity.
        fs::path idf = gale / "amateur/own_address.txt";
        v = parsed(api(*core, R"({"cmd":"identity_set","addresses":"n0call, N0CALL@ n0call"})"));
        CHECK(okv(v) && bl(v, "scanner_reloaded") && !bl(v, "listen_only"));
        CHECK(sub(v, "addresses").arr.size() == 2 && sub(v, "scanner_own").arr.size() == 2);
        CHECK(sc.orders().size() == 7 && sc.orders().back() == "reload-identity");
        {
            std::ifstream f(idf);
            std::stringstream ss;
            ss << f.rdbuf();
            CHECK(contains(ss.str(), "\nN0CALL\nN0CALL@\n") && !fs::exists(idf.string() + ".new"));
            struct stat st{};
            CHECK(::stat(idf.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
            CHECK(::stat(idf.parent_path().c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);
        }
        v = parsed(api(*core, R"({"cmd":"identity_get"})"));
        CHECK(okv(v) && bl(v, "file_found") && sub(v, "addresses").arr.size() == 2 && !bl(v, "listen_only"));
        // The first address is the sender, even when the call sorts before it.
        write(idf, "ZZ1ABC\nAA1CALL\nzz1abc\n");
        {
            v = parsed(api(*core, R"({"cmd":"identity_get","service":"amateur"})"));
            const auto& addresses = sub(v, "addresses").arr;
            CHECK(okv(v) && addresses.size() == 2 && addresses[0].s == "ZZ1ABC" && addresses[1].s == "AA1CALL");
        }
        {
            v = parsed(api(*core, R"({"cmd":"word_feed"})"));
            const auto& own = sub(v, "own_addresses").arr;
            CHECK(own.size() >= 2 && str(own[1], "service") == "amateur");
            if (own.size() >= 2) {
                const auto& addresses = sub(own[1], "addresses").arr;
                CHECK(addresses.size() == 2 && addresses[0].s == "ZZ1ABC" && addresses[1].s == "AA1CALL");
            }
        }
        // Empty: listen only. Bad addresses: refused, the file left as it was.
        CHECK(bl(parsed(api(*core, R"({"cmd":"identity_set","addresses":""})")), "listen_only"));
        CHECK(bl(parsed(api(*core, R"({"cmd":"identity_get"})")), "listen_only"));
        for (const char* bad : {R"({"cmd":"identity_set"})", R"({"cmd":"identity_set","addresses":"N0CALL/P"})",
                                R"({"cmd":"identity_set","addresses":"ABCDEFGHIJKLMNOP"})"})
            CHECK(!okv(parsed(api(*core, bad))));
        CHECK(sc.orders().size() == 8);
        // Never MARS's own-address file.
        {
            sv::Paths pm = p;
            pm.service_own["amateur"] = (gale / "own_address.txt").string();
            sv::set_paths(pm);
            v = parsed(api(*core, R"({"cmd":"identity_set","addresses":"N0CALL"})"));
            CHECK(!okv(v) && contains(str(v, "error"), "each service keeps its own"));
            sv::set_paths(p);
        }
        fs::remove_all(gale / "amateur");
    }
    // The scanner gone: the last status stays, marked stale; orders fail.
    {
        JsonValue v = parsed(api(*core, R"({"cmd":"scanner_status"})"));
        auto lm = core->link_monitor();
        lm->poll_once();
        v = parsed(api(*core, R"({"cmd":"scanner_status"})"));
        CHECK(okv(v) && !bl(v, "reachable") && bl(v, "scanner_stale") && str(v, "view") == "no scanner");
        CHECK(str(sub(v, "scanner"), "state") == "held");
        v = parsed(api(*core, R"({"cmd":"scanner_release"})"));
        CHECK(!okv(v) && contains(str(v, "error"), "didn't answer"));
    }
    // status carries what gale-web's status bar reads (issue 3 item 9).
    {
        JsonValue v = parsed(api(*core, R"({"cmd":"status"})"));
        for (const char* k : {"net", "next_net", "acked", "received", "unacked", "queued", "held", "failed"})
            CHECK(okv(v) && v.get(k) != nullptr);
    }
    // An unknown cmd still names the new calls.
    CHECK(contains(api(*core, R"({"cmd":"nope"})"), "scanner_status"));

    core.reset();
    fs::remove_all(dir);
    return check::report("test_station_view");
}
