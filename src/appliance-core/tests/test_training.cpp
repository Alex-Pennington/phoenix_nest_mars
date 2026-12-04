// Training mode with more than one connection open (phoenix_nest_mars#3,
// carried asks).
//
// gale-web and the kiosk can each hold a connection while the operator turns
// training on, off or reloads it. Before this test, a call still running on
// the practice station while another connection turned training off found
// that station torn down under it, and the core crashed.
//
// Calls and data are made up.
#include "../src/api_server.h"
#include "../src/core.h"
#include "../src/json.h"
#include "../src/keys.h"
#include "../src/link_monitor.h"
#include "../src/loopback_modem.h"
#include "../src/ops.h"
#include "../src/station.h"
#include "../src/station_view.h"
#include "check.h"
#include "services_fixture.h"

#include <poll.h>
#include <sqlite3.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace pna;
namespace fs = std::filesystem;

static std::string line_of(std::initializer_list<std::pair<std::string, std::string>> kv) {
    std::string line = "{";
    bool first = true;
    for (auto& [k, v] : kv) {
        if (!first) line += ",";
        first = false;
        line += "\"" + k + "\":\"" + v + "\"";
    }
    return line + "}";
}
static JsonValue call(Core& c, std::initializer_list<std::pair<std::string, std::string>> kv) {
    JsonValue v;
    parse_json(ApiServer::handle(c, line_of(kv)), v);
    return v;
}
static bool ok(const JsonValue& v) {
    const JsonValue* o = v.get("ok");
    return o && o->type == JsonValue::Type::Bool && o->b;
}

struct Station {
    std::unique_ptr<Core> core;
    LoopbackModem* far = nullptr;
    std::unique_ptr<LoopbackModem> far_owner;
    std::atomic<size_t> heard{0};
};

static void make_station(const fs::path& dir, Station& s, const std::string& scanner_socket = "") {
    std::string base = (dir / "STA-T").string();
    auto radio = std::make_unique<LoopbackModem>(0);
    s.far_owner = std::make_unique<LoopbackModem>(0);
    LoopbackModem::connect(*radio, *s.far_owner);
    s.far = s.far_owner.get();
    s.far->start({[&s](const std::string& b) { s.heard += b.size(); }, nullptr, nullptr, nullptr});
    CoreConfig cfg{"STA-T", base + ".db", 3, 1, true};
    cfg.rx_service = "mars";  // a channel-less test link: MARS traffic
    s.core = std::make_unique<Core>(cfg, std::move(radio));
    s.core->set_services(test_services());
    auto kr = std::make_shared<keys::Keyring>(base + ".keys");
    std::string err;
    kr->load(&err);
    s.core->set_keyring(kr);
    s.core->set_ops(std::make_shared<Ops>("STA-T", base + ".db"));
    auto id = std::make_shared<station::Identity>();
    CHECK(station::make_identity("STA-T", static_cast<int64_t>(std::time(nullptr)), *id, &err) &&
          station::save_identity(base + ".id", *id, &err));
    s.core->set_identity(id, base + ".id");
    if (!scanner_socket.empty()) s.core->set_link_monitor(std::make_shared<LinkMonitor>(scanner_socket, 200));
    s.core->start();
}

