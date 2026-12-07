// Each service's address, end to end (docs/api.md, Services, "Each service's
// address on a send"; core.cpp, submit: the source is the service's own
// address, never a station-wide one). Test stations mirror the real shapes,
// with made-up calls and addresses:
//   - A, the two-service station: amateur and MARS, each with an address of
//     its own, and a call that differs from both;
//   - its peers, one-service stations whose call is their address: one in
//     MARS, one in amateur.
// Both ways in each service, the message goes out under the sender's address
// there, the far station takes it as its own, the far station's ACK and its
// operator's QSL receipt come back from the far station's address in that
// service, and the sender matches each one:
//   - MARS, framed (PNA1): the message, its frame ACK, the receipt;
//   - MARS, CP chat (plain): the chat and CP's ack|ID;
//   - amateur, plain ACP 127: the message and the receipt (amateur sends no
//     automatic ACKs).
// A never answers under its call: nor does its BBS machine answer a command
// sent to its MARS address, nor does its orderwire go out under the call. An
// orderwire in a service with no address of its own is refused.
#include "../src/api_server.h"
#include "../src/bbs.h"
#include "../src/core.h"
#include "../src/json.h"
#include "../src/loopback_modem.h"
#include "check.h"
#include "services_fixture.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <thread>
#include <unistd.h>

using namespace pna;
namespace fs = std::filesystem;

static bool wait_for(const std::function<bool()>& cond, int ms = 10000) {
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (cond()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return cond();
}

static JsonValue call(Core& c, std::initializer_list<std::pair<std::string, std::string>> kv) {
    std::string line = "{";
    bool first = true;
    for (auto& [k, v] : kv) {
        if (!first) line += ",";
        first = false;
        line += "\"" + k + "\":\"" + v + "\"";
    }
    line += "}";
    JsonValue out;
    parse_json(ApiServer::handle(c, line), out);
    return out;
}
static bool flag(const JsonValue& v, const char* k) {
    const JsonValue* o = v.get(k);
    return o && o->type == JsonValue::Type::Bool && o->b;
}
static std::string str(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x && x->type == JsonValue::Type::String ? x->s : "";
}
static bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }
static JsonValue msg(Core& c, const std::string& id) {
    JsonValue g = call(c, {{"cmd", "get"}, {"id", id}});
    const JsonValue* a = g.get("messages");
    return a && a->is_array() && !a->arr.empty() ? a->arr[0] : JsonValue();
}
static std::string state_of(Core& c, const std::string& id) {
    auto m = c.get(id);
    return m ? m->state : "";
}
static bool logged(Core& c, const std::string& part) {
    for (auto& ev : c.events(0, 100000))
        if (has(ev.text, part)) return true;
    return false;
}
static void dump(const char* who, Core& c) {
    for (auto& ev : c.events(0, 100000)) std::cerr << "  " << who << " " << ev.msg_id << ": " << ev.text << "\n";
}

static std::string acp127(const std::string& to, const std::string& de, const std::string& serial,
                          const std::string& text) {
    return "VZCZC\r\nRR " + to + " DE " + de + " #" + serial + " 3331200\r\nR 291200Z NOV 2099\r\nFM " + de + "\r\nTO " +
           to + "\r\nBT\r\nUNCLAS\r\n" + text + "\r\nBT\r\nNNNN\r\n";
}

// A copy of the fixture tables named in `only` (all when empty), mode 0644 as
// the loader wants. mars_identity: the MARS table names an identity file, so
// MARS has an address of its own; else MARS's address is the station's call.
static std::shared_ptr<const Services> tables_in(const fs::path& dir, const std::vector<std::string>& only,
                                                 bool mars_identity) {
    fs::create_directories(dir);
    for (auto& e : fs::directory_iterator(test_services_source_dir())) {
        if (e.path().extension() != ".json") continue;
        const std::string stem = e.path().stem().string();
        if (!only.empty() && std::find(only.begin(), only.end(), stem) == only.end()) continue;
        std::ifstream in(e.path());
        std::stringstream ss;
        ss << in.rdbuf();
        std::string t = ss.str();
        if (stem == "mars" && mars_identity) {
            const std::string from = "\"identity_file\": null", to = "\"identity_file\": \"mars/own_address.txt\"";
            size_t p = t.find(from);
            CHECK(p != std::string::npos);
            if (p != std::string::npos) t.replace(p, from.size(), to);
        }
        const fs::path out = dir / e.path().filename();
        std::ofstream(out) << t;
        fs::permissions(out, fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read |
                                 fs::perms::others_read);
    }
    Services::Options o;
    o.require_root = false;
    std::vector<std::string> refused;
    auto s = std::shared_ptr<const Services>(Services::load(dir.string(), o, &refused));
    for (auto& r : refused) std::cerr << "  table refused: " << r << "\n";
    return s;
}

