// The line API's contract (api/core-api.json) against the core itself. The
// file is what gale-web, its tests and the harness's read-only guard load
// instead of retyping command names, read classes or reply fields, so it has
// to be the core's truth:
//
//   1. The file is well formed: every command has a class (read or change),
//      change_when only on a read, every type it names is defined.
//   2. Every command it declares is one the core answers (not "unknown cmd").
//   3. Every command the core answers is declared. The names are found in the
//      source the way test_no_service_names scans it (a literal compared with
//      `cmd`, or listed in a dispatch set), then asked of a core; a name the
//      core answers and the file lacks fails.
//   4. Every reply the file declares is checked against a real reply, on two
//      cores joined by the loopback modem: B sends A an ACP 127 message, A
//      reads it (get, list), A QSLs it with a receipt back, B reads its out
//      list and queue; and the key calls (key_import, key_open,
//      handout_import, keys_list, rally_status) on a station of their own
//      with a keyring. A field the reply has and the file does not declare
//      fails, and so does a required field it lacks or a field of the wrong
//      type. Each declared reply must be seen ok at least once.
//   5. Every command it classes read changes nothing: each is asked, in its
//      read form, of a loopback station holding traffic and records, and the
//      station's tables, files and in-memory queue state must be as before
//      (reads_change_nothing, below). A read it refuses fails as well.
//
// The checker is tried on a made-up reply too: a get whose reception sits
// inside messages[0] (the shape gale-web's stub and MSG-VIEW read, T3 run 5)
// is refused. Every call here is made up.
#include "../src/api_server.h"
#include "../src/core.h"
#include "../src/crypto.h"
#include "../src/json.h"
#include "../src/keys.h"
#include "../src/loopback_modem.h"
#include "../src/ops.h"
#include "../src/station.h"
#include "check.h"
#include "services_fixture.h"

#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <thread>
#include <unistd.h>

#ifndef PNA_SOURCE_DIR
#error "PNA_SOURCE_DIR is set by CMakeLists.txt for every test"
#endif

using namespace pna;
namespace fs = std::filesystem;