// Other connections keep calling while one turns training on, off and
// reloads it. Nothing may crash, and every reply must be a whole one.
static void toggle_with_others_open(Station& s) {
    Core& core = *s.core;
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "Y"}})));  // fills the practice store once
    // Training never writes the station's own files (asks 33, 34).
    {
        JsonValue r = call(core, {{"cmd", "settings_set"}, {"key", "world"}, {"value", "mars"}});
        CHECK(!ok(r) && r.get("error") && r.get("error")->s.find("training") != std::string::npos);
    }
    // Ask 39: identity_set in training checks the addresses and writes
    // nothing: the amateur address file is the whole box's.
    {
        // The one service whose table names an identity file (the fixture's amateur).
        const fs::path own = fs::path(sv::paths().gale_dir) / "amateur/own_address.txt";
        fs::create_directories(own.parent_path());
        { std::ofstream f(own); f << "K0TEST\n"; }
        JsonValue r = call(core, {{"cmd", "identity_set"}, {"addresses", "n0call, N0CALL@"}});
        CHECK(ok(r) && r.get("written") && !r.get("written")->b && r.get("training") && r.get("training")->b);
        CHECK(r.get("addresses") && r.get("addresses")->arr.size() == 2);
        r = call(core, {{"cmd", "identity_set"}, {"addresses", "N0CALL/P"}});
        CHECK(!ok(r));  // checked as the real call checks
        std::ifstream f(own);
        std::string body((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        CHECK(body == "K0TEST\n");
    }
    std::atomic<bool> run{true};
    std::atomic<long> calls{0}, bad{0};
    std::vector<std::thread> others;
    for (int i = 0; i < 3; ++i)
        others.emplace_back([&, i] {
            const char* cmds[] = {"status", "list", "pending"};
            while (run) {
                JsonValue r = call(core, {{"cmd", cmds[i % 3]}});
                if (!r.is_object() || !r.get("ok")) ++bad;
                ++calls;
                // Keep polling across transitions without a tight loop
                // competing for CPU time with the thread doing the toggle.
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
    // Exercise the same transitions even if starting a practice station
    // takes longer on a loaded host.
    for (int i = 0; i < 5; ++i) {
        CHECK(ok(call(core, {{"cmd", "training"}, {"on", "N"}})));
        CHECK(ok(call(core, {{"cmd", "training"}, {"on", "Y"}})));
    }
    CHECK(ok(call(core, {{"cmd", "training"}, {"reload", "Y"}})));
    run = false;
    for (auto& t : others) t.join();
    std::cerr << "  " << calls.load() << " calls from other connections\n";
    CHECK(calls.load() > 0 && bad.load() == 0);
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "N"}})));
}

static std::string str(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x && x->type == JsonValue::Type::String ? x->s : std::string();
}

// Every reply names its store; a front end that expected the other store is
// refused and nothing is done (phoenix_nest_mars#3, per-connection training).
static void store_mode(Station& s) {
    Core& core = *s.core;
    JsonValue st = call(core, {{"cmd", "status"}});
    CHECK(ok(st) && str(st, "store_mode") == "real");
    CHECK(ok(call(core, {{"cmd", "status"}, {"expect_store", "real"}})));
    JsonValue bad = call(core, {{"cmd", "status"}, {"expect_store", "sideways"}});
    CHECK(!ok(bad) && str(bad, "store_mode") == "real");
    // Another connection turns training on.
    JsonValue on = call(core, {{"cmd", "training"}, {"on", "Y"}});
    CHECK(ok(on) && str(on, "store_mode") == "training");
    // This one still thinks it is on the real store: its send is refused.
    const size_t real_before = core.list(1000).size();
    JsonValue r = call(core, {{"cmd", "send"}, {"service", "mars"}, {"to", "STA-X"}, {"body", "MEANT FOR THE AIR"}, {"expect_store", "real"}});
    CHECK(!ok(r) && str(r, "store_mode") == "training");
    CHECK(r.get("store_mismatch") && r.get("store_mismatch")->b);
    CHECK(core.list(1000).size() == real_before);
    JsonValue tl = call(core, {{"cmd", "list"}, {"expect_store", "training"}});
    CHECK(ok(tl) && str(tl, "store_mode") == "training");
    // Guide replies too.
    CHECK(str(call(core, {{"cmd", "status"}}), "store_mode") == "training");
    JsonValue off = call(core, {{"cmd", "training"}, {"on", "N"}});
    CHECK(ok(off) && str(off, "store_mode") == "real");
    r = call(core, {{"cmd", "list"}, {"expect_store", "training"}});
    CHECK(!ok(r) && str(r, "store_mode") == "real");
}

static long long num(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x && x->type == JsonValue::Type::Number ? static_cast<long long>(x->n) : -1;
}

