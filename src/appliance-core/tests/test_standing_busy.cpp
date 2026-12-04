// #27: while gale-key keys, the station controller answers every request but
// status "busy: keyed" (greybeard-ale tools/gale_key.py, one() and busy_poll()).
// A standing prepare, grant or revoke answered busy is asked again until it is
// acknowledged, within a bound: a grant never outlives its y token and fails
// in the log when the token runs out; a revoke is never given up, and is
// shown when it is still refused after gale-key's longest key.
// Against a scripted link: no socket, nothing keyed. Every call is made up.
#include "../src/gale_key.h"
#include "../src/json.h"
#include "check.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace pna;

static bool wait_for(const std::function<bool()>& cond, int ms) {
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (cond()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return cond();
}

static bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

static std::string str(const JsonValue& v, const char* k) {
    const JsonValue* x = v.is_object() ? v.get(k) : nullptr;
    return x && x->type == JsonValue::Type::String ? x->s : std::string();
}

// The controller, scripted: each cmd answers busy while its count lasts (or
// always), then as gale-key does.
struct Scripted : GaleKeyLink {
    std::mutex mu;
    std::map<std::string, int> busy;   // cmd -> busy answers still to give
    std::set<std::string> always;      // cmds answered busy until cleared
    std::function<void()> on_busy;     // each busy answer (the test moves its clock)
    struct Got {
        std::string cmd, mode;
        bool busy;
    };
    std::vector<Got> got;
    std::set<std::string> grants, live;
    int n = 0;

    GaleKeyReply call(const std::string& request) override {
        JsonValue req;
        parse_json(request, req);
        const std::string cmd = str(req, "cmd");
        std::function<void()> moved;
        std::string text;
        bool b = false;
        {
            std::lock_guard<std::mutex> g(mu);
            if (cmd != "status" && (always.count(cmd) || busy[cmd] > 0)) {
                if (!always.count(cmd)) --busy[cmd];
                b = true;
                moved = on_busy;
                text = R"({"ok":false,"exit":2,"reason":"busy: keyed"})";
            } else if (cmd == "prepare") {
                const std::string tok = "TOK-SECRET-" + std::to_string(++n);
                live.insert(tok);
                text = R"({"ok":true,"token":")" + tok + R"(","expires_s":120,"confirm":{"kind":"standing","mode":")" +
                       str(req, "kind").substr(9) + R"(","service":")" + str(req, "service") + R"("}})";
            } else if (cmd == "grant") {
                if (live.erase(str(req, "token")) != 1) {
                    text = R"({"ok":false,"exit":2,"reason":"no operator confirmation"})";
                } else {
                    grants.insert(str(req, "mode"));
                    text = R"({"ok":true})";
                }
            } else if (cmd == "revoke") {
                if (str(req, "mode") == "all") grants.clear();
                else grants.erase(str(req, "mode"));
                text = R"({"ok":true})";
            } else {
                text = R"({"ok":true,"keyed":true})";
            }
            got.push_back({cmd, str(req, "mode"), b});
        }
        if (moved) moved();
        GaleKeyReply r;
        r.reached = r.answered = true;
        parse_json(text, r.body);
        const JsonValue* ok = r.body.get("ok");
        r.ok = ok && ok->type == JsonValue::Type::Bool && ok->b;
        r.reason = str(r.body, "reason");
        if (const JsonValue* e = r.body.get("exit"); e && e->type == JsonValue::Type::Number)
            r.exit = static_cast<int>(e->n);
        return r;
    }
    std::string where() const override { return "scripted"; }

    void set_busy(const std::string& cmd, int k) {
        std::lock_guard<std::mutex> g(mu);
        busy[cmd] = k;
    }
    void set_always(const std::string& cmd, bool on) {
        std::lock_guard<std::mutex> g(mu);
        if (on) always.insert(cmd);
        else always.erase(cmd);
    }
    bool granted(const std::string& mode) {
        std::lock_guard<std::mutex> g(mu);
        return grants.count(mode) == 1;
    }
    // Requests of cmd answered (not busy), and all of them.
    int acked(const std::string& cmd) {
        std::lock_guard<std::mutex> g(mu);
        return static_cast<int>(std::count_if(got.begin(), got.end(), [&](const Got& x) { return x.cmd == cmd && !x.busy; }));
    }
    int asked(const std::string& cmd) {
        std::lock_guard<std::mutex> g(mu);
        return static_cast<int>(std::count_if(got.begin(), got.end(), [&](const Got& x) { return x.cmd == cmd; }));
    }
};