namespace {

std::string read_file(const fs::path& p) {
    std::ifstream f(p);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool wait_for(const std::function<bool()>& cond, int ms = 10000) {
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (cond()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return cond();
}

// ---- the shape checker ----

struct Contract {
    JsonValue doc;
    const JsonValue* types = nullptr;
    const JsonValue* commands = nullptr;
};

std::string trim_parens(std::string t) {
    while (t.size() >= 2 && t.front() == '(' && t.back() == ')') {
        int depth = 0;
        bool whole = true;
        for (size_t i = 0; i < t.size(); ++i) {
            depth += t[i] == '(' ? 1 : t[i] == ')' ? -1 : 0;
            if (depth == 0 && i + 1 < t.size()) whole = false;
        }
        if (!whole) break;
        t = t.substr(1, t.size() - 2);
    }
    return t;
}

// The alternatives of a | b at the top level (outside parentheses).
std::vector<std::string> alternatives(const std::string& t) {
    std::vector<std::string> out;
    int depth = 0;
    size_t start = 0;
    for (size_t i = 0; i < t.size(); ++i) {
        if (t[i] == '(') ++depth;
        else if (t[i] == ')') --depth;
        else if (t[i] == '|' && depth == 0) {
            out.push_back(t.substr(start, i - start));
            start = i + 1;
        }
    }
    out.push_back(t.substr(start));
    return out;
}

// A modem that hears a capture's decode as the greybeard modem gives it
// (modem.h, on_decode): a capture, not a live indication.
struct CaptureDecoder : ModemDriver {
    Callbacks cb;
    void start(Callbacks c) override { cb = std::move(c); }
    void stop() override {}
    bool ready() const override { return true; }
    bool busy() const override { return false; }
    bool send(const std::string&) override { return false; }
    std::string describe() const override { return "capture decoder"; }
    void hear(const std::string& capture, const std::string& bytes) {
        ModemDecode d;
        d.bytes = bytes;
        d.source = capture;
        d.waveform = "110A";
        d.mode = "600S";
        d.radio = "rsp2";
        if (cb.on_decode) cb.on_decode(d);
    }
};

bool is_list(const std::string& t) {
    return t.size() > 2 && t.compare(t.size() - 2, 2, "[]") == 0 && alternatives(t).size() == 1;
}

void conform(const Contract& c, const JsonValue& v, std::string t, const std::string& path,
             std::vector<std::string>& errs);

void conform_object(const Contract& c, const JsonValue& v, const JsonValue& type, const std::string& path,
                    std::vector<std::string>& errs) {
    const JsonValue* fields = type.get("fields");
    const JsonValue* optional = type.get("optional");
    const JsonValue* open = type.get("open");
    std::set<std::string> opt;
    if (optional && optional->is_array())
        for (auto& o : optional->arr) opt.insert(o.s);
    const bool is_open = open && open->type == JsonValue::Type::Bool && open->b;
    for (auto& [k, val] : v.obj) {
        const JsonValue* ft = fields ? fields->get(k) : nullptr;
        if (!ft) {
            if (!is_open) errs.push_back(path + "." + k + ": a field the contract does not declare");
            continue;
        }
        conform(c, val, ft->s, path + "." + k, errs);
    }
    if (fields)
        for (auto& [k, ft] : fields->obj)
            if (!opt.count(k) && !v.get(k)) errs.push_back(path + "." + k + ": required by the contract, missing");
}

void conform(const Contract& c, const JsonValue& v, std::string t, const std::string& path,
             std::vector<std::string>& errs) {
    t = trim_parens(t);
    auto alts = alternatives(t);
    if (alts.size() > 1) {
        std::vector<std::string> best;
        bool first = true;
        for (auto& a : alts) {
            std::vector<std::string> e;
            conform(c, v, a, path, e);
            if (e.empty()) return;
            if (first || e.size() < best.size()) best = e;
            first = false;
        }
        for (auto& e : best) errs.push_back(e + " (as one of " + t + ")");
        return;
    }
    using T = JsonValue::Type;
    if (is_list(t)) {
        if (!v.is_array()) {
            errs.push_back(path + ": not a list (" + t + ")");
            return;
        }
        for (size_t i = 0; i < v.arr.size(); ++i)
            conform(c, v.arr[i], t.substr(0, t.size() - 2), path + "[" + std::to_string(i) + "]", errs);
        return;
    }
    if (t == "any") return;
    if (t == "null") {
        if (v.type != T::Null) errs.push_back(path + ": not null");
        return;
    }
    if (t == "string") {
        if (v.type != T::String) errs.push_back(path + ": not a string");
        return;
    }
    if (t == "number") {
        if (v.type != T::Number) errs.push_back(path + ": not a number");
        return;
    }
    if (t == "bool") {
        if (v.type != T::Bool) errs.push_back(path + ": not a bool");
        return;
    }
    const JsonValue* type = c.types ? c.types->get(t) : nullptr;
    if (!type) {
        errs.push_back(path + ": the contract names no type " + t);
        return;
    }
    if (!v.is_object()) {
        errs.push_back(path + ": not an object (" + t + ")");
        return;
    }
    conform_object(c, v, *type, path, errs);
}

// The reply's errors against the command's declared reply, or one line saying it declares none.
std::vector<std::string> check_reply(const Contract& c, const std::string& cmd, const JsonValue& reply) {
    std::vector<std::string> errs;
    const JsonValue* e = c.commands->get(cmd);
    const JsonValue* r = e ? e->get("reply") : nullptr;
    if (!r) return {cmd + ": the contract declares no reply"};
    conform_object(c, reply, *r, cmd, errs);
    return errs;
}

// Every type name a type string uses.
void names_in(const std::string& t, std::set<std::string>& out) {
    std::string cur;
    for (char ch : t + "|") {
        if (std::isalnum(static_cast<unsigned char>(ch)) || ch == '_') cur += ch;
        else {
            if (!cur.empty()) out.insert(cur);
            cur.clear();
        }
    }
}

// ---- the core's own command names, from its source ----

// The text with // and /* */ comments taken out (as test_no_service_names does).
std::string code_only(const std::string& t) {
    std::string out;
    size_t i = 0;
    while (i < t.size()) {
        if (t.compare(i, 2, "//") == 0) {
            while (i < t.size() && t[i] != '\n') ++i;
        } else if (t.compare(i, 2, "/*") == 0) {
            size_t e = t.find("*/", i + 2);
            i = e == std::string::npos ? t.size() : e + 2;
        } else if (t[i] == '"') {
            out += t[i++];
            while (i < t.size() && t[i] != '"') {
                if (t[i] == '\\' && i + 1 < t.size()) out += t[i++];
                out += t[i++];
            }
            if (i < t.size()) out += t[i++];
        } else {
            out += t[i++];
        }
    }
    return out;
}

std::set<std::string> source_names() {
    static const std::regex compared(R"(\bcmd\s*[!=]=)");
    static const std::regex literal(R"re("([a-z][a-z0-9_]*)")re");
    static const std::regex dispatch_set(R"re((kCmds|calls|kSends|never)(\[\])?\s*=\s*\{([^}]*)\})re");
    std::set<std::string> out;
    for (auto& e : fs::directory_iterator(std::string(PNA_SOURCE_DIR) + "/src")) {
        if (e.path().extension() != ".cpp") continue;
        const std::string code = code_only(read_file(e.path()));
        std::istringstream lines(code);
        for (std::string line; std::getline(lines, line);)
            if (std::regex_search(line, compared))
                for (std::sregex_iterator m(line.begin(), line.end(), literal), end; m != end; ++m) out.insert((*m)[1]);
        for (std::sregex_iterator m(code.begin(), code.end(), dispatch_set), end; m != end; ++m) {
            const std::string body = (*m)[3];
            for (std::sregex_iterator n(body.begin(), body.end(), literal); n != end; ++n) out.insert((*n)[1]);
        }
    }
    return out;
}

bool unknown(const std::string& reply) {
    JsonValue v;
    if (!parse_json(reply, v)) return false;
    const JsonValue* e = v.get("error");
    return e && e->type == JsonValue::Type::String &&
           (e->s.rfind("unknown cmd", 0) == 0 || e->s.rfind("unknown guide call", 0) == 0);
}

std::string acp127(const std::string& to, const std::string& de, const std::string& serial, const std::string& text) {
    return "VZCZC\r\nRR " + to + " DE " + de + " #" + serial + " 3331200\r\nR 291200Z NOV 2099\r\nFM " + de +
           "\r\nTO " + to + "\r\nBT\r\nUNCLAS\r\n" + text + "\r\nBT\r\nNNNN\r\n";
}

// ---- 5. a read changes nothing ----
//
// Every command the file classes read is asked of a station that holds
// something to disturb (an unread message in, a message held by EMCON, a
// file message, one open net with a check-in, an operator on duty, a
// schedule, a log line, a book entry, a link format, another station's card,
// a key tape), in its read form: none of its change_when fields. After each
// one the station must be as it was: every table of every SQLite file under
// its directory, every other file there, and what the core holds in memory
// (queue counts, ACKs and orderwires waiting, EMCON, overdue, link formats).
// A read the station refuses fails too, unless kRefusedHere says why it
// cannot answer on a loopback test station: a refused read was not shown to
// change nothing.

std::string db_dump(const fs::path& file) {
    sqlite3* db = nullptr;
    std::string out;
    if (sqlite3_open_v2(file.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        sqlite3_close(db);
        return file.string() + ": can't open\n";
    }
    sqlite3_busy_timeout(db, 5000);
    std::vector<std::string> tables;
    {
        sqlite3_stmt* s = nullptr;
        sqlite3_prepare_v2(db, "SELECT name, sql FROM sqlite_master ORDER BY type, name", -1, &s, nullptr);
        while (s && sqlite3_step(s) == SQLITE_ROW) {
            const char* n = reinterpret_cast<const char*>(sqlite3_column_text(s, 0));
            const char* q = reinterpret_cast<const char*>(sqlite3_column_text(s, 1));
            out += std::string("schema ") + (n ? n : "") + ": " + (q ? q : "") + "\n";
            if (q && std::string(q).rfind("CREATE TABLE", 0) == 0) tables.push_back(n);
        }
        sqlite3_finalize(s);
    }
    for (auto& t : tables) {
        sqlite3_stmt* s = nullptr;
        if (sqlite3_prepare_v2(db, ("SELECT * FROM \"" + t + "\"").c_str(), -1, &s, nullptr) != SQLITE_OK) {
            out += t + ": can't read\n";
            continue;
        }
        std::vector<std::string> rows;
        while (sqlite3_step(s) == SQLITE_ROW) {
            std::string r = t + ":";
            for (int i = 0; i < sqlite3_column_count(s); ++i) {
                const void* b = sqlite3_column_blob(s, i);
                r += " |" + (b ? std::string(static_cast<const char*>(b), sqlite3_column_bytes(s, i)) : std::string("NULL"));
            }
            rows.push_back(r);
        }
        sqlite3_finalize(s);
        std::sort(rows.begin(), rows.end());
        for (auto& r : rows) out += r + "\n";
    }
    sqlite3_close(db);
    return out;
}

// One line per fact; two snapshots compare line by line.
std::vector<std::string> snapshot(Core& core, const fs::path& root) {
    std::string all;
    std::vector<fs::path> files;
    for (auto& e : fs::recursive_directory_iterator(root))
        if (e.is_regular_file()) files.push_back(e.path());
    std::sort(files.begin(), files.end());
    for (auto& p : files) {
        const std::string n = p.filename().string();
        auto ends = [&](const std::string& s) { return n.size() >= s.size() && n.compare(n.size() - s.size(), s.size(), s) == 0; };
        // The WAL and its index change as the file is read; the tables say what it holds.
        if (ends("-wal") || ends("-shm") || ends("-journal")) continue;
        if (ends(".db")) {
            all += "db " + p.lexically_relative(root).string() + "\n" + db_dump(p);
            continue;
        }
        all += "file " + p.lexically_relative(root).string() + " " + std::to_string(std::hash<std::string>{}(read_file(p))) + "\n";
    }
    CoreStatus s = core.status();
    const QueueCounts& q = s.counts;
    char b[512];
    std::snprintf(b, sizeof b,
                  "counts queued %d sending %d sent %d acked %d failed %d received %d unacked %d held %d cancelled %d "
                  "overheard %d garbled %d unverified %d written %d receipted %d unacked_not_receipted %d\n"
                  "acks_waiting %d emcon %d held_for_link %d sending %s\n",
                  q.queued, q.sending, q.sent, q.acked, q.failed, q.received, q.unacked, q.held, q.cancelled, q.overheard,
                  q.garbled, q.unverified, q.written, q.receipted, q.unacked_not_receipted, s.acks_waiting, s.emcon ? 1 : 0,
                  s.held_for_link, s.sending.c_str());
    all += b;
    for (auto& id : core.overdue()) all += "overdue " + id + "\n";
    for (auto& [st, f] : core.link_formats()) all += "link " + st + " " + f + "\n";
    std::vector<std::string> lines;
    std::istringstream in(all);
    for (std::string l; std::getline(in, l);) lines.push_back(l);
    return lines;
}

// The first lines that differ, for the failure message.
std::string first_difference(const std::vector<std::string>& was, const std::vector<std::string>& now) {
    std::set<std::string> a(was.begin(), was.end()), b(now.begin(), now.end());
    std::string out;
    int n = 0;
    for (auto& l : a)
        if (!b.count(l) && n++ < 3) out += "\n    was: " + l.substr(0, 200);
    for (auto& l : b)
        if (!a.count(l) && n++ < 6) out += "\n    now: " + l.substr(0, 200);
    if (out.empty() && was != now) out = "\n    the same lines in another order";
    return out;
}

// Reads a loopback test station cannot answer ok, and why. Each is shown to
// change nothing all the same; it is not shown on its working path.
const std::map<std::string, std::string> kRefusedHere = {
    {"scanner_plan", "retired: it always refuses (station_view.cpp, scanner_plan)"},
    {"key_status", "asks the station controller (gale-key), and a test station has none"},
    {"steps", "asks the station controller (gale-key), and a test station has none"},
    {"ale_calls", "asks the station controller, and a test station has none"},
    {"audio_status", "asks the station controller for the cards and levels, and a test station has none"},
    {"capture_audio", "plays one recording by its id, and a test station has no recordings directory"},
    {"voice_audio", "asks the station controller for a heard clip's speech, and a test station has none"},
    {"help_ask", "asks the local help runner, and a test station has no help-unit set and no runner"},
};

void reads_change_nothing(const Contract& c, const fs::path& dir) {
    fs::remove_all(dir);
    fs::create_directories(dir);
    auto make = [&](const std::string& call, const fs::path& sub) {
        fs::create_directories(sub);
        CoreConfig cc{call, (sub / (call + ".db")).string(), 3, 1, true};
        cc.rx_service = "amateur";
        cc.ack_timeout_s = 1;
        cc.ack_retries = 50;
        cc.loose_quiet_s = 1;
        cc.raw_rx_dir = (sub / "raw").string();  // rx_raw reads what the station heard
        const fs::path own = sub / (call + "-own.txt");
        std::ofstream(own) << call << "\n";
        cc.own_address_files["amateur"] = own.string();
        return cc;
    };
    auto mr = std::make_unique<LoopbackModem>(0);
    auto ms = std::make_unique<LoopbackModem>(0);
    LoopbackModem::share({mr.get(), ms.get()});
    // R is the station read; S, the far station, sits outside R's directory.
    const fs::path rdir = dir / "r", sdir = dir / "s";
    Core r(make("TEST-APR", rdir), std::move(mr));
    Core s(make("TEST-APS", sdir), std::move(ms));
    std::string err;
    auto keyring = std::make_shared<keys::Keyring>((rdir / "TEST-APR.keys").string());
    keyring->load(&err);
    r.set_keyring(keyring);
    for (auto* x : {&r, &s}) {
        x->set_services(test_services());
        x->set_ops(std::make_shared<Ops>(x->station(), x->db_path()));
        auto id = std::make_shared<station::Identity>();
        const fs::path base = (x == &r ? rdir : sdir) / x->station();
        CHECK(station::make_identity(x->station(), static_cast<int64_t>(std::time(nullptr)), *id, &err));
        CHECK(station::save_identity(base.string() + ".id", *id, &err));
        x->set_identity(id, base.string() + ".id");
        x->start();
    }
    auto call = [&](Core& core, const std::string& line) {
        JsonValue v;
        const std::string text = ApiServer::handle(core, line);
        parse_json(text, v);
        const JsonValue* okv = v.get("ok");
        if (!(okv && okv->type == JsonValue::Type::Bool && okv->b))
            std::printf("reads fixture: %s was refused: %s\n", line.c_str(), text.substr(0, 200).c_str());
        CHECK(okv && okv->type == JsonValue::Type::Bool && okv->b);
        return v;
    };
    auto text_of = [](const JsonValue& v, const char* k) {
        const JsonValue* x = v.get(k);
        return x && x->type == JsonValue::Type::String ? x->s : std::string();
    };
    auto quoted = [](const std::string& t) {
        JsonWriter w;
        w.begin_object().field("t", t).end_object();
        const std::string o = w.str();  // {"t":"..."}
        return o.substr(6, o.size() - 8);
    };

    // An unread message in, acked, so S is done with it.
    const std::string in = s.submit("TEST-APR", 'R', acp127("TEST-APR", "TEST-APS", "0021", "READ ME"), &err,
                                    SendOpts::in("amateur"));
    CHECK(!in.empty());
    CHECK(wait_for([&] { auto m = r.get(in); return m && m->state == "received"; }));
    // Done with on S's side: sent (a service without ACKs) or acked.
    CHECK(wait_for([&] { auto m = s.get(in); return m && (m->state == "sent" || m->state == "acked"); }));
    // Both stations hold their traffic from here on: nothing more goes either way.
    s.set_emcon(true);
    r.set_emcon(true);
    // A message and a file message of R's, held by EMCON.
    const std::string held = text_of(call(r, R"({"cmd":"send_acp127","to_station":"TEST-APS","service":"amateur",)"
                                             R"("from":"TEST-APR","to":"TEST-APS","channel":"AAA","text":"HELD")"
                                             R"(,"originator_ri":"RXX","routing":"RXX"})"),
                                     "id");
    const std::string file = text_of(call(r, R"({"cmd":"send_file","to_station":"TEST-APS","service":"amateur",)"
                                             R"("from":"TEST-APR","to":"TEST-APS","channel":"AAA","originator_ri":"RXX","routing":"RXX",)"
                                             R"("text":"A FILE","file_name":"A.TXT","file_b64":"SEVMTE8K"})"),
                                     "id");
    CHECK(!held.empty() && !file.empty());
    // The station's books: an entry, an operator on duty, one open net with a
    // check-in, a log line, a schedule, a link format, S's card.
    call(r, R"({"cmd":"book_put","name":"TEST-APS","kind":"station","call":"TEST-APS","service":"amateur"})");
    call(r, R"({"cmd":"duty_on","operator":"TEST-OP"})");
    call(r, R"({"cmd":"net_open","name":"TEST NET","roster":"TEST-APS"})");
    call(r, R"({"cmd":"net_checkin","station":"TEST-APS"})");
    call(r, R"({"cmd":"log_add","text":"A LINE"})");
    {
        // Twelve hours off, so the core's own schedule tick says nothing during the sweep.
        char hhmm[8];
        std::snprintf(hhmm, sizeof hhmm, "%02d00", static_cast<int>((std::time(nullptr) / 3600 + 12) % 24));
        call(r, std::string(R"({"cmd":"sched_put","name":"TEST SKED","days":"daily","minutes":"60","time":")") + hhmm + "\"}");
    }
    call(r, R"({"cmd":"link_format","station":"TEST-APS","format":"pna1"})");
    const std::string card = text_of(call(s, R"({"cmd":"station_card"})"), "card");
    call(r, "{\"cmd\":\"card_import\",\"text\":\"" + quoted(card) + "\"}");
    // A key tape, as pna-keymaster gives one, for tape_seal.
    keys::Tape tape;
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    CHECK(keys::make_tape("TEST NET", now - now % 86400, 2, 24, now, tape, &err));
    const std::string tape_text = keys::format_tape(tape);

    // The read form of each read that needs an argument; every other is asked bare.
    const std::map<std::string, std::string> args = {
        {"get", "\"id\":\"" + in + "\""},
        {"get_file", "\"id\":\"" + file + "\""},
        {"parse_acp127", "\"id\":\"" + held + "\""},
        {"parse_traffic", "\"id\":\"" + in + "\""},
        {"bbs_qsl", "\"id\":\"" + in + "\""},
        {"reply_draft", "\"id\":\"" + in + "\""},
        {"book_get", "\"name\":\"TEST-APS\""},
        {"book_resolve", "\"to\":\"TEST-APS\""},
        {"link_format", "\"station\":\"TEST-APS\""},
        {"tape_seal", "\"to\":\"TEST-APS\",\"text\":\"" + quoted(tape_text) + "\""},
        {"compose_form", "\"template\":\"FREE_FORM\""},
        {"form_get", "\"form\":\"CHANNEL\""},
        {"form_check", "\"form\":\"CHANNEL\""},
        {"form_template_get", "\"form\":\"CHANNEL\""},
        {"guide_get", "\"id\":\"START\""},
        {"guide_page_get", "\"id\":\"START\""},
        {"guide_help", "\"screen\":\"MSG-COMPOSE\""},
        {"report", "\"kind\":\"station_log\""},
    };
    // What a station does on its first look at its in-box and its BBS engine
    // (their tables, made once), done here so the sweep sees only what a read does.
    call(r, R"({"cmd":"status"})");
    call(r, R"({"cmd":"list","dir":"in"})");

    // Quiet first: two looks with no call between them must agree.
    std::vector<std::string> base = snapshot(r, rdir);
    bool quiet = wait_for([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        auto again = snapshot(r, rdir);
        bool same = again == base;
        base = again;
        return same;
    }, 15000);
    if (!quiet) std::printf("reads: the station never went quiet, so no read can be judged\n");
    CHECK(quiet);
    if (!quiet) return;

    int reads = 0, asked_ok = 0;
    for (auto& [name, e] : c.commands->obj) {
        const JsonValue* cls = e.get("class");
        if (!cls || cls->s != "read") continue;
        ++reads;
        auto a = args.find(name);
        std::string line = "{\"cmd\":\"" + name + "\"" + (a == args.end() ? "" : "," + a->second) + "}";
        if (const JsonValue* cw = e.get("change_when"))
            for (auto& f : cw->arr)
                if (line.find("\"" + f.s + "\":") != std::string::npos) {
                    std::printf("reads: %s's request carries %s, which its change_when names\n", name.c_str(), f.s.c_str());
                    CHECK(false);
                }
        JsonValue v;
        const std::string text = ApiServer::handle(r, line);
        parse_json(text, v);
        const JsonValue* okv = v.get("ok");
        const bool ok = okv && okv->type == JsonValue::Type::Bool && okv->b;
        if (ok) ++asked_ok;
        if (!ok && !kRefusedHere.count(name)) {
            std::printf("reads: %s is classed read and was refused here, so it was not shown to change nothing: %s\n",
                        line.c_str(), text.substr(0, 200).c_str());
            CHECK(false);
        }
        if (ok && kRefusedHere.count(name)) {
            std::printf("reads: %s answers ok now: take it out of kRefusedHere\n", name.c_str());
            CHECK(false);
        }
        auto after = snapshot(r, rdir);
        if (after != base) {
            std::printf("reads: %s is classed read and changed the station:%s\n", line.c_str(),
                        first_difference(base, after).c_str());
            CHECK(false);
            base = after;
        }
    }
    std::printf("reads: %d commands classed read, %d answered ok and changed nothing\n", reads, asked_ok);
    CHECK(reads > 0);
    r.stop();
    s.stop();
}

}  // namespace

int main() {
    const fs::path file = fs::path(PNA_SOURCE_DIR) / "api" / "core-api.json";
    Contract c;
    CHECK(parse_json(read_file(file), c.doc) && c.doc.is_object());
    c.types = c.doc.get("types");
    c.commands = c.doc.get("commands");
    CHECK(c.types && c.types->is_object() && c.commands && c.commands->is_object());
    if (!c.types || !c.commands) return check::report("test_core_api");

    // ---- 1. well formed ----
    std::set<std::string> used;
    for (auto& [name, e] : c.commands->obj) {
        const JsonValue* cls = e.get("class");
        const bool ok_class = cls && (cls->s == "read" || cls->s == "change");
        if (!ok_class) std::printf("core-api.json: %s: class is read or change\n", name.c_str());
        CHECK(ok_class);
        if (const JsonValue* cw = e.get("change_when")) {
            const bool fine = cls && cls->s == "read" && cw->is_array() && !cw->arr.empty();
            if (!fine) std::printf("core-api.json: %s: change_when is a non-empty list, on a read only\n", name.c_str());
            CHECK(fine);
        }
        if (const JsonValue* r = e.get("reply"))
            if (const JsonValue* f = r->get("fields"))
                for (auto& [k, t] : f->obj) names_in(t.s, used);
    }
    for (auto& [name, t] : c.types->obj)
        if (const JsonValue* f = t.get("fields"))
            for (auto& [k, ft] : f->obj) names_in(ft.s, used);
    for (auto& n : used) {
        static const std::set<std::string> base = {"string", "number", "bool", "any", "null"};
        const bool defined = base.count(n) || c.types->get(n);
        if (!defined) std::printf("core-api.json: names type %s, which it does not define\n", n.c_str());
        CHECK(defined);
    }

    // ---- the checker itself: run 5's shape is refused, the core's is taken ----
    {
        JsonValue stubby, real;
        CHECK(parse_json(R"({"ok":true,"store_mode":"real","messages":[{"id":"X-1","direction":"in","from":"A","to":"B",)"
                         R"("prec":"R","precedence":"ROUTINE","state":"received","attempts":0,"sends":0,"service":"s",)"
                         R"("world":"s","created_at":1,"updated_at":1,"body":"","receipt_for":"","reception":{"report":"none"}}]})",
                         stubby));
        auto errs = check_reply(c, "get", stubby);
        bool caught = false;
        for (auto& e : errs) caught = caught || e.find("get.messages[0].reception") != std::string::npos;
        CHECK(caught);
        CHECK(parse_json(R"({"ok":true,"store_mode":"real","messages":[{"id":"X-1","direction":"in","from":"A","to":"B",)"
                         R"("prec":"R","precedence":"ROUTINE","state":"received","attempts":0,"sends":0,"service":"s",)"
                         R"("world":"s","created_at":1,"updated_at":1,"body":"","receipt_for":""}],"reception":{"report":"none"}})",
                         real));
        CHECK(check_reply(c, "get", real).empty());
    }

    // ---- 2 and 3: the declared commands against the core's own ----
    fs::path dir = fs::temp_directory_path() / ("pna_core_api_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    auto ma = std::make_unique<LoopbackModem>(0);
    auto mb = std::make_unique<LoopbackModem>(0);
    LoopbackModem::share({ma.get(), mb.get()});
    auto cfg = [&](const std::string& call, const std::string& db) {
        CoreConfig cc{call, db, 3, 1, true};
        cc.rx_service = "amateur";
        cc.ack_timeout_s = 1;
        cc.ack_retries = 50;
        cc.loose_quiet_s = 1;
        const fs::path own = dir / (call + "-own.txt");
        std::ofstream(own) << call << "\n";
        cc.own_address_files["amateur"] = own.string();
        return cc;
    };
    Core a(cfg("TEST-APA", (dir / "a.db").string()), std::move(ma));
    a.set_services(test_services());
    a.set_ops(std::make_shared<Ops>(a.station(), a.db_path()));
    Core b(cfg("TEST-APB", (dir / "b.db").string()), std::move(mb));
    b.set_services(test_services());
    a.start();
    b.start();

    // A third core, alone, for the bare asks, so none of them touches the scenario's two.
    auto mp = std::make_unique<LoopbackModem>(0);
    Core probe(CoreConfig{"TEST-APP", (dir / "p.db").string(), 3, 1, true}, std::move(mp));
    probe.set_services(test_services());
    probe.start();
    auto bare = [&](const std::string& name) { return ApiServer::handle(probe, "{\"cmd\":\"" + name + "\"}"); };

    for (auto& [name, e] : c.commands->obj) {
        const bool known = !unknown(bare(name));
        if (!known) std::printf("core-api.json declares %s, which the core does not answer\n", name.c_str());
        CHECK(known);
    }
    const auto names = source_names();
    CHECK(names.size() > 150);
    int answered = 0;
    for (auto& n : names) {
        if (unknown(bare(n))) continue;
        ++answered;
        const bool declared = c.commands->get(n) != nullptr;
        if (!declared) std::printf("the core answers %s: declare it in api/core-api.json\n", n.c_str());
        CHECK(declared);
    }
    CHECK(answered == static_cast<int>(c.commands->obj.size()));

    // ---- 4. the declared replies against real ones ----
    std::set<std::string> seen_ok;
    auto sample = [&](Core& core, const std::string& line) {
        JsonValue req, reply;
        CHECK(parse_json(line, req));
        const std::string cmd = req.get("cmd")->s;
        const std::string text = ApiServer::handle(core, line);
        CHECK(parse_json(text, reply));
        const JsonValue* okv = reply.get("ok");
        if (!(okv && okv->type == JsonValue::Type::Bool && okv->b)) {
            std::printf("sample %s was refused: %s\n", line.c_str(), text.substr(0, 200).c_str());
            return reply;
        }
        seen_ok.insert(cmd);
        for (auto& err : check_reply(c, cmd, reply)) {
            std::printf("contract break: %s (request %s)\n", err.c_str(), line.c_str());
            CHECK(false);
        }
        return reply;
    };
    std::string e;
    const std::string out = b.submit("TEST-APA", 'R', acp127("TEST-APA", "TEST-APB", "0011", "CONTRACT CHECK"), &e,
                                     SendOpts::in("amateur"));
    CHECK(!out.empty());
    CHECK(wait_for([&] { auto m = a.get(out); return m && m->state == "received"; }));
    sample(a, "{\"cmd\":\"get\",\"id\":\"" + out + "\"}");
    sample(b, "{\"cmd\":\"get\",\"id\":\"" + out + "\"}");
    sample(a, "{\"cmd\":\"list\"}");
    sample(a, "{\"cmd\":\"list\",\"dir\":\"in\"}");
    sample(a, "{\"cmd\":\"qsl\",\"id\":\"" + out + "\",\"send\":\"Y\"}");
    CHECK(wait_for([&] {
        JsonValue g;
        parse_json(ApiServer::handle(b, "{\"cmd\":\"get\",\"id\":\"" + out + "\"}"), g);
        const JsonValue* ms = g.get("messages");
        const JsonValue* r = ms && ms->is_array() && !ms->arr.empty() ? ms->arr[0].get("receipted") : nullptr;
        return r && r->type == JsonValue::Type::Bool && r->b;
    }));
    sample(b, "{\"cmd\":\"get\",\"id\":\"" + out + "\"}");
    sample(b, "{\"cmd\":\"list\",\"dir\":\"out\"}");
    b.set_emcon(true);
    const std::string held = b.submit("TEST-APA", 'R', "WAITS IN THE QUEUE", &e, SendOpts::in("amateur"));
    sample(b, "{\"cmd\":\"queue\"}");
    CHECK(b.cancel(held, &e));
    b.set_emcon(false);
    sample(a, "{\"cmd\":\"status\"}");
    sample(a, "{\"cmd\":\"services_list\"}");
    sample(a, "{\"cmd\":\"roundtrip_status\"}");
    sample(a, R"({"cmd":"word_feed"})");
    sample(a, R"({"cmd":"heard_stations"})");
    const auto opened = sample(a, R"({"cmd":"net_open","name":"PRACTICE NET","roster":"STA-C,STA-D"})");
    CHECK(opened.get("id") && opened.get("id")->s == "NET-1");
    sample(a, R"({"cmd":"net_checkin","net":"NET-1","station":"STA-C"})");
    sample(a, R"({"cmd":"net_status","net":"NET-1"})");
    sample(a, R"({"cmd":"net_list"})");
    sample(a, R"({"cmd":"net_callup","net":"NET-1","service":"amateur"})");
    sample(a, R"({"cmd":"net_checkout","net":"NET-1","station":"STA-C"})");
    sample(a, R"({"cmd":"net_close","net":"NET-1"})");
    // A capture whose sidecar names no service and no channel label has no
    // service (api.md, Services, "Received traffic": "else none"). Its DEC-
    // row's reception says so with a null service, as its channel is null.
    // Choice 6, 2026-12-09: a scanner capture decoded on Har broke get here.
    {
        auto md = std::make_unique<CaptureDecoder>();
        CaptureDecoder* air = md.get();
        Core cap(CoreConfig{"TEST-APC", (dir / "c.db").string(), 3, 1, true}, std::move(md));
        cap.set_services(test_services());
        cap.start();
        air->hear("a capture", "UNKNOWN BYTES FROM THE AIR");
        std::string dec;
        CHECK(wait_for([&] {
            for (auto& m : cap.list(50))
                if (m.id.rfind("DEC-", 0) == 0) dec = m.id;
            return !dec.empty();
        }));
        const JsonValue g = sample(cap, "{\"cmd\":\"get\",\"id\":\"" + dec + "\"}");
        const JsonValue* rc = g.get("reception");
        CHECK(rc && rc->is_object() && rc->get("report") && rc->get("report")->s == "capture");
        CHECK(rc && rc->get("service") && rc->get("service")->type == JsonValue::Type::Null);
        cap.stop();
    }
    // The key calls, on a station of their own with a keyring and station
    // keys: a plain tape by hand, a keymaster's sealed tape, its handout.
    // Every tape is a throwaway made here.
    {
        const fs::path kd = dir / "keys";
        fs::create_directories(kd);
        const int64_t now = static_cast<int64_t>(std::time(nullptr));
        Core k(CoreConfig{"TEST-APK", (kd / "k.db").string(), 3, 1, true}, std::make_unique<LoopbackModem>(0));
        k.set_services(test_services());
        auto kr = std::make_shared<keys::Keyring>((kd / "k.keys").string());
        kr->load(&e);
        k.set_keyring(kr);
        auto kid = std::make_shared<station::Identity>();
        CHECK(station::make_identity("TEST-APK", now, *kid, &e));
        CHECK(station::save_identity((kd / "k.id").string(), *kid, &e));
        k.set_identity(kid, (kd / "k.id").string());
        k.start();
        station::Identity km;
        CHECK(station::make_identity("TEST-KM", now, km, &e));
        const std::string kmfp = station::fingerprint(station::card_of(km));
        auto line = [](std::initializer_list<std::pair<const char*, std::string>> kv) {
            JsonWriter w;
            w.begin_object();
            for (auto& [f, v] : kv) w.field(f, v);
            w.end_object();
            return w.str();
        };
        auto tape = [&](const std::string& net, keys::Tape& t) {
            CHECK(keys::make_tape(net, now - now % 86400, 2, 24, now, t, &e));
            t.cnsa2 = true;
            return keys::format_tape(t);
        };
        keys::Tape t1, t2, t3;
        const std::string plain = tape("HAND NET", t1);
        sample(k, line({{"cmd", "key_import"}, {"text", plain}}));
        // The keymaster's card, checked and named keymaster (replies not declared here).
        auto okay = [&](const std::string& l) {
            JsonValue v;
            CHECK(parse_json(ApiServer::handle(k, l), v) && v.get("ok") && v.get("ok")->b);
        };
        okay(line({{"cmd", "card_import"}, {"text", station::format_card(km)}}));
        okay(line({{"cmd", "card_check"}, {"station", "TEST-KM"}, {"fingerprint", kmfp}, {"keymaster", "Y"}}));
        std::string sealed;
        CHECK(station::seal_tape(tape("AIR NET", t2), "AIR NET", t2.tape, km, station::card_of(*kid), sealed, &e));
        sample(k, line({{"cmd", "key_open"}, {"text", sealed}}));
        station::Handout h;
        h.net = "STICK NET";
        h.for_station = "TEST-APK";
        h.by = "TEST-KM";
        const std::string t3text = tape("STICK NET", t3);
        h.tape = t3.tape;
        h.issued = now;
        h.valid_from = t3.keys.front().from;
        h.valid_until = t3.keys.back().until;
        h.first_key = t3.keys.front().indicator;
        h.first_check = keys::key_check(t3.keys.front().indicator, t3.keys.front().secret);
        h.keymasters.push_back({"TEST-KM", kmfp});
        h.cards.push_back(station::format_card(km));
        CHECK(station::seal_tape(t3text, h.net, h.tape, km, station::card_of(*kid), h.sealed, &e));
        const JsonValue ho = sample(k, line({{"cmd", "handout_import"}, {"text", station::format_handout(h, km)}}));
        CHECK(ho.get("compliance") && ho.get("compliance")->s == "not CNSA 2.0 compliant");
        const JsonValue kl = sample(k, R"({"cmd":"keys_list"})");
        CHECK(kl.get("keys") && kl.get("keys")->arr.size() == 6);
        sample(k, R"({"cmd":"rally_status"})");
        for (auto* t : {&t1, &t2, &t3})
            for (auto& x : t->keys) crypto::wipe(x.secret);
        km.wipe();
        k.stop();
    }
    for (auto& [name, entry] : c.commands->obj) {
        if (!entry.get("reply")) continue;
        if (!seen_ok.count(name)) std::printf("core-api.json declares %s's reply, and no ok reply was checked\n", name.c_str());
        CHECK(seen_ok.count(name));
    }

    reads_change_nothing(c, dir / "reads");

    fs::remove_all(dir);
    return check::report("test_core_api");
}