// The expect_store stamp is checked and then taken off the request: handlers
// that take every field they're sent never see it (phoenix_nest_mars#3, the
// defect gale-web's real-core run found at 80f5721).
static void stamp_not_passed_on(Station& s) {
    Core& core = *s.core;
    // bbs_set treats every field but cmd and suffix as a setting.
    JsonValue r = call(core, {{"cmd", "bbs_set"}, {"purge_days", "45"}, {"expect_store", "real"}});
    CHECK(ok(r) && str(r, "store_mode") == "real");
    CHECK(num(call(core, {{"cmd", "bbs_get"}}), "purge_days") == 45);
    // A stamp for the other store is still refused, and nothing changes.
    r = call(core, {{"cmd", "bbs_set"}, {"purge_days", "46"}, {"expect_store", "training"}});
    CHECK(!ok(r) && r.get("store_mismatch") && r.get("store_mismatch")->b);
    CHECK(num(call(core, {{"cmd", "bbs_get"}}), "purge_days") == 45);
    // A bad stamp is refused as before.
    r = call(core, {{"cmd", "bbs_set"}, {"purge_days", "46"}, {"expect_store", "sideways"}});
    CHECK(!ok(r) && num(call(core, {{"cmd", "bbs_get"}}), "purge_days") == 45);
    // An empty stamp is no stamp: the call runs, and doesn't see the field.
    CHECK(ok(call(core, {{"cmd", "bbs_set"}, {"purge_days", "44"}, {"expect_store", ""}})));
    CHECK(num(call(core, {{"cmd", "bbs_get"}}), "purge_days") == 44);
    // Stamped for training while training is on: the practice station takes it,
    // and the real settings stay as they were.
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "Y"}})));
    r = call(core, {{"cmd", "bbs_set"}, {"purge_days", "47"}, {"expect_store", "training"}});
    CHECK(ok(r) && str(r, "store_mode") == "training");
    CHECK(num(call(core, {{"cmd", "bbs_get"}, {"expect_store", "training"}}), "purge_days") == 47);
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "N"}})));
    CHECK(num(call(core, {{"cmd", "bbs_get"}}), "purge_days") == 44);
    // A compose draft takes every field it's sent: the stamp isn't one of them.
    r = call(core, {{"cmd", "compose_check"}, {"template", "FREE_FORM"}, {"procedure", "ACP127_PLAINDRESS"},
                    {"prec", "R"}, {"to", "STA-X"}, {"text", "TEST"}, {"expect_store", "real"}});
    CHECK(ok(r));
    bool warned = false;
    if (const JsonValue* a = r.get("issues"))
        for (auto& i : a->arr) warned |= str(i, "field") == "expect_store";
    CHECK(!warned);
}

// Resend while training is on reaches the training store only: the real
// radio's far end hears nothing and the real store doesn't change
// (phoenix_nest_mars#3).
static void resend_in_training(Station& s) {
    Core& core = *s.core;
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const size_t heard_before = s.heard.load();
    auto real_rows = [&] {
        std::string all;
        for (auto& m : core.list(1000)) all += m.id + ":" + m.state + ":" + std::to_string(m.attempts) + ";";
        return all;
    };
    const std::string real_before = real_rows();
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "Y"}})));
    JsonValue in = call(core, {{"cmd", "list"}, {"dir", "in"}, {"include_processed", "Y"}});
    std::vector<std::string> ids;
    if (const JsonValue* a = in.get("messages"))
        for (auto& m : a->arr) ids.push_back(str(m, "id"));
    CHECK(!ids.empty());
    int tried = 0;
    for (size_t i = 0; i < ids.size() && i < 3; ++i) {
        JsonValue r = call(core, {{"cmd", "retransmit"}, {"service", "mars"}, {"id", ids[i]}, {"to", "STA-X"}, {"confirm", "Y"}});
        CHECK(str(r, "store_mode") == "training");
        tried += ok(r);
    }
    CHECK(tried > 0);
    // The out box's own resends, in training.
    JsonValue out = call(core, {{"cmd", "list"}});
    if (const JsonValue* a = out.get("messages"))
        for (auto& m : a->arr) call(core, {{"cmd", "requeue"}, {"id", str(m, "id")}});
    call(core, {{"cmd", "parts_queue_send"}, {"service", "mars"}, {"confirm", "Y"}});
    std::this_thread::sleep_for(std::chrono::seconds(2));
    CHECK(s.heard.load() == heard_before);  // 0 bytes on the real radio
    CHECK(real_rows() == real_before);      // the real store as it was
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "N"}})));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    CHECK(s.heard.load() == heard_before);
    CHECK(real_rows() == real_before);
}