// A station: its call, and its own address file per service (none: the call).
struct Station {
    std::string call;
    std::map<std::string, std::string> own;
};
// The two-service station: neither address is its call.
static const Station kA{"TEST-RXA", {{"amateur", "TEST-AMA"}, {"mars", "TEST-MRA"}}};
// One-service peers: the call is the address.
static const Station kM{"TEST-MRB", {}};                          // MARS: its table names no identity file
static const Station kH{"TEST-AMB", {{"amateur", "TEST-AMB"}}};  // amateur: its identity file holds the call

static CoreConfig config(const fs::path& dir, const Station& s, const std::string& rx_service) {
    CoreConfig c{s.call, (dir / (s.call + "-" + rx_service + ".db")).string(), 3, 1, true};
    c.rx_service = rx_service;
    c.ack_timeout_s = 2;
    c.ack_retries = 50;
    c.loose_quiet_s = 1;
    for (auto& [svc, addr] : s.own) {
        const fs::path own = dir / (s.call + "-" + svc + "-own.txt");
        std::ofstream(own) << addr << "\n";
        c.own_address_files[svc] = own.string();
    }
    return c;
}

// The operator at `at` presses K on a message in: the receipt goes from
// `addr`, its address in the message's service, and never names `call`
// unless that is the address. Returns the receipt's out id.
static std::string k_at(Core& at, const std::string& id, const std::string& addr, const std::string& own_call) {
    JsonValue q = call(at, {{"cmd", "qsl"}, {"id", id}, {"send", "Y"}});
    CHECK(flag(q, "sent") && !str(q, "out_id").empty());
    if (!flag(q, "sent")) std::cerr << "  qsl: " << str(q, "error") << str(q, "not_sent") << "\n";
    const std::string out = str(q, "out_id");
    auto r = at.get(out);
    CHECK(r && r->src == addr);
    CHECK(r && has(r->body, " DE " + addr + "-CM") && has(r->body, "/" + addr));
    if (own_call != addr) CHECK(r && !has(r->body, own_call));
    if (r) std::cerr << "  receipt from " << addr << ": " << r->body << "\n";
    return out;
}

// `from`'s message, receipted by `by` at `to`.
static void receipted(Core& from, Core& to, const std::string& id, const std::string& by) {
    const bool got = wait_for([&] { return flag(msg(from, id), "receipted"); });
    CHECK(got);
    if (!got) {
        dump("sender", from);
        dump("receiver", to);
    }
    const JsonValue m = msg(from, id);
    const JsonValue* r = m.get("receipt");
    CHECK(r && str(*r, "by") == by);
}

// `from` sends ACP 127 to `to_addr` from `from_addr` in `svc`; `to` takes it
// as its own. Returns {the out id, the id at the receiver}.
static std::pair<std::string, std::string> send_in(Core& from, Core& to, const std::string& svc,
                                                   const std::string& from_addr, const std::string& to_addr,
                                                   const std::string& serial, const std::string& text) {
    std::string e;
    const std::string id = from.submit(to_addr, 'R', acp127(to_addr, from_addr, serial, text), &e, SendOpts::in(svc));
    CHECK(!id.empty());
    if (id.empty()) std::cerr << "  submit " << text << ": " << e << "\n";
    CHECK(from.get(id) && from.get(id)->src == from_addr);
    std::string at;
    const bool came = wait_for([&] {
        for (auto& m : to.list(500))
            if (m.direction == "in" && has(m.body, text)) at = m.id;
        return !at.empty();
    });
    CHECK(came);
    auto in = to.get(at);
    CHECK(in && in->state == "received" && in->dst == to_addr);
    if (in && (in->state != "received" || in->dst != to_addr)) {
        std::cerr << "  " << text << " at the receiver: " << in->state << ", to " << in->dst << "\n";
        dump("receiver", to);
    }
    return {id, at};
}

