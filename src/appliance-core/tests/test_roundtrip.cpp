// The round-trip test through the core (docs/api.md, "Round-trip test";
// Application): roundtrip_status reads the harness's summaries and the unit's
// state, writes nothing and answers the same in training; roundtrip_start
// creates the trigger file, or is refused in the documented order with
// nothing written. Against a fake systemctl (a script in the scratch folder)
// and a fake station controller only: no real unit is asked or started.
// Every value here is made up.
#include "../src/api_roundtrip.h"
#include "../src/gale_key.h"
#include "radio_calls_fixture.h"

#include <sys/stat.h>

#include <algorithm>
#include <set>

using namespace rc;

namespace {

int g_checks = 0;
#define T(cond)          \
    do {                 \
        ++g_checks;      \
        CHECK(cond);     \
    } while (0)

// The controller's local socket: answers `steps` only.
class FakeController : public pna::GaleKeyLink {
public:
    std::string steps = R"({"ok":true,"dummy_load":{"ok":true,"why":""},"next":null,"held":null})";
    bool answer = true;
    std::atomic<int> asked{0};
    pna::GaleKeyReply call(const std::string& request) override { return call_within(request, 5000); }
    pna::GaleKeyReply call_within(const std::string& request, int) override {
        pna::GaleKeyReply r;
        r.reached = true;
        if (request.find("\"cmd\":\"steps\"") != std::string::npos) ++asked;
        if (!answer) {
            r.reason = "the controller didn't answer";
            return r;
        }
        r.answered = pna::parse_json(steps, r.body);
        auto ok = r.body.get("ok");
        r.ok = ok && ok->type == pna::JsonValue::Type::Bool && ok->b;
        r.reason = str(r.body, "reason");
        return r;
    }
    std::string where() const override { return "fake"; }
};

// Every file under a folder, with its size, so "writes nothing" can be seen.
std::set<std::string> listing(const fs::path& d) {
    std::set<std::string> out;
    std::error_code ec;
    if (!fs::exists(fs::symlink_status(d, ec))) return out;
    for (auto it = fs::recursive_directory_iterator(d, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const auto st = fs::symlink_status(it->path(), ec);
        out.insert(it->path().string() + (fs::is_regular_file(st) ? ":" + std::to_string(fs::file_size(it->path(), ec)) : ""));
    }
    return out;
}

// A reply less the store_mode mark the API server puts on every reply.
std::string without_store_mode(std::string r) {
    for (const char* m : {R"(,"store_mode":"real")", R"(,"store_mode":"training")"}) {
        const size_t at = r.find(m);
        if (at != std::string::npos) r.erase(at, std::string(m).size());
    }
    return r;
}

std::string err_of(const pna::JsonValue& v) { return str(v, "error"); }
bool is_null(const pna::JsonValue& v, const std::string& k) {
    auto x = v.get(k);
    return x && x->type == pna::JsonValue::Type::Null;
}

}  // namespace

int main() {
    Scratch s("pna_rt");
    const fs::path rt = s.dir / "rt";              // --roundtrip-dir
    const fs::path run = s.dir / "run";            // the trigger's directory
    const fs::path trig = run / "start";           // --roundtrip-trigger
    const fs::path fake = s.dir / "fake";          // the fake systemctl's folder
    fs::create_directories(rt);
    fs::create_directories(run);
    fs::create_directories(fake);

    // The fake systemctl: records its argv, answers by `mode`; "activating"
    // while the trigger is there (the path unit took it), else `state`.
    const fs::path sc = fake / "systemctl";
    write(sc, "#!/bin/sh\n"
              "d=$(dirname \"$0\")\n"
              "echo \"$@\" >> \"$d/args\"\n"
              "case \"$(cat \"$d/mode\" 2>/dev/null)\" in\n"
              "  hang) exec sleep 10 ;;\n"
              "  fail) echo 'Failed to connect to bus' >&2; exit 1 ;;\n"
              "  junk) echo 'NOT A STATE' ;;\n"
              "  empty) ;;\n"
              "  long) echo aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa ;;\n"
              "  *) if [ -f \"" + trig.string() + "\" ]; then echo activating; else cat \"$d/state\"; fi ;;\n"
              "esac\n");
    fs::permissions(sc, fs::perms::owner_all);
    auto set_state = [&](const std::string& st) { write(fake / "state", st + "\n"); };
    auto set_mode = [&](const std::string& m) { write(fake / "mode", m + "\n"); };
    set_state("inactive");
    set_mode("normal");

    pna::RoundtripConfig cfg;
    T(cfg.dir == "/var/lib/gale-roundtrip" && cfg.trigger == "/run/gale-roundtrip/start" &&
      cfg.systemctl == "/usr/bin/systemctl");
    cfg.dir = rt.string();
    cfg.trigger = trig.string();
    cfg.systemctl = sc.string();
    cfg.systemctl_ms = 1000;
    pna::set_roundtrip_config(cfg);

    auto core = make_core(s.dir, "STA-A");
    core->start();

    // ---- Status: no summaries yet.
    {
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"roundtrip_status"})"));
        T(okv(v) && str(v, "dir") == rt.string() && str(v, "unit") == "inactive" && !has(v, "unit_why"));
        T(is_null(v, "preflight") && str(v, "preflight_why") == "no run yet");
        T(is_null(v, "last") && str(v, "last_why") == "no run yet");
        // systemctl was asked with a fixed argv.
        std::ifstream in(fake / "args");
        std::string line;
        std::getline(in, line);
        T(line == "show -p ActiveState --value gale-roundtrip.service");
    }

    // ---- Status: files present, scrubbed.
    {
        write(rt / "preflight.json",
              R"({"run_id":"20261130T101500Z","tier":"T3","result":"pass","started":"20261130T101400Z",)"
              R"("ended":"20261130T101500Z","first_failure":null,"extra":"x"})");
        write(rt / "preflight.txt", "PASS PREFLIGHT (10 s)\nPASS SETUP (13 s)\n");
        write(rt / "last.json",
              R"({"run_id":"20261130T102000Z","tier":7,"result":"fail","started":"on 14.109 MHz",)"
              R"("first_failure":{"phase":"LEG1","reason":"tuned 7.0735","n":3,"why":"bad\u0001byte"}})");
        write(rt / "last.txt", "FAIL stage3 T3\nfirst failure: LEG1 at 14.109 MHz\n  reason: gone\n");
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"roundtrip_status"})"));
        T(okv(v) && !has(v, "preflight_why") && !has(v, "last_why"));
        const pna::JsonValue& p = sub(v, "preflight");
        T(str(p, "run_id") == "20261130T101500Z" && str(p, "tier") == "T3" && str(p, "result") == "pass" &&
          str(p, "started") == "20261130T101400Z" && str(p, "ended") == "20261130T101500Z");
        T(is_null(p, "first_failure") && !has(p, "extra"));
        T(str(p, "text") == "PASS PREFLIGHT (10 s)\nPASS SETUP (13 s)\n");
        const pna::JsonValue& l = sub(v, "last");
        T(is_null(l, "tier") && is_null(l, "ended"));        // not a string; missing
        T(contains(str(l, "started"), "not shown"));          // named a frequency
        const pna::JsonValue& ff = sub(l, "first_failure");
        T(ff.is_object() && str(ff, "phase") == "LEG1" && contains(str(ff, "reason"), "not shown") &&
          nm(ff, "n") == 3 && str(ff, "why") == "bad?byte");
        const std::string t = str(l, "text");
        T(t.rfind("FAIL stage3 T3\n", 0) == 0 && !contains(t, "14.109") && contains(t, "not shown") &&
          contains(t, "\n  reason: gone\n"));
    }

    // ---- Status: missing .txt, oversize, bad JSON, not a plain file.
    {
        fs::remove(rt / "preflight.txt");
        write(rt / "last.json", std::string(17 * 1024, ' ') + "{}");
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"roundtrip_status"})"));
        T(okv(v) && is_null(v, "preflight") && str(v, "preflight_why") == "preflight.txt is missing");
        T(is_null(v, "last") && str(v, "last_why") == "last.json is over 16 KB");

        // Exactly 16 KB is read; one byte more is not.
        std::string body = R"({"run_id":"R1"})";
        write(rt / "last.json", body + std::string(16 * 1024 - body.size(), ' '));
        write(rt / "last.txt", "ok\n");
        v = parsed(api(*core, R"({"cmd":"roundtrip_status"})"));
        T(str(sub(v, "last"), "run_id") == "R1" && !has(v, "last_why"));
        write(rt / "last.txt", std::string(16 * 1024 + 1, 'a'));
        v = parsed(api(*core, R"({"cmd":"roundtrip_status"})"));
        T(is_null(v, "last") && str(v, "last_why") == "last.txt is over 16 KB");

        write(rt / "preflight.txt", "x\n");
        write(rt / "preflight.json", "{\"run_id\":");
        write(rt / "last.json", "[1,2]");
        write(rt / "last.txt", "ok\n");
        v = parsed(api(*core, R"({"cmd":"roundtrip_status"})"));
        T(is_null(v, "preflight") && str(v, "preflight_why") == "preflight.json is not a JSON object");
        T(is_null(v, "last") && str(v, "last_why") == "last.json is not a JSON object");

        // A FIFO in its place is not opened for reading, so it can't hold the call.
        fs::remove(rt / "last.json");
        T(::mkfifo((rt / "last.json").c_str(), 0644) == 0);
        v = parsed(api(*core, R"({"cmd":"roundtrip_status"})"));
        T(is_null(v, "last") && str(v, "last_why") == "last.json is not a plain file");
        fs::remove(rt / "last.json");
        fs::create_directories(rt / "last.json");
        v = parsed(api(*core, R"({"cmd":"roundtrip_status"})"));
        T(is_null(v, "last") && str(v, "last_why") == "last.json is not a plain file");
        fs::remove(rt / "last.json");
    }

    // ---- Status: the unit's states, and systemd not answering.
    {
        for (const char* st : {"active", "inactive", "failed", "activating", "deactivating"}) {
            set_state(st);
            pna::JsonValue v = parsed(api(*core, R"({"cmd":"roundtrip_status"})"));
            T(okv(v) && str(v, "unit") == st && !has(v, "unit_why"));
        }
        set_state("inactive");
        set_mode("fail");
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"roundtrip_status"})"));
        T(okv(v) && is_null(v, "unit") && str(v, "unit_why") == "systemctl show exited 1: Failed to connect to bus");
        set_mode("junk");
        v = parsed(api(*core, R"({"cmd":"roundtrip_status"})"));
        T(is_null(v, "unit") && str(v, "unit_why") == "systemctl show gave no state");
        for (const char* m : {"empty", "long"}) {
            set_mode(m);
            v = parsed(api(*core, R"({"cmd":"roundtrip_status"})"));
            T(is_null(v, "unit") && str(v, "unit_why") == "systemctl show gave no state");
        }
        set_mode("hang");
        const auto t0 = std::chrono::steady_clock::now();
        v = parsed(api(*core, R"({"cmd":"roundtrip_status"})"));
        const auto took = std::chrono::steady_clock::now() - t0;
        T(is_null(v, "unit") && str(v, "unit_why") == "systemd did not answer within 1 s");
        T(took < std::chrono::seconds(3));
        set_mode("normal");
        pna::RoundtripConfig none = cfg;
        none.systemctl = (fake / "no-such-systemctl").string();
        pna::set_roundtrip_config(none);
        v = parsed(api(*core, R"({"cmd":"roundtrip_status"})"));
        T(okv(v) && is_null(v, "unit") && contains(str(v, "unit_why"), "systemctl can't be run"));
        pna::set_roundtrip_config(cfg);
    }

    // ---- Status writes nothing, and answers the same in training.
    {
        write(rt / "preflight.json", R"({"run_id":"R2","tier":"T3","result":"pass"})");
        write(rt / "preflight.txt", "PASS\n");
        const auto before_rt = listing(rt), before_run = listing(run);
        const std::string plain = api(*core, R"({"cmd":"roundtrip_status"})");
        T(okv(parsed(api(*core, R"({"cmd":"training","on":"Y"})"))));
        const std::string tr = api(*core, R"({"cmd":"roundtrip_status"})");
        // The same answer: only the marks every reply carries in training differ.
        T(contains(plain, R"(,"store_mode":"real"})") && contains(tr, R"(,"store_mode":"training"})"));
        T(without_store_mode(tr) == "{\"training\":true," + without_store_mode(plain).substr(1));
        T(okv(parsed(api(*core, R"({"cmd":"training","on":"N"})"))));
        T(listing(rt) == before_rt && listing(run) == before_run);
    }

    // ---- Start, refused in order, nothing written.
    auto start = [&](const std::string& confirm = "Y") {
        return parsed(api(*core, confirm.empty() ? std::string(R"({"cmd":"roundtrip_start"})")
                                                 : R"({"cmd":"roundtrip_start","confirm":")" + confirm + "\"}"));
    };
    auto nothing_written = [&](const std::set<std::string>& before) { return listing(run) == before && !fs::exists(fs::symlink_status(trig)); };
    {
        const auto before = listing(run);
        // No controller set up: the dummy load can't be read.
        pna::JsonValue v = start();
        T(!okv(v) && err_of(v) == "the dummy load's confirmation can't be read: no station controller is set up "
                                  "for this station (controller-socket): no step is taken");
        T(nothing_written(before));

        auto ctl = std::make_shared<FakeController>();
        core->set_gale_key(std::make_shared<pna::GaleKey>(ctl, (s.dir / "outbox").string()));

        // 1. confirm: before anything else, training included.
        for (const char* c : {"", "N", "y", "yes", "YES"}) {
            v = start(c);
            T(!okv(v) && err_of(v) == pna::kRoundtripNoConfirm);
        }
        T(ctl->asked == 0 && nothing_written(before));

        // 2. training: before EMCON and the steps; with "training":true.
        T(okv(parsed(api(*core, R"({"cmd":"emcon","on":"Y"})"))));
        T(okv(parsed(api(*core, R"({"cmd":"training","on":"Y"})"))));
        v = start("");
        T(!okv(v) && err_of(v) == pna::kRoundtripNoConfirm && bl(v, "training"));
        v = start();
        T(!okv(v) && err_of(v) == pna::kRoundtripTraining && bl(v, "training"));
        T(okv(parsed(api(*core, R"({"cmd":"training","on":"N"})"))));

        // 3. EMCON: before the steps are read.
        ctl->steps = R"({"ok":true,"dummy_load":{"ok":false,"why":"not confirmed"}})";
        v = start();
        T(!okv(v) && err_of(v) == pna::kRoundtripEmcon && ctl->asked == 0);
        T(okv(parsed(api(*core, R"({"cmd":"emcon","on":"N"})"))));

        // 4. The dummy load: not confirmed, missing, or not true; steps unreadable.
        set_state("active");  // the unit's state comes after it
        for (const char* st : {R"({"ok":true,"dummy_load":{"ok":false,"why":"not confirmed"}})",
                               R"({"ok":true})", R"({"ok":true,"dummy_load":{"ok":"true"}})",
                               R"({"ok":true,"dummy_load":true})"}) {
            ctl->steps = st;
            v = start();
            T(!okv(v) && err_of(v) == pna::kRoundtripNotConfirmed);
        }
        T(ctl->asked == 4);
        ctl->steps = R"({"ok":false,"reason":"the radio table can't be read"})";
        v = start();
        T(!okv(v) && err_of(v) == "the dummy load's confirmation can't be read: the station controller: the radio "
                                  "table can't be read");
        ctl->answer = false;
        v = start();
        T(!okv(v) && contains(err_of(v), "the dummy load's confirmation can't be read: the station controller isn't answering"));
        ctl->answer = true;
        T(nothing_written(before));

        // 5. The unit: activating or active is running; systemd silent refuses.
        ctl->steps = R"({"ok":true,"dummy_load":{"ok":true,"why":""}})";
        fs::remove(run);  // no trigger directory too: the unit's state comes first
        for (const char* st : {"activating", "active"}) {
            set_state(st);
            v = start();
            T(!okv(v) && err_of(v) == pna::kRoundtripRunning);
        }
        set_state("inactive");
        set_mode("fail");
        v = start();
        T(!okv(v) && err_of(v) == "the round-trip unit's state can't be read: systemctl show exited 1: Failed to "
                                  "connect to bus");
        set_mode("hang");
        v = start();
        T(!okv(v) && err_of(v) == "the round-trip unit's state can't be read: systemd did not answer within 1 s");
        set_mode("normal");

        // 6. No trigger directory: this station has no round-trip unit.
        v = start();
        T(!okv(v) && err_of(v) == pna::kRoundtripNoUnit);
        T(!fs::exists(run));
        fs::create_directories(run);
    }

    // ---- A symbolic link, or a folder, at the trigger path is refused.
    {
        const fs::path target = s.dir / "elsewhere";
        fs::create_symlink(target, trig);
        const auto before = listing(run);
        pna::JsonValue v = start();
        T(!okv(v) && err_of(v) == "the round-trip trigger " + trig.string() + " is not a plain file: nothing is written");
        T(!fs::exists(target) && fs::is_symlink(fs::symlink_status(trig)) && listing(run) == before);
        fs::remove(trig);
        fs::create_directories(trig);
        v = start();
        T(!okv(v) && contains(err_of(v), "is not a plain file"));
        fs::remove(trig);
    }

    // ---- Success writes the trigger; then the unit is running and a second start is refused.
    {
        set_state("inactive");
        const std::string raw = api(*core, R"({"cmd":"roundtrip_start","confirm":"Y"})");
        T(without_store_mode(raw) == R"({"ok":true,"unit":"activating"})");
        pna::JsonValue v;
        // The start wrote the trigger: a plain file, nothing else left in its folder.
        T(fs::is_regular_file(fs::symlink_status(trig)));
        T(listing(run).size() == 1);
        struct stat st {};
        T(::lstat(trig.c_str(), &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777 & ~0644) == 0);
        // The path unit took it: the fake now says activating.
        v = parsed(api(*core, R"({"cmd":"roundtrip_status"})"));
        T(str(v, "unit") == "activating");
        v = start();
        T(!okv(v) && err_of(v) == pna::kRoundtripRunning);
        // The run ends (ExecStartPre removed the trigger), and the unit is active a while: still refused.
        fs::remove(trig);
        set_state("active");
        v = start();
        T(!okv(v) && err_of(v) == pna::kRoundtripRunning && !fs::exists(trig));
        // Done: inactive or failed, it starts again.
        set_state("failed");
        v = start();
        T(okv(v) && fs::is_regular_file(fs::symlink_status(trig)) && listing(run).size() == 1);
    }

    core->stop();
    std::cout << "test_roundtrip: " << g_checks << " checks\n";
    return check::report("test_roundtrip");
}
