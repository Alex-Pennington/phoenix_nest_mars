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
//      list and queue. A field the reply has and the file does not declare
//      fails, and so does a required field it lacks or a field of the wrong
//      type. Each declared reply must be seen ok at least once.
//
// The checker is tried on a made-up reply too: a get whose reception sits
// inside messages[0] (the shape gale-web's stub and MSG-VIEW read, T3 run 5)
// is refused. Every call here is made up.
#include "../src/api_server.h"
#include "../src/core.h"
#include "../src/json.h"
#include "../src/loopback_modem.h"
#include "check.h"
#include "services_fixture.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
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
    for (auto& [name, entry] : c.commands->obj) {
        if (!entry.get("reply")) continue;
        if (!seen_ok.count(name)) std::printf("core-api.json declares %s's reply, and no ok reply was checked\n", name.c_str());
        CHECK(seen_ok.count(name));
    }

    fs::remove_all(dir);
    return check::report("test_core_api");
}