int main() {
    fs::path dir = fs::temp_directory_path() / ("pna_ra_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    auto two = tables_in(dir / "svc-two", {}, true);
    auto mars_only = tables_in(dir / "svc-mars", {"mars"}, false);
    auto amateur_only = tables_in(dir / "svc-amateur", {"amateur"}, false);
    CHECK(two && two->find("mars") && two->find("amateur"));
    CHECK(mars_only && mars_only->find("mars") && !mars_only->find("amateur"));
    CHECK(amateur_only && amateur_only->find("amateur") && !amateur_only->find("mars"));
    if (!two || !mars_only || !amateur_only) return check::report("test_receipt_address");
    const std::string a_mars = kA.own.at("mars"), a_am = kA.own.at("amateur");
    std::string e;

    // ---- MARS: A and its one-service peer M ----
    {
        auto ma = std::make_unique<LoopbackModem>(0);
        auto mm = std::make_unique<LoopbackModem>(0);
        LoopbackModem::share({ma.get(), mm.get()});
        Core a(config(dir, kA, "mars"), std::move(ma));
        Core m(config(dir, kM, "mars"), std::move(mm));
        a.set_services(two);
        m.set_services(mars_only);
        // A: two services, two addresses, neither its call. M: its call.
        CHECK(a.service_address("mars") == a_mars && a.service_address("amateur") == a_am);
        CHECK(a_mars != kA.call && a_am != kA.call);
        CHECK(m.service_address("mars") == kM.call);
        a.start();
        m.start();

        // A sends framed: M's ACK and M's receipt come back, and A matches each.
        auto [a1, a1_at_m] = send_in(a, m, "mars", a_mars, kM.call, "0021", "MARS FROM A");
        CHECK(wait_for([&] { return state_of(a, a1) == "acked"; }));
        k_at(m, a1_at_m, kM.call, kM.call);
        receipted(a, m, a1, kM.call);

        // M sends framed to A's MARS address: A's ACK and A's receipt, from
        // that address, and M matches each.
        auto [m1, m1_at_a] = send_in(m, a, "mars", kM.call, a_mars, "0022", "MARS FROM M");
        const bool m1_acked = wait_for([&] { return state_of(m, m1) == "acked"; });
        CHECK(m1_acked);
        if (!m1_acked) dump("M", m);
        k_at(a, m1_at_a, a_mars, kA.call);
        receipted(m, a, m1, a_mars);

        // CP chat, plain both ways: each side's ack|ID comes back.
        CHECK(a.set_link_format(kM.call, "plain", &e) && m.set_link_format(a_mars, "plain", &e));
        JsonValue r = call(m, {{"cmd", "send_chat"}, {"service", "mars"}, {"call", a_mars}, {"station", kM.call},
                               {"text", "HOW COPY A"}, {"to_station", a_mars}});
        CHECK(flag(r, "ok") && str(r, "message").compare(0, 5, "chat|") == 0);
        const std::string mchat = str(r, "id");
        const bool mchat_acked = wait_for([&] { return state_of(m, mchat) == "acked"; });
        CHECK(mchat_acked);
        if (!mchat_acked) {
            dump("A", a);
            dump("M", m);
        }
        r = call(a, {{"cmd", "send_chat"}, {"service", "mars"}, {"call", kM.call}, {"station", a_mars},
                     {"text", "HOW COPY M"}, {"to_station", kM.call}});
        CHECK(flag(r, "ok"));
        const std::string achat = str(r, "id");
        CHECK(a.get(achat) && a.get(achat)->src == a_mars);
        CHECK(wait_for([&] { return state_of(a, achat) == "acked"; }));

        // A BBS machine command to A's MARS address with -CM: A's machine
        // takes it as its own and answers from that address, never the call.
        {
            bbs::Engine& bbs_a = bbs::engine(a);
            r = call(a, {{"cmd", "bbs_set"}, {"machine_mode", "true"}, {"commands_ct_only", "false"},
                         {"ack_delay_ms", "0"}, {"auto_per_hour", "120"}});
            CHECK(flag(r, "machine_mode"));
            const std::string cmd = a_mars + "-CM DE " + kM.call + " // VER // 1200Z K";
            CHECK(!m.submit(a_mars, 'R', cmd, &e, SendOpts::in("mars")).empty());
            std::string ans;
            const bool answered = wait_for([&] {
                bbs_a.pump();
                for (auto& x : a.list(500))
                    if (x.direction == "out" && x.dst == kM.call && has(x.body, bbs::kVersion)) ans = x.id;
                return !ans.empty();
            });
            CHECK(answered);
            if (!answered) dump("A", a);
            auto ar = a.get(ans);
            CHECK(ar && ar->src == a_mars);
            CHECK(ar && has(ar->body, "DE " + a_mars + "-CM") && !has(ar->body, kA.call));
            if (ar) std::cerr << "  machine answer: " << ar->body << "\n";
        }

        // An orderwire goes out under A's MARS address: in the service named,
        // and with none named, to ALL, in the service A receives in.
        r = call(a, {{"cmd", "orderwire"}, {"to", kM.call}, {"text", "QRV"}, {"service", "mars"}});
        CHECK(flag(r, "ok"));
        CHECK(logged(a, "orderwire to " + kM.call + " queued, from " + a_mars + " in the mars service"));
        r = call(a, {{"cmd", "orderwire"}, {"text", "QST QRV"}});
        CHECK(flag(r, "ok"));
        CHECK(logged(a, "orderwire to ALL queued, from " + a_mars + " in the mars service"));
        a.stop();
        m.stop();
    }

    // ---- amateur, plain ACP 127: A and its one-service peer H ----
    {
        auto ma = std::make_unique<LoopbackModem>(0);
        auto mh = std::make_unique<LoopbackModem>(0);
        LoopbackModem::share({ma.get(), mh.get()});
        Core a(config(dir, kA, "amateur"), std::move(ma));
        Core h(config(dir, kH, "amateur"), std::move(mh));
        a.set_services(two);
        h.set_services(amateur_only);
        CHECK(h.service_address("amateur") == kH.call);
        a.start();
        h.start();
        CHECK(a.set_link_format(kH.call, "plain", &e) && h.set_link_format(a_am, "plain", &e));

        // A sends: H's receipt comes back, and A matches it.
        auto [a1, a1_at_h] = send_in(a, h, "amateur", a_am, kH.call, "0031", "AMATEUR FROM A");
        k_at(h, a1_at_h, kH.call, kH.call);
        receipted(a, h, a1, kH.call);

        // H sends to A's amateur address: A takes it as its own, and its
        // receipt from that address is matched at H.
        auto [h1, h1_at_a] = send_in(h, a, "amateur", kH.call, a_am, "0032", "AMATEUR FROM H");
        k_at(a, h1_at_a, a_am, kA.call);
        receipted(h, a, h1, a_am);

        // An orderwire to ALL, no service named: the service A receives in,
        // from A's address there.
        JsonValue r = call(a, {{"cmd", "orderwire"}, {"text", "QST QRV"}});
        CHECK(flag(r, "ok"));
        CHECK(logged(a, "orderwire to ALL queued, from " + a_am + " in the amateur service"));
        a.stop();
        h.stop();
    }

    // ---- an orderwire in a service with no address of its own: refused ----
    {
        // Its identity file holds no address; the call never stands in.
        static const Station kX{"TEST-RXX", {{"amateur", ""}}};
        Core x(config(dir, kX, "amateur"), std::make_unique<LoopbackModem>(0));
        x.set_services(amateur_only);
        CHECK(x.service_address("amateur").empty());
        JsonValue r = call(x, {{"cmd", "orderwire"}, {"text", "QST QRV"}});
        CHECK(!flag(r, "ok") && has(str(r, "error"), "no address of its own"));
        if (flag(r, "ok")) std::cerr << "  orderwire with no address was taken\n";
    }

    fs::remove_all(dir);
    return check::report("test_receipt_address");
}