struct Rig {
    std::shared_ptr<Scripted> link = std::make_shared<Scripted>();
    std::unique_ptr<GaleKey> gk;
    std::atomic<double> now{1000.0};
    std::mutex lmu;
    std::vector<std::string> lines;

    Rig() {
        gk = std::make_unique<GaleKey>(link, ".");
        gk->set_clock([this] { return now.load(); });
        gk->set_standing_check([](const std::string&, const std::string&) { return std::string(); });
        gk->set_log([this](const std::string&, const std::string& t) {
            std::lock_guard<std::mutex> g(lmu);
            lines.push_back(t);
        });
    }
    std::string log() {
        std::lock_guard<std::mutex> g(lmu);
        std::string s;
        for (auto& l : lines) s += l + "\n";
        return s;
    }
    // The operator's y for a mode: prepare, then take the token (0.5 s later).
    bool take(const std::string& mode, GaleKey::Held& h) {
        GaleKey::Prepared p = gk->prepare_standing(mode, "mars");
        if (!p.ok) return false;
        now = now + 1;
        std::string why;
        return gk->take(p.prepare_id, h, &why);
    }
};

int main() {
    // ---- a grant answered busy a few times is granted (the one in-line wait)
    {
        Rig r;
        GaleKey::Held h;
        CHECK(r.take("auto_qsl", h));
        r.link->set_busy("grant", 4);
        GaleKeyReply g = r.gk->grant(h);
        CHECK(g.answered && g.ok);
        CHECK(r.link->granted("auto_qsl") && r.gk->standing_on("auto_qsl"));
        CHECK(r.link->asked("grant") == 5 && r.link->acked("grant") == 1);
        CHECK(has(r.log(), "standing auto_qsl ON"));
    }

    // ---- a grant busy past the in-line wait goes on being asked, and lands
    // when the key is down: the core never drops it (Gangleri, 2026-12-04).
    {
        Rig r;
        GaleKey::Held h;
        CHECK(r.take("auto_qsl", h));
        r.link->set_always("grant", true);
        GaleKeyReply g = r.gk->grant(h);
        CHECK(!g.ok && !r.gk->standing_on("auto_qsl"));
        CHECK(has(g.reason, "busy: keyed") && g.pending);
        const int asked = r.link->asked("grant");
        CHECK(asked > 2);
        // Shown while it is asked: the mode, its service, and the token's life left.
        auto w = r.gk->standing_waiting();
        CHECK(w.size() == 1 && w[0].what == "grant" && w[0].mode == "auto_qsl" && w[0].service == "mars" &&
              w[0].busy >= asked && w[0].left_s > 0);
        r.link->set_always("grant", false);
        CHECK(wait_for([&] { return r.gk->standing_on("auto_qsl"); }, 3000));
        CHECK(r.link->granted("auto_qsl") && r.link->acked("grant") == 1);
        CHECK(has(r.log(), "standing auto_qsl ON"));
        CHECK(r.gk->standing_waiting().empty() && r.gk->standing_failed().empty());
    }

    // ---- a grant never outlives its y: the token's life ends while the
    // controller is still keyed, the core stops asking, and the log says so.
    {
        Rig r;
        GaleKey::Held h;
        CHECK(r.take("machine", h));
        r.link->set_always("grant", true);
        r.link->on_busy = [&r] { r.now = r.now + 20; };  // each busy answer: 20 s of key
        GaleKeyReply g = r.gk->grant(h);
        CHECK(!g.ok && !r.gk->standing_on("machine") && !r.link->granted("machine"));
        CHECK(wait_for([&] { return has(r.log(), "standing machine not granted"); }, 3000));
        CHECK(has(r.log(), "token ran out") && has(r.log(), "the operator's y"));
        auto failed = r.gk->standing_failed();
        CHECK(failed.count("machine") && failed["machine"].first == "mars" &&
              has(failed["machine"].second, "token ran out"));
        CHECK(r.gk->standing_waiting().empty());
        const int asked = r.link->asked("grant");
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        CHECK(r.link->asked("grant") == asked);  // given up: no grant after the token
        CHECK(r.now.load() <= h.until + 20);     // the last ask was inside the token's life
        r.link->set_always("grant", false);
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        CHECK(!r.gk->standing_on("machine") && !r.link->granted("machine"));
    }

    // ---- a prepare answered busy is asked again within the in-line wait
    {
        Rig r;
        r.link->set_busy("prepare", 3);
        GaleKey::Prepared p = r.gk->prepare_standing("auto_qsl", "mars");
        CHECK(p.ok && r.link->asked("prepare") == 4);
        // Busy for longer: refused with the controller's words, so the operator presses again.
        r.link->set_always("prepare", true);
        p = r.gk->prepare_standing("auto_qsl", "mars");
        CHECK(!p.ok && has(p.error, "busy: keyed"));
    }

    // ---- a revoke answered busy is retried until the controller revokes it
    {
        Rig r;
        GaleKey::Held h;
        CHECK(r.take("auto_qsl", h));
        CHECK(r.gk->grant(h).ok && r.link->granted("auto_qsl"));
        r.link->set_busy("revoke", 3);
        GaleKeyReply v = r.gk->revoke("auto_qsl", "turned off by the operator");
        CHECK(v.ok && !r.gk->standing_on("auto_qsl") && !r.link->granted("auto_qsl"));
        CHECK(r.link->acked("revoke") == 1);
    }

    // ---- EMCON's revoke-every-grant under a long key: never given up, shown
    // once it has been refused past gale-key's longest key, and done when the
    // key is down.
    {
        Rig r;
        GaleKey::Held h;
        CHECK(r.take("machine", h));
        CHECK(r.gk->grant(h).ok && r.link->granted("machine"));
        r.link->set_always("revoke", true);
        r.link->on_busy = [&r] { r.now = r.now + 5; };
        GaleKeyReply v = r.gk->revoke("all", "EMCON on");
        CHECK(!v.ok && r.gk->standing().empty() && r.link->granted("machine"));
        CHECK(v.pending && has(v.reason, "busy: keyed"));
        CHECK(wait_for([&] { return has(r.log(), "standing all still not revoked"); }, 5000));
        auto w = r.gk->standing_waiting();
        CHECK(w.size() == 1 && w[0].what == "revoke" && w[0].mode == "all" && w[0].overdue && w[0].left_s < 0);
        r.link->set_always("revoke", false);
        CHECK(wait_for([&] { return !r.link->granted("machine"); }, 3000));
        CHECK(r.link->acked("revoke") == 1);
        CHECK(wait_for([&] { return has(r.log(), "the controller revoked it"); }, 2000));
        CHECK(r.gk->standing_waiting().empty());
    }

    // ---- a grant still waiting is dropped by a revoke of its mode: it never lands
    {
        Rig r;
        GaleKey::Held h;
        CHECK(r.take("routing", h));
        r.link->set_always("grant", true);
        CHECK(!r.gk->grant(h).ok);
        r.gk->revoke("all", "EMCON on");  // the grant is still answered busy: the revoke goes first
        r.link->set_always("grant", false);
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        CHECK(!r.gk->standing_on("routing") && !r.link->granted("routing"));
        CHECK(r.link->acked("grant") == 0 && r.gk->standing_waiting().empty());
        CHECK(has(r.log(), "the grant still being asked is dropped"));
    }

    return check::report("test_standing_busy");
}