// A scanner's control socket that answers every request with its status.
struct FakeScanner {
    int fd = -1;
    std::atomic<bool> run{true};
    std::thread t;
    explicit FakeScanner(const fs::path& p) {
        fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        std::strncpy(a.sun_path, p.c_str(), sizeof a.sun_path - 1);
        ::unlink(p.c_str());
        CHECK(p.string().size() < sizeof a.sun_path);
        CHECK(::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && ::listen(fd, 4) == 0);
        t = std::thread([this] {
            while (run) {
                pollfd q{fd, POLLIN, 0};
                if (::poll(&q, 1, 50) <= 0) continue;
                int c = ::accept(fd, nullptr, nullptr);
                if (c < 0) continue;
                char buf[256];
                (void)::recv(c, buf, sizeof buf, 0);
                const std::string out = "{\"ok\":true,\"state\":\"scan\",\"plan\":\"day\",\"engine\":true}\n";
                (void)::send(c, out.data(), out.size(), MSG_NOSIGNAL);
                ::close(c);
            }
        });
    }
    ~FakeScanner() {
        run = false;
        t.join();
        ::close(fd);
    }
};

// training_status counts the real station's written messages, and in training
// scanner_status shows the real station's scanner (the practice one has none).
static void real_written_and_scanner(const fs::path& dir) {
    FakeScanner scanner(dir / "scan.sock");
    Station s;
    make_station(dir, s, (dir / "scan.sock").string());
    CHECK(s.core->link_monitor() != nullptr);
    s.core->link_monitor()->poll_once();
    Core& core = *s.core;
    // A written message on the real station (not keyed yet), as the controller's link leaves it.
    {
        sqlite3* db = nullptr;
        CHECK(sqlite3_open((dir / "STA-T.db").string().c_str(), &db) == SQLITE_OK);
        sqlite3_busy_timeout(db, 2000);
        const std::string now = std::to_string(static_cast<long long>(std::time(nullptr)));
        CHECK(sqlite3_exec(db, ("INSERT INTO messages(id, direction, src, dst, prec, body, state, created_at, updated_at,"
                                " world) VALUES('STA-T-W1','out','STA-T','STA-B','R','WRITTEN','written'," + now + "," +
                                now + ",'mars')").c_str(),
                           nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(db);
    }
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "Y"}})));
    JsonValue ts = call(core, {{"cmd", "training_status"}});
    const JsonValue* real = ts.get("real");
    const JsonValue* w = real ? real->get("written") : nullptr;
    CHECK(w && w->type == JsonValue::Type::Number && w->n == 1);
    JsonValue sc = call(core, {{"cmd", "scanner_status"}});
    const JsonValue* src = sc.get("source");
    const JsonValue* tr = sc.get("training");
    if (str(sc, "view") != "scanning") std::cout << "  scanner_status in training: " << str(sc, "view") << "\n";
    CHECK(ok(sc) && src && src->type == JsonValue::Type::Bool && src->b);
    CHECK(str(sc, "view") == "scanning");
    CHECK(tr && tr->type == JsonValue::Type::Bool && tr->b);
    CHECK(ok(call(core, {{"cmd", "training"}, {"on", "N"}})));
    s.core->stop();
    s.far->stop();
}

int main() {
    fs::path dir = fs::temp_directory_path() / ("pna_training_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        sv::Paths p;
        p.gale_dir = (dir / "gale").string();
        sv::set_paths(p);
    }
    {
        Station s;
        make_station(dir, s);
        toggle_with_others_open(s);
        store_mode(s);
        stamp_not_passed_on(s);
        resend_in_training(s);
        s.core->stop();
        s.far->stop();
    }
    {
        fs::create_directories(dir / "w");
        real_written_and_scanner(dir / "w");
    }
    fs::remove_all(dir);
    return check::report("test_training");
}
