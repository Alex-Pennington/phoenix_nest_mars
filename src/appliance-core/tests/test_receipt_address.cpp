// A service's address, end to end (docs/api.md, Services, "Each service's
// address on a send"; core.cpp, submit: the source is the service's own
// address, never a station-wide one). Test stations mirror the real shapes,
// amateur only, with made-up values:
//   - A: its amateur address is its call plus a digit;
//   - its peer H: its call is its amateur address.
// Both ways, framed and plain ACP 127: the message goes out under the
// sender's amateur address, the far station takes it as its own, and the far
// operator's QSL receipt comes back from the far station's amateur address
// and is matched by the sender. The amateur table allows no automatic ACKs:
// each frame ACK is refused by the table, on both stations.
#include "../src/api_server.h"
#include "../src/core.h"
#include "../src/json.h"
#include "../src/loopback_modem.h"
#include "check.h"
#include "services_fixture.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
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
static void dump(const char* who, Core& c) {
    for (auto& ev : c.events(0, 100000)) std::cerr << "  " << who << " " << ev.msg_id << ": " << ev.text << "\n";
}

static std::string acp127(const std::string& to, const std::string& de, const std::string& serial,
                          const std::string& text) {
    return "VZCZC\r\nRR " + to + " DE " + de + " #" + serial + " 3331200\r\nR 291200Z NOV 2099\r\nFM " + de + "\r\nTO " +
           to + "\r\nBT\r\nUNCLAS\r\n" + text + "\r\nBT\r\nNNNN\r\n";
}

// A copy of the shared fixture's amateur table, mode 0644 as the loader wants.
static std::shared_ptr<const Services> amateur_tables(const fs::path& dir) {
    fs::create_directories(dir);
    const fs::path out = dir / "amateur.json";
    fs::copy_file(test_services_source_dir() + "/amateur.json", out, fs::copy_options::overwrite_existing);
    fs::permissions(out, fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read | fs::perms::others_read);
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
// Made-up values. A: amateur address = call plus a digit.
static const std::string kCallA = "TEST-GA";
static const Station kA{kCallA, {{"amateur", kCallA + "1"}}};
// The peer: its call is its amateur address.
static const Station kH{"TEST-HA", {{"amateur", "TEST-HA"}}};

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
// `addr`, its address in the message's service, and never under the
// station's call unless that is the address. Returns the receipt's out id.
static std::string k_at(Core& at, const std::string& id, const std::string& addr, const std::string& own_call) {
    JsonValue q = call(at, {{"cmd", "qsl"}, {"id", id}, {"send", "Y"}});
    CHECK(flag(q, "sent") && !str(q, "out_id").empty());
    if (!flag(q, "sent")) std::cerr << "  qsl: " << str(q, "error") << str(q, "not_sent") << "\n";
    const std::string out = str(q, "out_id");
    auto r = at.get(out);
    CHECK(r && r->src == addr);
    CHECK(r && has(r->body, " DE " + addr + "-CM") && has(r->body, "/" + addr));
    // Never under the call, when the call is not the address (the address may
    // begin with the call).
    if (own_call != addr) CHECK(r && !has(r->body, " DE " + own_call + "-CM") && !has(r->body, "/" + own_call + " "));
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

// An in-box field of a message (get's `inbox` row).
static std::string inbox_field(Core& c, const std::string& id, const char* k) {
    JsonValue g = call(c, {{"cmd", "get"}, {"id", id}});
    const JsonValue* in = g.get("inbox");
    return in && in->is_array() && !in->arr.empty() ? str(in->arr[0], k) : "";
}

int main() {
    fs::path dir = fs::temp_directory_path() / ("pna_ra_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    auto tables = amateur_tables(dir / "svc");
    CHECK(tables && tables->find("amateur") && tables->all().size() == 1);
    if (!tables) return check::report("test_receipt_address");
    const std::string a_am = kA.own.at("amateur");
    std::string e;

    auto ma = std::make_unique<LoopbackModem>(0);
    auto mh = std::make_unique<LoopbackModem>(0);
    LoopbackModem::share({ma.get(), mh.get()});
    Core a(config(dir, kA, "amateur"), std::move(ma));
    Core h(config(dir, kH, "amateur"), std::move(mh));
    a.set_services(tables);
    h.set_services(tables);
    CHECK(a.service_address("amateur") == a_am && a_am != kCallA);
    CHECK(h.service_address("amateur") == kH.call);
    a.start();
    h.start();

    // Framed, A to H: H's frame ACK is the table's to refuse; H's receipt
    // comes back, and A matches it.
    auto [a1, a1_at_h] = send_in(a, h, "amateur", a_am, kH.call, "0011", "FRAMED FROM A");
    CHECK(wait_for([&] { return inbox_field(h, a1_at_h, "frame_ack") == "refused"; }));
    k_at(h, a1_at_h, kH.call, kH.call);
    receipted(a, h, a1, kH.call);

    // Framed, H to A's amateur address: A takes it as its own; A's frame ACK
    // is the table's to refuse; A's receipt, from its amateur address, is
    // matched at H.
    auto [h1, h1_at_a] = send_in(h, a, "amateur", kH.call, a_am, "0012", "FRAMED FROM H");
    CHECK(wait_for([&] { return inbox_field(a, h1_at_a, "frame_ack") == "refused"; }));
    k_at(a, h1_at_a, a_am, kCallA);
    receipted(h, a, h1, a_am);

    // retransmit's de may name A's amateur address.
    JsonValue rt = call(a, {{"cmd", "retransmit"}, {"id", h1_at_a}, {"to", kH.call}, {"de", a_am}, {"confirm", "Y"}});
    CHECK(flag(rt, "ok"));
    if (!flag(rt, "ok")) std::cerr << "  retransmit de: " << str(rt, "error") << "\n";

    // Plain ACP 127, both ways.
    CHECK(a.set_link_format(kH.call, "plain", &e) && h.set_link_format(a_am, "plain", &e));
    auto [a2, a2_at_h] = send_in(a, h, "amateur", a_am, kH.call, "0013", "PLAIN FROM A");
    k_at(h, a2_at_h, kH.call, kH.call);
    receipted(a, h, a2, kH.call);
    auto [h2, h2_at_a] = send_in(h, a, "amateur", kH.call, a_am, "0014", "PLAIN FROM H");
    CHECK(h2_at_a.rfind("PLAIN-", 0) == 0);
    k_at(a, h2_at_a, a_am, kCallA);
    receipted(h, a, h2, a_am);
    a.stop();
    h.stop();

    fs::remove_all(dir);
    return check::report("test_receipt_address");
}
