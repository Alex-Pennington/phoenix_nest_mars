// Rule IDs refer to docs/review/acp-routing-rules.md.
#include "../src/api_server.h"
#include "../src/bbs.h"
#include "../src/core.h"
#include "../src/frame.h"
#include "../src/json.h"
#include "../src/loopback_modem.h"
#include "../src/ops.h"
#include "../src/received.h"
#include "services_fixture.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <tuple>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>
#include <unistd.h>

using namespace pna;
namespace fs = std::filesystem;

namespace {
int failures = 0;

bool expect(bool result, const char* rule, const char* description) {
    if (!result) ++failures;
    std::cout << (result ? "PASS " : "FAIL ") << rule << " " << description << '\n';
    return result;
}

template<class Predicate>
bool eventually(Predicate ready, int timeout_ms = 10000) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    do {
        if (ready()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    } while (std::chrono::steady_clock::now() < until);
    return false;
}

JsonValue call(Core& core, std::initializer_list<std::pair<std::string, std::string>> args) {
    JsonWriter request;
    request.begin_object();
    for (const auto& [name, value] : args) request.field(name, value);
    request.end_object();
    JsonValue response;
    parse_json(ApiServer::handle(core, request.str()), response);
    return response;
}

std::string str(const JsonValue& row, const char* field) {
    const auto* value = row.get(field);
    return value && value->type == JsonValue::Type::String ? value->s : "";
}

bool flag(const JsonValue& row, const char* field) {
    const auto* value = row.get(field);
    return value && value->type == JsonValue::Type::Bool && value->b;
}

JsonValue detail(Core& core, const std::string& id, const char* array) {
    const auto result = call(core, {{"cmd", "get"}, {"id", id}});
    const auto* rows = result.get(array);
    return rows && rows->is_array() && !rows->arr.empty() ? rows->arr.front() : JsonValue{};
}

std::vector<JsonValue> outbound(Core& core, const std::string& destination) {
    const auto response = call(core, {{"cmd", "list"}, {"limit", "1000"}});
    std::vector<JsonValue> selected;
    if (const auto* rows = response.get("messages"))
        for (const auto& row : rows->arr)
            if (str(row, "direction") == "out" && str(row, "to") == destination) selected.push_back(row);
    return selected;
}

std::string send(Core& from, const std::string& to, const std::string& body) {
    return str(call(from, {{"cmd", "send"}, {"to", to}, {"body", body}, {"service", "mars"}}), "id");
}

std::string message(const std::string& routing, const std::string& serial, const std::string& addresses) {
    return "VZCZC\r\nRR " + routing + " DE TEST-RXA #" + serial + " 3331200\r\n"
           "R 291200Z NOV 2099\r\nFM TEST-RXA\r\n" + addresses + "BT\r\nUNCLAS\r\n"
           "ROUTING FIXTURE\r\nBT\r\nNNNN\r\n";
}

std::string receipt(const std::string& to, const std::string& by, const std::string& serial) {
    return to + "-CM DE " + by + "-CM//QSL _R_TEST-RXA #" + serial + " 3331200/" + by + "  //1200K";
}

struct Node {
    std::unique_ptr<Core> core;
    LoopbackModem* port = nullptr;

    Node(const fs::path& root, const std::string& name, const std::string& service) {
        auto modem = std::make_unique<LoopbackModem>(0);
        port = modem.get();
        CoreConfig cfg{name, (root / (name + ".db")).string(), 3, 1, false};
        cfg.rx_service = service;
        core = std::make_unique<Core>(cfg, std::move(modem));
        core->set_services(test_services());
    }
    ~Node() {
        bbs::stop(*core);
        core->stop();
    }
};

struct Circuit {
    const fs::path root;
    std::unique_ptr<Node> a, b, c;

    explicit Circuit(const fs::path& path)
        : root(path), a(std::make_unique<Node>(root, "TEST-RXA", "amateur")),
          b(std::make_unique<Node>(root, "TEST-RXB", "mars")),
          c(std::make_unique<Node>(root, "TEST-RXC", "mars")) {
        start();
    }

    void start() {
        LoopbackModem::share({a->port, b->port, c->port});
        for (const auto* node : {a.get(), b.get(), c.get()}) node->core->start();
    }

    void restart(std::unique_ptr<Node>& node, const std::string& service) {
        for (const auto* station : {a.get(), b.get(), c.get()}) station->core->stop();
        const std::string name = node->core->station();
        node = std::make_unique<Node>(root, name, service);
        start();
    }
};

bool processed_locally(Core& core, const std::string& id) {
    const auto result = call(core, {{"cmd", "mark"}, {"id", id}, {"state", "processed"}});
    return flag(result, "ok") && flag(detail(core, id, "inbox"), "delivered");
}

void exercise(Circuit& net) {
    Core& c = *net.c->core;
    Core& initial_b = *net.b->core;
    // Put the overlapping rule first to expose any service leakage at lookup.
    if (!expect(flag(call(initial_b, {{"cmd", "route_set"}, {"service", "amateur"}, {"match", "TEST-RXC"},
                                      {"route", "separate fixture plan"}, {"ale", "TEST-RXH"}}), "ok"),
                "T02/R12", "install an overlapping destination in the other service")) return;
    if (!expect(flag(call(initial_b, {{"cmd", "bbs_set"}, {"machine_mode", "true"}, {"routing", "true"},
                                      {"ack", "off"}, {"auto_per_hour", "120"}}), "ok") &&
                flag(call(initial_b, {{"cmd", "route_set"}, {"service", "mars"}, {"match", "TEST-RXC"},
                                      {"route", "fixture route to C"}, {"ale", "TEST-RXC"},
                                      {"mark_processed", "false"}}), "ok"),
                "R01/R12/T01", "configure B as the relay for C")) return;

    call(initial_b, {{"cmd", "emcon"}, {"on", "Y"}});
    const auto first = send(*net.a->core, "TEST-RXB", message("TEST-RXC", "0011", "TO TEST-RXC\r\n"));
    if (!expect(!first.empty() && eventually([&] {
            return str(detail(initial_b, first, "inbox"), "core_state") == "received";
        }), "R01/T01", "B accepts custody of a C-only message")) return;
    bbs::engine(initial_b).pump();
    expect(outbound(initial_b, "TEST-RXC").empty(), "R01/T01", "closed gate leaves relay unsent");

    net.restart(net.b, "mars");
    Core& b = *net.b->core;
    call(b, {{"cmd", "emcon"}, {"on", "Y"}});
    bbs::engine(b).pump();
    expect(str(detail(b, first, "inbox"), "core_state") == "received" && outbound(b, "TEST-RXC").empty(),
           "R01/T01", "B retains custody across restart with gate closed");
    call(b, {{"cmd", "emcon"}, {"on", "N"}});
    bbs::engine(b).pump();
    const auto relays = outbound(b, "TEST-RXC");
    if (!expect(relays.size() == 1 && outbound(b, "TEST-RXH").empty() &&
                str(detail(b, first, "inbox"), "relay_state") == "queued",
                "R01/T01", "opening the gate queues exactly one C relay")) return;
    const auto relay_id = str(relays.front(), "id");
    if (!expect(eventually([&] { return flag(detail(c, relay_id, "inbox"), "mine"); }),
                "R01/R02", "C accepts the relayed message for local delivery")) return;
    expect(processed_locally(c, relay_id), "R02/T01", "C records local delivery");
    expect(!processed_locally(b, first), "R02/T01", "processing a C-only relay at B cannot record local delivery");

    // Simulate the peer's hop receipt over the real line API. This is not a formal ACP acknowledgment.
    expect(!send(c, "TEST-RXB", receipt("TEST-RXB", "TEST-RXC", "0011")).empty() && eventually([&] {
        return str(detail(b, first, "inbox"), "relay_state") == "relayed";
    }), "R04/R05/T02", "C's same-service receipt confirms the C relay at B");
    bbs::engine(b).pump();
    const auto sent_relay = detail(b, relay_id, "messages");
    const auto* sends = sent_relay.get("sends");
    expect(outbound(b, "TEST-RXC").size() == 1 && sends && sends->n == 1,
           "R03/T01", "the restarted relay produces one copy and one send");

    const auto upstream = receipt("TEST-RXA", "TEST-RXB", "0011");
    const auto wrong = send(b, "TEST-RXA", upstream);
    auto received = [&](const std::string& id) {
        return !id.empty() && eventually([&] {
            return str(detail(*net.a->core, id, "messages"), "direction") == "in";
        });
    };
    expect(received(wrong) && !flag(detail(*net.a->core, first, "messages"), "receipted"),
           "R04/R05/T02", "A receives B's receipt on amateur and refuses the match to MARS");
    net.restart(net.a, "mars");
    const auto right = send(b, "TEST-RXA", upstream);
    expect(received(right) && flag(detail(*net.a->core, first, "messages"), "receipted"),
           "R04/R05/T02", "A receives B's receipt on MARS and matches the original");

    const auto mixed = send(*net.a->core, "TEST-RXB",
                           message("TEST-RXB TEST-RXC", "0012", "TO TEST-RXC\r\nINFO TEST-RXB\r\n"));
    if (expect(!mixed.empty() && eventually([&] { return flag(detail(b, mixed, "inbox"), "mine"); }),
               "R02/R03", "B receives an INFO copy with a TO destination at C")) {
        expect(processed_locally(b, mixed), "R02/T01", "B records its local INFO delivery");
        bbs::engine(b).pump();
        const auto copies = outbound(b, "TEST-RXC");
        if (expect(copies.size() == 2 && str(detail(b, mixed, "inbox"), "relay_state") == "queued",
                   "R01/R02/T01", "B queues C's TO copy independently of its local delivery")) {
            std::string next;
            for (const auto& copy : copies)
                if (str(copy, "id") != relay_id) next = str(copy, "id");
            expect(!next.empty() && eventually([&] { return flag(detail(c, next, "inbox"), "mine"); }) &&
                       processed_locally(c, next), "R02/T01", "C records its local TO delivery");
            expect(!send(c, "TEST-RXB", receipt("TEST-RXB", "TEST-RXC", "0012")).empty() && eventually([&] {
                const auto row = detail(b, mixed, "inbox");
                return flag(row, "delivered") && str(row, "relay_state") == "relayed";
            }), "R02/R04/T01", "B retains local delivery and the independent confirmed relay");
        }
    }

    const auto formal = call(c, {{"cmd", "compose_check"}, {"service", "mars"}, {"template", "AKNLDG"},
                                 {"routing", "TEST-RXA"}, {"to", "TEST-RXA"}, {"msgid_from", "TEST-RXC"},
                                 {"ref_type", "GENADMIN"}, {"ref_from", "TEST-RXA"},
                                 {"ref_dtg", "291200Z"}, {"ref_serial", "12"}});
    const auto preview = str(formal, "preview");
    expect(flag(formal, "ready") && preview.find("MSGID/AKNLDG/TEST-RXC") != std::string::npos &&
               preview.find("REF/A/GENADMIN/TEST-RXA/291200Z/12//") != std::string::npos &&
               preview.find("ACTAGCY/TEST-RXC/ACK/") != std::string::npos,
           "R13", "formal acknowledgment preview identifies the message, reference and responding agency");

    const auto missing = send(*net.a->core, "TEST-RXB",
                              message("TEST-UNRES", "0013", "TO UNRESOLVED OFFICE\r\n"));
    if (expect(!missing.empty() && eventually([&] {
            return str(detail(b, missing, "inbox"), "core_state") == "received";
        }), "R09/R10", "B receives traffic with no configured route")) {
        bbs::engine(b).pump();
        expect(str(detail(b, missing, "inbox"), "relay_state").empty() &&
                   outbound(b, "TEST-RXC").size() == 2,
               "R09/R10/T01", "missing route stays in custody without an invented next hop");
    }
}

std::string fixture(const std::string& name) {
    std::ifstream input(test_services_source_dir() + "/" + name + ".json");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

std::string change(std::string text, const std::string& from, const std::string& to) {
    const auto at = text.find(from);
    if (at == std::string::npos) throw std::runtime_error("service fixture field missing");
    text.replace(at, from.size(), to);
    return text;
}

void policies(const fs::path& root) {
    const auto mars = fixture("mars");
    const auto amateur = fixture("amateur");
    const std::vector<std::pair<std::string, std::string>> fields = {
        {"circuit_profile", "{\"qsl\": true, \"frame_ack\": true, \"formal_ack\": true}"},
        {"flash_allowed", "true"}, {"operator_hold", "\"none\""},
        {"misroute_policy", "\"operator\""}, {"delivery_close", "\"either\""},
        {"flash_fallback", "\"next_message\""}, {"batching", "\"per_message\""},
    };
    for (const auto& [name, value] : fields) {
        const auto prefix = "    \"" + name + "\": ";
        const auto line = prefix + value + ",\n";
        for (const auto& replacement : {std::string(), prefix + "null,\n"}) {
            const auto dir = root / "invalid-setup";
            fs::create_directories(dir);
            std::ofstream(dir / "mars.json") << change(mars, line, replacement);
            std::ofstream(dir / "amateur.json") << amateur;
            for (const auto* file : {"mars.json", "amateur.json"})
                fs::permissions(dir / file, fs::perms::owner_read | fs::perms::owner_write |
                                            fs::perms::group_read | fs::perms::others_read);
            std::vector<std::string> refused;
            Services::Options options;
            options.require_root = false;
            const auto loaded = Services::load(dir.string(), options, &refused);
            expect(!loaded->valid("mars") && loaded->valid("amateur") && refused.size() == 1 &&
                       refused[0].find("messages." + name) != std::string::npos,
                   "A01", "startup refusal is scoped to the missing or invalid service field");
        }
    }

    for (const auto& [name, original, replacement] : {
             std::tuple{"flash_fallback", "next_message", "unknown"},
             std::tuple{"batching", "per_message", "unknown"},
             std::tuple{"batch_limit", "per_message", "same_hop"}}) {
        std::vector<std::string> refused;
        const auto table = Services::from_texts(
            {{"mars", change(mars, std::string("\"") + original + "\"", std::string("\"") + replacement + "\"")}}, &refused);
        expect(!table->valid("mars") && refused.size() == 1 && refused[0].find(name) != std::string::npos,
               "A01", "startup refuses an unsupported routing policy or missing batch limit");
    }
    {
        Core invalid({"TEST-RXA", (root / "invalid-frame.db").string(), 3, 1, false},
                     std::make_unique<LoopbackModem>(0));
        invalid.set_services(Services::from_texts(
            {{"mars", change(mars, "\"next_message\"", "\"frame_boundary\"")}}, nullptr));
        bool refused = false;
        try {
            invalid.start();
        } catch (const std::runtime_error& error) {
            refused = std::string(error.what()).find("messages.flash_fallback frame_boundary") != std::string::npos;
        }
        expect(refused, "A02", "frame_boundary cannot start without modem capability");
    }

    const auto identity = root / "policy-identity.txt";
    std::ofstream(identity) << "TEST-RXA\n";
    CoreConfig cfg{"TEST-RXA", (root / "policies.db").string(), 3, 1, false};
    cfg.own_address_files["amateur"] = identity.string();
    Core core(cfg, std::make_unique<LoopbackModem>(0));
    const auto held = change(mars, "\"operator_hold\": \"none\"", "\"operator_hold\": \"flash\"");
    const auto off = change(change(amateur, "\"flash_allowed\": true", "\"flash_allowed\": false"),
                             "\"qsl\": true, \"frame_ack\": true, \"formal_ack\": true",
                             "\"qsl\": false, \"frame_ack\": true, \"formal_ack\": false");
    core.set_services(Services::from_texts({{"mars", held}, {"amateur", off}}, nullptr));
    auto submit = [&](const std::string& service, const std::string& prec, const std::string& body) {
        return call(core, {{"cmd", "send"}, {"service", service}, {"to", "TEST-RXB"}, {"prec", prec}, {"body", body}});
    };
    const auto flash = submit("mars", "Z", "TEST");
    const auto id = str(flash, "id");
    expect(flag(flash, "ok") && str(detail(core, id, "messages"), "state") == "held" &&
               !flag(submit("amateur", "Z", "TEST"), "ok"),
           "A02", "allowed FLASH holds for the operator while the other service refuses FLASH");
    expect(flag(call(core, {{"cmd", "release"}, {"id", id}}), "ok") &&
               str(detail(core, id, "messages"), "state") == "queued",
           "A02", "operator release queues the held record");
    expect(flag(submit("mars", "R", receipt("TEST-RXB", "TEST-RXA", "0011")), "ok") &&
               !flag(submit("amateur", "R", receipt("TEST-RXB", "TEST-RXA", "0011")), "ok") &&
               flag(submit("mars", "R", "MSGID/AKNLDG/TEST-RXA//"), "ok") &&
               !flag(submit("amateur", "R", "MSGID/AKNLDG/TEST-RXA//"), "ok"),
           "A03/R13", "QSL and formal acknowledgments follow their own service enables");
}

struct NetworkWire {
    struct Packet { char station; std::string bytes; };
    std::mutex mutex;
    std::deque<Packet> pending;
    std::map<char, ModemDriver::Callbacks> endpoints;
    std::string loss_id;
    int lost_frames = 0, lost_acks = 0, invalid = 0, mars_acks = 0, amateur_acks = 0;
    char split_fault = 0;
    bool split_dropped = false;
    std::string split_id;
    std::map<std::string, int> transmissions;
    std::vector<std::string> delivered_ids;
    std::string paused_id;
    std::atomic<bool> waiting_for_interrupt{false};
    std::atomic<int> interrupted{0};
    std::atomic<int> interrupt_attempts{0};
    std::atomic<int> interrupt_capability{1};
    std::atomic<bool> frame_stop{false};
    std::atomic<bool> managed{false};
    std::atomic<bool> drop_connection{false};
    std::string suppress_ack;
    std::map<std::string, int> ack_frames;
    int next_connection = 0;
    std::map<char, int> connections;
    std::map<int, std::pair<std::string, std::string>> bindings;
    std::map<std::string, std::vector<int>> message_connections;

    bool stop_parked(char node) {
        std::lock_guard<std::mutex> lock(mutex);
        const auto packet = std::find_if(pending.begin(), pending.end(), [&](const auto& item) {
            if (item.station != node) return false;
            const auto frames = FrameParser{}.feed(item.bytes);
            return frames.size() == 1 && frames.front().id == paused_id;
        });
        if (packet == pending.end()) return false;
        pending.erase(packet);
        paused_id.clear();
        waiting_for_interrupt = false;
        ++interrupted;
        return true;
    }


    void pause(std::string id) {
        std::lock_guard<std::mutex> lock(mutex);
        paused_id = std::move(id);
        waiting_for_interrupt = false;
    }

    void flush() {
        std::deque<Packet> work;
        {
            std::lock_guard<std::mutex> lock(mutex);
            work.swap(pending);
        }
        for (const auto& packet : work) {
            auto frames = FrameParser{}.feed(packet.bytes);
            if (frames.size() != 1) {
                ++invalid;
                endpoints.at(packet.station).on_tx_done(false, "invalid test frame");
                continue;
            }
            const auto& f = frames.front();
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (f.id == paused_id && f.type == FrameType::Msg) {
                    waiting_for_interrupt = true;
                    pending.push_back(packet);
                    continue;
                }
            }
            const char to = f.dst.back();
            const auto edge = std::string{std::min(packet.station, to), std::max(packet.station, to)};
            const bool hop = edge == "AB" || edge == "BC" || edge == "CD" || edge == "BE" || edge == "CF" ||
                             edge == "CG" || edge == "CH" || edge == "DG" || edge == "FH";
            const bool mars = f.src.rfind("TEST-M", 0) == 0 && f.dst.rfind("TEST-M", 0) == 0;
            const bool ham = f.src.rfind("TEST-H", 0) == 0 && f.dst.rfind("TEST-H", 0) == 0;
            if (packet.station == 'C' && to == 'H' && f.type == FrameType::Msg && split_fault) {
                if (split_dropped) {
                    std::lock_guard<std::mutex> lock(mutex);
                    pending.push_back(packet);
                    continue;
                }
                split_id = f.id;
                if (split_fault == 'S') {
                    ++transmissions[f.id];
                    split_dropped = true;
                    endpoints.at(packet.station).on_tx_done(true, "");
                    continue;  // Sender sees success, receiver sees nothing.
                }
                if (split_fault == 'M') {
                    ++transmissions[f.id];
                    split_dropped = true;
                    endpoints.at(packet.station).on_tx_done(false, "fixture link dropped transfer");
                    continue;
                }
            }
            if (f.type == FrameType::Msg) {
                ++transmissions[f.id];
                std::lock_guard<std::mutex> lock(mutex);
                if (connections.count(packet.station)) {
                    message_connections[f.id].push_back(connections.at(packet.station));
                    if (packet.station == 'C' && drop_connection.exchange(false))
                        connections.erase(packet.station);
                }
            }
            endpoints.at(packet.station).on_tx_done(true, "");
            if (split_fault == 'H' && !split_dropped && f.id == split_id && f.type == FrameType::Ack) {
                split_dropped = true;
                continue;
            }
            if ((!mars && !ham) || !hop || !endpoints.count(to)) { ++invalid; continue; }
            if (f.type == FrameType::Ack) {
                ++ack_frames[f.id];
                if (mars) ++mars_acks;
                else ++amateur_acks;
            }
            if (f.type == FrameType::Ack && f.id == suppress_ack) continue;
            if (f.id == loss_id && f.type == FrameType::Msg && lost_frames == 0) { ++lost_frames; continue; }
            if (f.id == loss_id && f.type == FrameType::Ack && lost_acks == 0) { ++lost_acks; continue; }
            ModemDecode decode;
            decode.bytes = packet.bytes;
            decode.source = "fixture link";
            decode.service = mars ? "mars" : "amateur";
            decode.live = true;
            auto& receiver = endpoints.at(to);
            receiver.on_decode(decode);
            receiver.on_rx(decode.bytes);
            if (f.type == FrameType::Msg) delivered_ids.push_back(f.id);
        }
    }
};

class FixtureModem : public ModemDriver {
public:
    FixtureModem(NetworkWire& wire, char node) : wire_(wire), node_(node) {}
    void start(Callbacks cb) override { wire_.endpoints[node_] = std::move(cb); }
    void stop() override { wire_.endpoints.erase(node_); }
    bool ready() const override { return true; }
    bool busy() const override { return false; }
    bool send(const std::string& bytes) override {
        std::lock_guard<std::mutex> lock(wire_.mutex);
        wire_.pending.push_back({node_, bytes});
        return true;
    }
    bool can_interrupt_tx() const override {
        const int reported = wire_.interrupt_capability;
        return reported < 0 ? ModemDriver::can_interrupt_tx() : reported == 1;
    }
    bool interrupt_tx() override {
        ++wire_.interrupt_attempts;
        return node_ == 'C' && wire_.waiting_for_interrupt && wire_.stop_parked(node_);
    }
    bool can_stop_between_frames() const override { return wire_.frame_stop; }
    bool stop_between_frames() override {
        return node_ == 'C' && wire_.waiting_for_interrupt && wire_.stop_parked(node_);
    }
    bool manages_tx_connections() const override { return wire_.managed; }
    bool open_tx_connection(const std::string& service, const std::string& peer) override {
        std::lock_guard<std::mutex> lock(wire_.mutex);
        const int id = ++wire_.next_connection;
        wire_.connections[node_] = id;
        wire_.bindings[id] = {service, peer};
        return true;
    }
    bool tx_connection_up() const override {
        std::lock_guard<std::mutex> lock(wire_.mutex);
        return wire_.connections.count(node_) != 0;
    }
    void close_tx_connection() override {
        std::lock_guard<std::mutex> lock(wire_.mutex);
        wire_.connections.erase(node_);
    }
    std::string describe() const override { return "fixture wire"; }

private:
    NetworkWire& wire_;
    char node_;
};

std::string address(char service, char station) {
    return "TEST-" + std::string{service, station};
}

void network(const fs::path& root) {
    NetworkWire wire;
    auto mars = change(fixture("mars"), "\"identity_file\": null", "\"identity_file\": \"fixture.txt\"");
    mars = change(mars, "\"frame_ack\": true", "\"frame_ack\": false");
    mars = change(mars, "\"delivery_close\": \"either\"", "\"delivery_close\": \"qsl\"");
    mars = change(mars, "\"operator_hold\": \"none\"", "\"operator_hold\": \"flash\"");
    mars = change(mars, "\"misroute_policy\": \"operator\"", "\"misroute_policy\": \"draft_notice\"");
    auto ham = change(fixture("amateur"), "\"acks\": \"none\"", "\"acks\": \"pna1\"");
    ham = change(ham, "[\"ale\"]", "[\"ale\", \"machine\", \"routing\"]");
    ham = change(ham, "\"flash_allowed\": true", "\"flash_allowed\": false");
    ham = change(ham, "\"qsl\": true", "\"qsl\": false");
    ham = change(ham, "\"formal_ack\": true", "\"formal_ack\": false");
    ham = change(ham, "\"delivery_close\": \"either\"", "\"delivery_close\": \"frame_ack\"");
    auto tables = Services::from_texts({{"mars", mars}, {"amateur", ham}}, nullptr);
    if (!expect(tables->valid("mars") && tables->valid("amateur"), "A01", "load both fixture network services")) return;

    std::map<char, std::unique_ptr<Core>> nodes;
    const auto start = [&](char node) {
        CoreConfig cfg{"TEST-N" + std::string(1, node), (root / ("network-" + std::string(1, node) + ".db")).string(), 3, 1, true};
        cfg.ack_timeout_s = 1;
        cfg.ack_retries = 6;
        for (const auto& [service, prefix] : {std::pair{"mars", 'M'}, std::pair{"amateur", 'H'}}) {
            const auto identity = root / (address(prefix, node) + ".txt");
            std::ofstream(identity) << address(prefix, node) << '\n';
            cfg.own_address_files[service] = identity.string();
        }
        auto core = std::make_unique<Core>(cfg, std::make_unique<FixtureModem>(wire, node));
        core->set_services(tables);
        core->set_ops(std::make_shared<Ops>(cfg.station, cfg.db_path + ".ops"));
        core->start();
        nodes[node] = std::move(core);
    };
    for (char node : std::string("ABCDEF")) start(node);
    const auto at = [&](char node) -> Core& { return *nodes.at(node); };
    for (char relay : {'B', 'C'}) {
        expect(flag(call(at(relay), {{"cmd", "bbs_set"}, {"machine_mode", "true"}, {"routing", "true"},
                                     {"ack", "off"}, {"auto_per_hour", "120"}}), "ok"),
               "A01/R12", "enable fixture relay");
        for (const auto& [svc, prefix, end] : {std::tuple{"mars", 'M', 'D'}, std::tuple{"amateur", 'H', 'F'}})
            expect(flag(call(at(relay), {{"cmd", "route_set"}, {"service", svc}, {"match", address(prefix, end)},
                                         {"route", "fixture"}, {"ale", address(prefix, relay == 'B' ? 'C' : end)},
                                         {"mark_processed", "false"}}), "ok"), "A01/R12", "add a service-specific hop");
    }
    auto tick = [&] {
        wire.flush();
        bbs::engine(at('B')).pump();
        bbs::engine(at('C')).pump();
        for (char relay : {'G', 'H'})
            if (nodes.count(relay)) bbs::engine(at(relay)).pump();
    };
    const auto queue = [&](char node, const char* service, const std::string& to,
                           const std::string& body, char priority = 'R') {
        return call(at(node), {{"cmd", "send"}, {"service", service}, {"to", to}, {"body", body},
                               {"prec", std::string(1, priority)}});
    };
    const auto formal = [&](char prefix, char orig, char dest, char p, const std::string& serial, bool mixed) {
        const std::string who = address(prefix, orig), target = address(prefix, dest);
        return "VZCZC\r\n" + std::string(2, p) + " " + target + " DE " + who + " #" + serial + " 3331200\r\n" +
               p + " 291200Z NOV 2099\r\nFM " + who + "\r\nTO " + target + "\r\n" +
               (mixed ? "INFO " + address(prefix, 'B') + "\r\n" : "") +
               "BT\r\nUNCLAS\r\nTEST\r\nBT\r\nNNNN\r\n";
    };
    const auto held_gate = call(at('B'), {{"cmd", "emcon"}, {"on", "Y"}});
    std::vector<std::pair<std::string, std::string>> mars_ids;
    int serial = 10;
    for (char p : std::string("RPOZ")) {
        const auto number = "00" + std::to_string(++serial);
        const auto result = queue('A', "mars", address('M', 'B'), formal('M', 'A', 'D', p, number, p == 'P'), p);
        mars_ids.emplace_back(str(result, "id"), number);
        expect(flag(result, "ok"), "A02", "queue MARS fixture precedence");
        if (p == 'Z')
            expect(flag(call(at('A'), {{"cmd", "release"}, {"id", mars_ids.back().first}}), "ok"),
                   "A02", "operator releases originating FLASH");
    }
    expect(!flag(queue('E', "amateur", address('H', 'B'), "TEST", 'Z'), "ok"),
           "A02", "different service refuses FLASH");
    expect(eventually([&] {
        tick();
        return flag(held_gate, "ok") && std::all_of(mars_ids.begin(), mars_ids.end(), [&](const auto& m) {
            return flag(detail(at('B'), m.first, "inbox"), "mine");
        });
    }), "A04/R01", "restart point has four incoming records and a closed relay gate");
    bbs::stop(at('B'));
    at('B').stop();
    start('B');
    call(at('B'), {{"cmd", "emcon"}, {"on", "N"}});

    std::vector<std::string> ham_ids;
    for (const auto& n : {"0021", "0022"})
        ham_ids.push_back(str(queue('E', "amateur", address('H', 'B'), formal('H', 'E', 'F', 'R', n, false)), "id"));
    std::mt19937 seed(127126);
    wire.loss_id = ham_ids[seed() % ham_ids.size()];
    auto release_holds = [&] {
        for (char relay : {'B', 'C'}) {
            const auto result = call(at(relay), {{"cmd", "list"}, {"limit", "1000"}});
            if (const auto* rows = result.get("messages"))
                for (const auto& row : rows->arr)
                    if (str(row, "state") == "held" && str(row, "prec") == "Z")
                        call(at(relay), {{"cmd", "release"}, {"id", str(row, "id")}});
        }
    };
    const auto deliveries = [&] {
        tick();
        release_holds();
        return outbound(at('C'), address('M', 'D')).size() == 4 && outbound(at('C'), address('H', 'F')).size() == 2 &&
               std::all_of(ham_ids.begin(), ham_ids.end(), [&](const auto& id) {
                   return str(detail(at('E'), id, "messages"), "state") == "acked";
               });
    };
    expect(eventually(deliveries), "A03/A04", "six messages cross both relays despite seeded frame and ACK loss");
    expect(wire.lost_frames == 1 && wire.lost_acks == 1 && wire.invalid == 0 &&
               wire.mars_acks == 0 && wire.amateur_acks > 0, "A03/T02",
           "one frame and one ACK are lost with no cross-service or off-topology sends");
    for (auto [prefix, end, count] : {std::tuple{'M', 'D', 4}, std::tuple{'H', 'F', 2}}) {
        const auto copies = outbound(at('C'), address(prefix, end));
        expect(copies.size() == static_cast<size_t>(count), "A04/R03", "each final hop has one record per message");
        for (const auto& copy : copies) {
            const auto id = str(copy, "id");
            expect(eventually([&] { tick(); return flag(detail(at(end), id, "inbox"), "mine"); }) &&
                       processed_locally(at(end), id), "A04/R02", "final addressee records local delivery");
        }
    }
    for (const auto& [id, number] : mars_ids) {
        expect(processed_locally(at('B'), id) == (number == "0012"), "R02/A04",
               "only the INFO-addressed message counts as locally delivered at relay B");
    }
    std::vector<std::string> at_b, at_c;
    const auto hop_id = [&](Core& sender, char to, const std::string& number) {
        for (const auto& row : outbound(sender, address('M', to)))
            if (str(row, "body").find("#" + number + " ") != std::string::npos) return str(row, "id");
        return std::string();
    };
    for (const auto& [id, number] : mars_ids) {
        at_b.push_back(id);
        at_c.push_back(hop_id(at('B'), 'C', number));
        for (auto [from, to] : {std::pair{'B', 'A'}, std::pair{'C', 'B'}, std::pair{'D', 'C'}}) {
            const auto peer = address('M', to), me = address('M', from);
            const auto body = peer + "-CM DE " + me + "-CM//QSL _R_TEST-MA #" + number +
                              " 3331200/" + me + "  //1200K";
            expect(flag(queue(from, "mars", peer, body), "ok"), "A03/R04", "queue MARS hop QSL");
        }
    }
    const auto relayed = [&](char node, const std::vector<std::string>& ids) {
        return std::all_of(ids.begin(), ids.end(), [&](const auto& id) {
            return str(detail(at(node), id, "inbox"), "relay_state") == "relayed";
        });
    };
    expect(eventually([&] {
        tick();
        return relayed('B', at_b) && relayed('C', at_c) &&
               std::all_of(at_b.begin(), at_b.end(), [&](const auto& id) {
                   return flag(detail(at('A'), id, "messages"), "receipted");
               });
    }), "A03/A04", "QSL closes each MARS next-hop obligation");
    std::vector<std::string> ham_at_c;
    for (const auto& row : outbound(at('B'), address('H', 'C'))) ham_at_c.push_back(str(row, "id"));
    expect(eventually([&] { tick(); return relayed('B', ham_ids) && relayed('C', ham_at_c); }) &&
               ham_at_c.size() == 2,
           "A03/A04", "frame ACK closes each amateur next-hop obligation");

    for (auto [svc, prefix, origin] : {std::tuple{"mars", 'M', 'A'}, std::tuple{"amateur", 'H', 'E'}})
        expect(flag(call(at('B'), {{"cmd", "book_put"}, {"service", svc}, {"name", address(prefix, origin)},
                                   {"call", address(prefix, origin)}}), "ok"),
               "A05", "identify a fixture originator in its service");
    const auto lost_m = str(queue('A', "mars", address('M', 'B'), formal('M', 'A', 'F', 'R', "0031", false)), "id");
    const auto lost_h = str(queue('E', "amateur", address('H', 'B'), formal('H', 'E', 'D', 'R', "0032", false)), "id");
    const auto drafts = [&](char service, char to) {
        size_t n = 0;
        for (const auto& row : outbound(at('B'), address(service, to)))
            n += str(row, "state") == "held" && str(row, "body").find("ZEQ4") != std::string::npos;
        return n;
    };
    expect(eventually([&] {
        tick();
        return flag(detail(at('B'), lost_m, "inbox"), "mine") &&
               flag(detail(at('B'), lost_h, "inbox"), "mine") && drafts('M', 'A') == 1;
    }) && drafts('H', 'E') == 0,
           "A05/R10", "unroutable records stay in custody and only configured service gets an operator draft");

    bbs::stop(at('B'));
    at('B').stop();
    start('B');
    tick();
    expect(relayed('B', at_b) && relayed('B', ham_ids) && drafts('M', 'A') == 1 &&
               outbound(at('B'), address('M', 'C')).size() == 4 && outbound(at('B'), address('H', 'C')).size() == 2,
           "A04/A05", "restart retains completion evidence and does not duplicate the relay or notice draft");
    for (char relay : {'G', 'H'}) {
        start(relay);
        expect(flag(call(at(relay), {{"cmd", "bbs_set"}, {"machine_mode", "true"}, {"routing", "true"},
                                     {"ack", "off"}, {"auto_per_hour", "120"}}), "ok"),
               "A06", "enable an onward relay");
    }
    const auto route = [&](char station, const char* service, char prefix, char end, char hop, std::string rule = "") {
        return call(at(station), {{"cmd", "route_set"}, {"id", rule}, {"service", service},
                                   {"match", address(prefix, end)}, {"route", "split fixture"},
                                   {"ale", address(prefix, hop)}, {"mark_processed", "false"}});
    };
    const auto legs = [&](char relay, const std::string& input) {
        std::map<std::string, JsonValue> by_destination;
        const auto list = call(at(relay), {{"cmd", "route_list"}});
        if (const auto* rows = list.get("routed"))
            for (const auto& row : rows->arr)
                if (str(row, "msg_id") == input) by_destination[str(row, "destinations")] = row;
        return by_destination;
    };
    const auto id_of = [](const JsonValue& row) { return str(row, "out_id"); };
    const auto track = [&](char node, char prefix, const std::string& input, char dest) {
        auto by_dest = legs(node, input);
        return by_dest[address(prefix, dest)];
    };
    const auto existing_rule = [&](char prefix, char dest) {
        const auto all = call(at('C'), {{"cmd", "route_list"}});
        if (const auto* rules = all.get("rules"))
            for (const auto& rule : rules->arr)
                if (str(rule, "match") == address(prefix, dest)) return std::to_string(static_cast<int64_t>(rule.get("id")->n));
        return std::string();
    };
    const auto notice = [&](const std::string& number) {
        size_t count = 0;
        for (const auto& row : outbound(at('C'), address('M', 'B'))) {
            const auto body = str(row, "body");
            count += str(row, "state") == "held" && body.find("ZEQ4") != std::string::npos &&
                     body.find("#" + number) != std::string::npos && body.find(address('M', 'F')) != std::string::npos;
        }
        return count;
    };
    for (auto [svc, prefix, existing] : {std::tuple{"mars", 'M', 'D'}, std::tuple{"amateur", 'H', 'F'}}) {
        expect(flag(route('C', svc, prefix, 'D', 'G', existing == 'D' ? existing_rule(prefix, 'D') : ""), "ok") &&
                   flag(route('C', svc, prefix, 'F', 'H', existing == 'F' ? existing_rule(prefix, 'F') : ""), "ok") &&
                   flag(route('G', svc, prefix, 'D', 'D'), "ok") &&
                   flag(route('H', svc, prefix, 'F', 'F'), "ok"),
               "A06/R03", "install both onward paths for the service");
        const auto to_d = address(prefix, 'D'), to_f = address(prefix, 'F');
        const auto put = [&](const std::string& number, bool info) {
            auto body = formal(prefix, 'B', 'D', 'R', number, false);
            body.insert(body.find(" DE "), " " + to_f);
            body.insert(body.find("BT\r\n"), to_f + "\r\n" +
                (info ? "INFO " + address(prefix, 'C') + "\r\n" : ""));
            return str(queue('B', svc, address(prefix, 'C'), body), "id");
        };
        const auto qsl = [&](char from, char to, const std::string& number, bool force = false) {
            if (prefix != 'M' && !force) return true;
            const auto peer = address(prefix, to), me = address(prefix, from);
            return flag(queue(from, svc, peer, peer + "-CM DE " + me + "-CM//QSL _R_" +
                              address(prefix, 'B') + " #" + number + " 3331200/" + me + "  //1200K"), "ok");
        };
        const auto arrived = [&](char relay, char final, const std::string& input) {
            const auto relay_row = track(relay, prefix, input, final);
            return !id_of(relay_row).empty() && str(relay_row, "next_hop") == address(prefix, final) &&
                   flag(detail(at(final), id_of(relay_row), "inbox"), "mine");
        };
        const auto number = "00" + std::to_string(40 + seed() % 10);
        wire.split_fault = prefix;
        wire.split_dropped = false;
        wire.split_id.clear();
        const auto split = put(number, true);
        const bool first_arrived = eventually([&] {
            tick();
            const auto rows = legs('C', split);
            return rows.size() == 2 && wire.split_dropped &&
                   arrived('G', 'D', id_of(track('C', prefix, split, 'D')));
        });
        expect(first_arrived, "A06/R03", "both legs have distinct records and D arrives despite the other leg's loss");
        const auto leg_d = track('C', prefix, split, 'D'), leg_f = track('C', prefix, split, 'F');
        const auto gd = id_of(leg_d), hf = id_of(leg_f);
        const auto routing_only = [&](const std::string& id, const std::string& destination) {
            received::Message parsed;
            return received::parse(str(detail(at('C'), id, "messages"), "body"), parsed, nullptr) &&
                   parsed.routing == std::vector<std::string>{destination} &&
                   parsed.to.size() == 2 && parsed.info.size() == 1;
        };
        if (first_arrived) {
            expect(routing_only(gd, to_d) && routing_only(hf, to_f), "A06/R03",
                   "each outgoing routing line contains only its leg and preserves formal addressing");
            expect(gd != hf && str(leg_d, "next_hop") == address(prefix, 'G') &&
                       str(leg_f, "next_hop") == address(prefix, 'H') &&
                       processed_locally(at('C'), split) &&
                       processed_locally(at('D'), id_of(track('G', prefix, gd, 'D'))),
                   "A06/R02", "hub records one INFO delivery while both onward copies stay distinct");
            expect(qsl('G', 'C', number) && qsl('D', 'G', number) && eventually([&] {
                tick();
                return flag(track('C', prefix, split, 'D'), "confirmed") &&
                       flag(track('G', prefix, gd, 'D'), "confirmed");
            }) && !flag(track('C', prefix, split, 'F'), "confirmed"),
                   "A06/A04", "D's own evidence closes only D's path");
        }

        bbs::stop(at('C'));
        at('C').stop();
        {
            std::lock_guard<std::mutex> lock(wire.mutex);
            wire.pending.erase(std::remove_if(wire.pending.begin(), wire.pending.end(),
                                              [](const auto& packet) { return packet.station == 'C'; }),
                               wire.pending.end());
        }
        start('C');
        const auto resumed_d = track('C', prefix, split, 'D'), resumed_f = track('C', prefix, split, 'F');
        expect(flag(resumed_d, "confirmed") && !flag(resumed_f, "confirmed") &&
                   id_of(resumed_d) == gd && id_of(resumed_f) == hf &&
                   flag(detail(at('C'), split, "inbox"), "delivered"),
               "A06/A04", "hub restart preserves closed leg, open leg, and its own local disposition");
        wire.split_fault = 0;
        if (expect(eventually([&] {
                tick();
                return arrived('H', 'F', hf) && wire.transmissions[hf] >= 2;
            }), "A06/A04", "lost leg retries its original outgoing record after restart")) {
            expect(processed_locally(at('F'), id_of(track('H', prefix, hf, 'F'))) &&
                       qsl('H', 'C', number) && qsl('F', 'H', number) && eventually([&] {
                tick();
                return flag(track('C', prefix, split, 'F'), "confirmed") &&
                       flag(track('H', prefix, hf, 'F'), "confirmed");
            }), "A06/A04", "F closes only after its own next-hop evidence");
        }
        const auto copies = [&](char station, const std::string& destination) {
            size_t n = 0;
            for (const auto& row : outbound(at(station), destination))
                n += str(row, "body").find("#" + number + " ") != std::string::npos;
            return n;
        };
        expect(legs('C', split).size() == 2 && legs('G', gd).size() == 1 && legs('H', hf).size() == 1 &&
                   copies('C', address(prefix, 'G')) == 1 && copies('C', address(prefix, 'H')) == 1 &&
                   copies('G', to_d) == 1 && copies('H', to_f) == 1,
               "A06/R03", "split recovery leaves exactly one outgoing record per next hop");
        const auto deposits = [&](char station) {
            size_t n = 0;
            const auto list = call(at(station), {{"cmd", "list"}});
            if (const auto* rows = list.get("messages"))
                for (const auto& row : rows->arr)
                    n += str(row, "direction") == "in" && str(row, "state") == "received" &&
                         str(row, "body").find("#" + number + " ") != std::string::npos;
            return n;
        };
        expect(deposits('D') == 1 && deposits('F') == 1, "A06/R03", "both addressees receive one local copy");

        expect(flag(call(at('C'), {{"cmd", "route_del"}, {"id", existing_rule(prefix, 'F')}}), "ok") &&
                   flag(call(at('C'), {{"cmd", "book_put"}, {"service", svc}, {"name", address(prefix, 'B')},
                                      {"call", address(prefix, 'B')}}), "ok"),
               "A06/A05", "remove only F's route and identify the same-service originator");
        const std::string partial_no = "0050";
        const auto partial = put(partial_no, false);
        expect(eventually([&] {
            tick();
            const auto missing = track('C', prefix, partial, 'F');
            return str(missing, "state") == "unroutable" && !flag(missing, "confirmed") &&
                   id_of(missing).empty() && arrived('G', 'D', id_of(track('C', prefix, partial, 'D')));
        }), "A06/A05", "unroutable F retains its own obligation while D arrives");
        const auto partial_g = id_of(track('C', prefix, partial, 'D'));
        expect(processed_locally(at('D'), id_of(track('G', prefix, partial_g, 'D'))) &&
                   qsl('G', 'C', partial_no) && qsl('D', 'G', partial_no) && eventually([&] {
            tick();
            return flag(track('C', prefix, partial, 'D'), "confirmed");
        }) && !flag(track('C', prefix, partial, 'F'), "confirmed") &&
                   (prefix != 'M' || notice(partial_no) == 1),
               "A06/A05", "only the routed destination closes; configured service drafts one notice");
        if (prefix == 'H')
            expect(outbound(at('C'), address('H', 'B')).empty(), "A06/A05", "operator-only service drafts no notice");

        // Keep the original misroute policy and select the QSL-only circuit
        // for the second service as well. The normal network already uses it for MARS.
        if (prefix == 'H') {
            auto ham_qsl = change(ham, "\"qsl\": false", "\"qsl\": true");
            ham_qsl = change(ham_qsl, "\"frame_ack\": true", "\"frame_ack\": false");
            ham_qsl = change(ham_qsl, "\"delivery_close\": \"frame_ack\"", "\"delivery_close\": \"qsl\"");
            const auto qsl_tables = Services::from_texts({{"mars", mars}, {"amateur", ham_qsl}}, nullptr);
            expect(qsl_tables->valid(svc), "A07", "load amateur QSL-only profile with its original misroute policy");
            for (auto& [name, core] : nodes) core->set_services(qsl_tables);
        }
        const std::string silent_no = "0060";
        expect(flag(route('C', svc, prefix, 'F', 'H'), "ok"), "A07", "restore a valid route to F");
        wire.split_fault = 'S';
        wire.split_dropped = false;
        wire.split_id.clear();
        const auto silent = put(silent_no, false);
        const bool dropped = eventually([&] {
            tick();
            const auto leg = track('C', prefix, silent, 'F');
            return wire.split_dropped && id_of(leg) == wire.split_id && flag(leg, "awaiting_qsl");
        });
        wire.split_fault = 0;
        if (!expect(dropped, "A07", "silent frame loss leaves the successful transmit awaiting QSL")) continue;

        const auto silent_d = id_of(track('C', prefix, silent, 'D'));
        const auto silent_f = wire.split_id;
        expect(eventually([&] { tick(); return arrived('G', 'D', silent_d); }) &&
                   processed_locally(at('D'), id_of(track('G', prefix, silent_d, 'D'))) &&
                   qsl('D', 'G', silent_no, true) && qsl('G', 'C', silent_no, true),
               "A07/A04", "sibling reaches D and supplies its own QSL");
        // Even a well-formed frame ACK for the right ID cannot close this circuit's obligation.
        Frame unexpected;
        unexpected.type = FrameType::Ack;
        unexpected.id = silent_f;
        unexpected.src = address(prefix, 'H');
        unexpected.dst = address(prefix, 'C');
        ModemDecode decode;
        decode.bytes = encode(unexpected);
        decode.source = "fixture link";
        decode.service = svc;
        decode.live = true;
        wire.endpoints.at('C').on_decode(decode);
        wire.endpoints.at('C').on_rx(decode.bytes);

        const auto review_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(1200);
        while (std::chrono::steady_clock::now() < review_until) {
            tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        const auto open = track('C', prefix, silent, 'F');
        expect(flag(track('C', prefix, silent, 'D'), "confirmed") &&
                   flag(open, "awaiting_qsl") && !flag(open, "confirmed") &&
                   wire.transmissions[silent_f] == 1 && !flag(detail(at('H'), silent_f, "inbox"), "mine") &&
                   (prefix == 'M' ? notice(silent_no) == 0 : outbound(at('C'), address('H', 'B')).empty()),
               "A07/A05", "loss stays open for operator review without retry, frame ACK closure, or a misroute draft");
        const auto retried = call(at('C'), {{"cmd", "requeue"}, {"id", silent_f}});
        if (expect(flag(retried, "ok") && eventually([&] {
                tick();
                return wire.transmissions[silent_f] == 2 && arrived('H', 'F', silent_f);
            }), "A07/A04", "operator retry reuses the original relay copy and reaches F")) {
            const auto final = id_of(track('H', prefix, silent_f, 'F'));
            expect(processed_locally(at('F'), final) &&
                       flag(track('C', prefix, silent, 'F'), "awaiting_qsl") &&
                       qsl('F', 'H', silent_no, true) && qsl('H', 'C', silent_no, true) &&
                       eventually([&] {
                tick();
                return flag(track('H', prefix, silent_f, 'F'), "confirmed") &&
                       flag(track('C', prefix, silent, 'F'), "confirmed");
            }), "A07/A04", "F's own QSL closes each hop after retry");
            size_t deliveries = 0;
            const auto list = call(at('F'), {{"cmd", "list"}, {"limit", "1000"}});
            if (const auto* rows = list.get("messages"))
                for (const auto& row : rows->arr)
                    deliveries += str(row, "direction") == "in" && str(row, "state") == "received" &&
                                  str(row, "service") == svc &&
                                  str(row, "body").find("#" + silent_no + " ") != std::string::npos;
            expect(deliveries == 1 && legs('C', silent).size() == 2 &&
                       id_of(track('C', prefix, silent, 'F')) == silent_f &&
                       !flag(call(at('C'), {{"cmd", "requeue"}, {"id", silent_f}}), "ok"),
                   "A07/R03", "one final copy and a confirmed leg cannot be retried");
        }
    }
    // ACP 127(G) §§204.b–c, 303.a(4): group a message's RIs by serving
    // relay, with each relevant RI listed once. Distinct messages stay distinct.
    expect(flag(call(at('C'), {{"cmd", "route_set"}, {"service", "mars"}, {"match", "TEST-X"},
                               {"route", "shared fixture hop"}, {"ale", address('M', 'G')},
                               {"mark_processed", "false"}}), "ok"),
           "ACP127 204.b-c", "assign two RIs to one fixture hop");
    for (const auto* number : {"0071", "0072"}) {
        auto body = formal('M', 'B', 'D', 'P', number, false);
        body.replace(body.find(address('M', 'D')), address('M', 'D').size(), "TEST-XD TEST-XF TEST-XD");
        body.replace(body.find(address('M', 'D')), address('M', 'D').size(), "TEST-XD\r\nINFO TEST-XF");
        body.replace(body.find("P 291200Z"), 9, "P R 291200Z");
        const auto incoming = str(queue('B', "mars", address('M', 'C'), body, 'P'), "id");
        expect(eventually([&] {
            tick();
            const auto grouped = legs('C', incoming);
            if (grouped.size() != 1) return false;
            const auto& row = grouped.begin()->second;
            const auto copy = detail(at('C'), id_of(row), "messages");
            received::Message parsed;
            return str(row, "next_hop") == address('M', 'G') &&
                   received::parse(str(copy, "body"), parsed, nullptr) &&
                   parsed.routing == std::vector<std::string>{"TEST-XD", "TEST-XF"} &&
                   str(copy, "prec") == "P" && str(copy, "body").find("P R 291200Z") != std::string::npos;
        }), "ACP127 204.b-c, 152.b", "one higher-precedence copy retains both destinations and preamble per message");
    }

    // ACP 127(G) §§151.d–e, 152.b–d, 311.d–e: send the action branch
    // at its higher precedence and the INFO-only branch at its lower
    // precedence. Preserve the dual-precedence preamble and both copies.
    const auto high_dest = address('M', 'F'), low_dest = address('M', 'D');
    auto dual = formal('M', 'B', 'F', 'P', "0073", false);
    dual.insert(dual.find(" DE "), " " + low_dest);
    dual.insert(dual.find("BT\r\n"), "INFO " + low_dest + "\r\n");
    dual.replace(dual.find("P 291200Z"), 9, "P R 291200Z");
    // Both legs must be committed before the wire takes either copy.
    call(at('C'), {{"cmd", "emcon"}, {"on", "Y"}});
    const auto dual_id = str(queue('B', "mars", address('M', 'C'), dual, 'P'), "id");
    expect(eventually([&] { tick(); return legs('C', dual_id).size() == 2; }),
           "ACP127 303.a, 311.d-e", "persist both dual-precedence split legs");
    call(at('C'), {{"cmd", "emcon"}, {"on", "N"}});
    expect(eventually([&] {
        tick();
        const auto hi = id_of(track('C', 'M', dual_id, 'F'));
        const auto lo = id_of(track('C', 'M', dual_id, 'D'));
        const auto hi_at = std::find(wire.delivered_ids.begin(), wire.delivered_ids.end(), hi);
        const auto lo_at = std::find(wire.delivered_ids.begin(), wire.delivered_ids.end(), lo);
        if (hi_at == wire.delivered_ids.end() || lo_at == wire.delivered_ids.end()) return false;
        const auto hi_row = detail(at('C'), hi, "messages"), lo_row = detail(at('C'), lo, "messages");
        return hi_at < lo_at && str(hi_row, "prec") == "P" && str(lo_row, "prec") == "R" &&
               str(hi_row, "body").find("PP " + high_dest) != std::string::npos &&
               str(lo_row, "body").find("RR " + low_dest) != std::string::npos &&
               str(hi_row, "body").find("P R 291200Z") != std::string::npos &&
               str(lo_row, "body").find("P R 291200Z") != std::string::npos &&
               flag(detail(at('F'), id_of(track('H', 'M', hi, 'F')), "inbox"), "mine") &&
               flag(detail(at('D'), id_of(track('G', 'M', lo, 'D')), "inbox"), "mine");
    }), "ACP127 151.d-e, 152.b-d, 311.d-e", "higher-precedence split goes first and both reach their destinations");

    // ACP 127(G) §§152.f, 207.b and ACP 131(F) ZOT: lower the named
    // branch using the external instruction without accessing the ciphertext.
    const std::string codress = "VZCZC\r\nPP " + high_dest + " " + low_dest +
        "\r\nDE TEST-MB 0075 2912000\r\nZNR UUUUU\r\nZOT " + low_dest +
        "\r\nP R 291200Z NOV 2099 ABCDE\r\nGR 1\r\nBT\r\nABCDE\r\nBT\r\nNNNN\r\n";
    Frame coded;
    coded.id = "TEST-CODED-SPLIT";
    coded.src = address('M', 'B');
    coded.dst = address('M', 'C');
    coded.prec = 'P';
    coded.body = codress;
    ModemDecode coded_burst;
    coded_burst.bytes = encode(coded);
    coded_burst.source = "fixture link";
    coded_burst.service = "mars";
    coded_burst.live = true;
    wire.endpoints.at('C').on_decode(coded_burst);
    wire.endpoints.at('C').on_rx(coded_burst.bytes);
    expect(eventually([&] {
        tick();
        const auto hi = detail(at('C'), id_of(track('C', 'M', coded.id, 'F')), "messages");
        const auto lo = detail(at('C'), id_of(track('C', 'M', coded.id, 'D')), "messages");
        return str(hi, "prec") == "P" && str(lo, "prec") == "R" &&
               str(lo, "body").find("RR " + low_dest) != std::string::npos &&
               str(hi, "body").find("ZOT ") == std::string::npos &&
               str(lo, "body").find("ZOT " + low_dest) != std::string::npos &&
               str(lo, "body").find("\r\nBT\r\nABCDE\r\nBT") != std::string::npos;
    }), "ACP127 152.f, 207.b; ACP131 ZOT", "encoded split follows external ZOT instruction");

    // ACP 127(G) §151.b and note 1; ACP 126(C) §§308.a, 309.a,c:
    // when the equipment can interrupt, dispatch FLASH and retry the
    // interrupted copy intact. Service FLASH permission is an appliance gate.
    const auto interrupt_tables = Services::from_texts(
        {{"mars", change(mars, "\"operator_hold\": \"flash\"", "\"operator_hold\": \"none\"")}, {"amateur", ham}}, nullptr);
    for (auto& [name, core] : nodes) core->set_services(interrupt_tables);
    int flash_case = 0;
    for (auto [svc, prefix, allowed, capability, fallback, manual] : {
             std::tuple{"mars", 'M', true, 1, "next_message", false},
             std::tuple{"amateur", 'H', false, 1, "next_message", false},
             std::tuple{"mars", 'M', true, 0, "next_message", false},
             std::tuple{"mars", 'M', true, -1, "next_message", false},
             std::tuple{"mars", 'M', true, 0, "operator_break", true},
             std::tuple{"mars", 'M', true, -1, "operator_break", false},
             std::tuple{"mars", 'M', true, 0, "frame_boundary", false}}) {
        wire.frame_stop = std::string(fallback) == "frame_boundary";
        const auto selected = Services::from_texts(
            {{"mars", change(change(mars, "\"operator_hold\": \"flash\"", "\"operator_hold\": \"none\""),
                                  "\"next_message\"", std::string("\"") + fallback + "\"")},
             {"amateur", ham}}, nullptr);
        at('C').set_services(selected);
        wire.interrupt_capability = capability;
        const int attempts = wire.interrupt_attempts;
        const auto low = str(queue('C', svc, address(prefix, 'H'), "LOWER COPY"), "id");
        wire.pause(low);
        if (!expect(eventually([&] { tick(); return wire.waiting_for_interrupt.load(); }),
                    "ACP127 151.b", "lower-precedence copy is in flight")) continue;
        const int before = wire.interrupted;
        Frame arriving;
        arriving.src = address(prefix, 'B');
        arriving.dst = address(prefix, 'C');
        arriving.id = "TEST-FLASH-" + std::to_string(++flash_case);
        arriving.body = formal(prefix, 'B', 'F', 'Z', "0074", false);
        arriving.prec = 'Z';
        ModemDecode burst;
        burst.bytes = encode(arriving);
        burst.source = "fixture link";
        burst.service = svc;
        burst.live = true;
        wire.endpoints.at('C').on_decode(burst);
        wire.endpoints.at('C').on_rx(burst.bytes);
        const auto has_event = [&](const std::string& id, const std::string& text) {
            const auto events = at('C').events(0, 10000);
            return std::any_of(events.begin(), events.end(), [&](const auto& event) {
                return event.msg_id == id && event.text.find(text) != std::string::npos;
            });
        };
        if (manual) {
            expect(eventually([&] {
                tick();
                const auto found = legs('C', arriving.id);
                return !found.empty() && has_event(id_of(found.begin()->second), "break in with repeated hyphens");
            }), "ACP126 309.b", "manual break-in gives the operator the simplex instruction");
            if (wire.stop_parked('C')) wire.endpoints.at('C').on_manual_break();
        }
        if (allowed && capability != 1 && !wire.frame_stop && !manual) {
            // ACP 127(G) §151.b note 1 and ACP 126(C) §309.a:
            // equipment without break-in must not be asked to stop a transfer.
            const bool queued = eventually([&] {
                tick();
                return !legs('C', arriving.id).empty();
            });
            // The core checks break-in every 100 ms on its own thread.
            const bool attempted = eventually([&] {
                tick();
                return wire.interrupt_attempts != attempts;
            }, 350);
            expect(queued && !attempted && wire.waiting_for_interrupt,
                   "ACP127 151.b n.1; ACP126 309.a",
                   capability == 0 ? "explicit no capability prevents break-in attempts"
                                   : "unreported capability prevents break-in attempts");
            wire.pause({});
            expect(eventually([&] {
                tick();
                return wire.transmissions[low] == 1;
            }), "ACP126 309.a", "the active transfer completes intact");
        } else if (allowed) {
            const bool preempted = eventually([&] { tick(); return wire.interrupted == before + 1; });
            expect(preempted, "ACP127 151.b; ACP126 308.a", "eligible FLASH interrupts an in-flight lower copy");
            wire.pause({});  // release the fixture after a red baseline
            expect(eventually([&] {
                tick();
                const auto found = legs('C', arriving.id);
                if (found.empty()) return false;
                const auto high = id_of(found.begin()->second);
                const auto urgent = std::find(wire.delivered_ids.begin(), wire.delivered_ids.end(), high);
                const auto normal = std::find(wire.delivered_ids.begin(), wire.delivered_ids.end(), low);
                return urgent != wire.delivered_ids.end() && normal != wire.delivered_ids.end() &&
                       urgent < normal && wire.transmissions[low] == 1;
            }), "ACP126 309.c", "FLASH goes before the intact retransmission of the interrupted ID");
        } else {
            const auto refused = eventually([&] {
                tick();
                const auto found = legs('C', arriving.id);
                return !found.empty() && str(found.begin()->second, "state") == "refused";
            });
            expect(refused && wire.interrupted == before && wire.transmissions[low] == 0,
                   "ACP127 151.b / service flash_allowed", "disabled FLASH leaves the existing transfer in flight");
            wire.pause({});
            expect(eventually([&] { tick(); return wire.transmissions[low] == 1; }),
                   "ACP126 308.a / service flash_allowed", "lower-precedence copy completes without interruption");
        }
        if (allowed) {
            expect(eventually([&] {
                tick();
                const auto found = legs('C', arriving.id);
                return !found.empty() && has_event(id_of(found.begin()->second), "FLASH queue-to-air wait:");
            }), "ACP121 367 / service flash_fallback", "FLASH queue-to-air wait recorded");
            if (capability != 1)
                expect(wire.interrupt_attempts == attempts, "ACP126 309.a", "fallback never calls immediate stop");
        }
    }
    // ACP 127(G) §§151, 202.a and ACP 126(C) §§307.c(2), 308:
    // retain precedence, individual framing and acknowledgment obligations.
    // Session reuse and its limit come from the service plan.
    wire.managed = true;
    const auto qsl_batch = change(mars, "\"batching\": \"per_message\"",
                                  "\"batching\": \"same_hop\", \"batch_limit\": 2");
    const auto frame_batch = change(change(change(qsl_batch, "\"frame_ack\": false", "\"frame_ack\": true"),
                                          "\"delivery_close\": \"qsl\"", "\"delivery_close\": \"frame_ack\""),
                                    "\"acks\": \"none\"", "\"acks\": \"pna1\"");
    const auto batch_tables = Services::from_texts({{"mars", frame_batch}, {"amateur", ham}}, nullptr);
    expect(batch_tables->valid("mars"), "service batching", "same_hop loads with a positive limit");
    for (auto& [name, core] : nodes) core->set_services(batch_tables);
    const auto put = [&](const char* service, char prefix, char peer, const char* body, char precedence = 'R') {
        return str(queue('C', service, address(prefix, peer), body, precedence), "id");
    };
    const auto sessions = [&](const std::string& id) -> const std::vector<int>& {
        return wire.message_connections[id];
    };
    const auto first_session = [&](const std::string& id) {
        return sessions(id).empty() ? 0 : sessions(id).front();
    };
    const auto park = [&](const std::string& id) {
        wire.pause(id);
        return eventually([&] { tick(); return wire.waiting_for_interrupt.load(); });
    };
    call(at('C'), {{"cmd", "emcon"}, {"on", "Y"}});
    const auto first = put("mars", 'M', 'G', "BATCH FIRST");
    wire.pause(first);
    call(at('C'), {{"cmd", "emcon"}, {"on", "N"}});
    expect(park(first), "service batching", "first connection has an active message");
    const auto second = put("mars", 'M', 'G', "BATCH SECOND", 'P');
    const auto third = put("mars", 'M', 'G', "BATCH THIRD");
    const auto other_service = put("amateur", 'H', 'G', "OTHER SERVICE");
    const auto other_hop = put("mars", 'M', 'H', "OTHER HOP");
    wire.suppress_ack = first;
    wire.pause({});
    expect(eventually([&] {
        tick();
        return first_session(first) && first_session(second) && first_session(third) &&
               first_session(other_service) && first_session(other_hop);
    }), "service batching", "queued traffic drains on simulated connections");
    expect(first_session(second) == first_session(first) &&
               first_session(third) != first_session(first) &&
               first_session(other_service) != first_session(first) &&
               first_session(other_hop) != first_session(first),
           "service batching", "same service and hop share a connection, limited to two messages");
    expect(eventually([&] {
        tick();
        return str(detail(at('C'), second, "messages"), "state") == "acked";
    }) && str(detail(at('C'), first, "messages"), "state") != "acked",
           "ACP127 202.a / service batching", "one missing frame ACK leaves the sibling independently acknowledged");
    wire.suppress_ack.clear();

    call(at('C'), {{"cmd", "emcon"}, {"on", "Y"}});
    const auto held_batch = put("mars", 'M', 'G', "ACTIVE BEFORE HIGHER");
    wire.pause(held_batch);
    call(at('C'), {{"cmd", "emcon"}, {"on", "N"}});
    expect(park(held_batch), "ACP126 308", "mid-batch arrival test holds the active message");
    const auto normal = put("mars", 'M', 'G', "WAITING WITHIN BATCH");
    const auto urgent = put("mars", 'M', 'H', "HIGHER FOR OTHER HOP", 'P');
    wire.pause({});
    expect(eventually([&] {
        tick();
        return first_session(held_batch) && first_session(normal) && first_session(urgent);
    }) && first_session(held_batch) < first_session(urgent) && first_session(urgent) < first_session(normal),
           "ACP126 308 / service batching", "higher precedence at another hop ends a batch after the active message");

    const auto ham_first = put("amateur", 'H', 'G', "PER MESSAGE FIRST");
    const auto ham_second = put("amateur", 'H', 'G', "PER MESSAGE SECOND");
    expect(eventually([&] { tick(); return first_session(ham_first) && first_session(ham_second); }) &&
               first_session(ham_first) != first_session(ham_second),
           "service batching", "per_message uses separate connections");

    call(at('C'), {{"cmd", "emcon"}, {"on", "Y"}});
    const auto drop = put("mars", 'M', 'G', "CONNECTION DROP FIRST");
    wire.pause(drop);
    call(at('C'), {{"cmd", "emcon"}, {"on", "N"}});
    expect(park(drop), "service batching", "park first message before testing a dropped connection");
    const auto after_drop = put("mars", 'M', 'G', "CONNECTION DROP SECOND");
    wire.suppress_ack = drop;
    wire.drop_connection = true;
    wire.pause({});
    expect(eventually([&] {
        tick();
        return sessions(drop).size() >= 2 && first_session(after_drop);
    }) && sessions(drop)[0] != sessions(drop)[1],
           "service batching", "drop requeues the unacknowledged original ID on a new connection");
    wire.suppress_ack.clear();
    expect(eventually([&] {
        tick();
        return str(detail(at('C'), drop, "messages"), "state") == "acked" &&
               str(detail(at('C'), after_drop, "messages"), "state") == "acked";
    }), "ACP127 202.a / service batching", "both independent copies still close after reconnect");
    expect(eventually([&] {
        tick();
        std::lock_guard<std::mutex> lock(wire.mutex);
        return !wire.connections.count('C');
    }), "service batching", "previous connection releases before the QSL-only batch");
    const auto qsl_tables = Services::from_texts({{"mars", qsl_batch}, {"amateur", ham}}, nullptr);
    for (auto& [name, core] : nodes) core->set_services(qsl_tables);
    call(at('C'), {{"cmd", "emcon"}, {"on", "Y"}});
    const auto qsl_first = put("mars", 'M', 'G', formal('M', 'C', 'G', 'R', "0076", false).c_str());
    const auto qsl_second = put("mars", 'M', 'G', formal('M', 'C', 'G', 'R', "0077", false).c_str());
    call(at('C'), {{"cmd", "emcon"}, {"on", "N"}});
    expect(eventually([&] { tick(); return first_session(qsl_first) && first_session(qsl_second); }) &&
               first_session(qsl_first) == first_session(qsl_second),
           "A07 / service batching", "QSL-only messages share the session but retain individual copies");
    expect(flag(queue('G', "mars", address('M', 'C'),
                      "TEST-MC-CM DE TEST-MG-CM//QSL _R_TEST-MC #0077 3331200/TEST-MG  //1200K"), "ok") &&
               eventually([&] { tick(); return at('C').out_receipt(qsl_second).has_value(); }) &&
               !at('C').out_receipt(qsl_first).has_value(),
           "A07 / service batching", "a sibling QSL never satisfies the other message");
    // ACP 126(C) §309.c and appliance rules A04, A09: replay one intact
    // message, with one delivery obligation for its original transport ID.
    wire.managed = false;
    wire.frame_stop = true;
    wire.interrupt_capability = 0;
    const auto boundary = [](std::string table) {
        return change(table, "\"next_message\"", "\"frame_boundary\"");
    };
    const auto boundary_mars = change(change(frame_batch,
        "\"same_hop\", \"batch_limit\": 2", "\"per_message\""),
        "\"operator_hold\": \"flash\"", "\"operator_hold\": \"none\"");
    const auto boundary_ham = change(ham, "\"flash_allowed\": false", "\"flash_allowed\": true");
    const auto boundary_tables = Services::from_texts(
        {{"mars", boundary(boundary_mars)}, {"amateur", boundary(boundary_ham)}}, nullptr);
    for (auto& [name, core] : nodes) core->set_services(boundary_tables);
    const auto events_for = [&](char node, const std::string& id, const std::string& starts) {
        const auto events = at(node).events(0, 10000);
        return std::count_if(events.begin(), events.end(), [&](const Event& event) {
            return event.msg_id == id && event.text.rfind(starts, 0) == 0;
        });
    };
    int serial_number = 80;
    for (auto [svc, prefix] : {std::pair{"mars", 'M'}, std::pair{"amateur", 'H'}}) {
        expect(flag(route('C', svc, prefix, 'H', 'H'), "ok"), "A04", "add the receiver as a direct relay leg");
        for (bool complete : {false, true}) {
            const auto body = formal(prefix, 'B', 'H', 'R', "00" + std::to_string(++serial_number), false);
            const auto input = str(queue('B', svc, address(prefix, 'C'), body), "id");
            std::string relay;
            if (!expect(eventually([&] {
                    tick();
                    relay = id_of(track('C', prefix, input, 'H'));
                    return !relay.empty();
                }), "A04", "one lower-precedence relay leg is queued")) continue;
            if (!expect(park(relay), "A09", "park the relay before its completion callback")) continue;
            std::string bytes;
            {
                std::lock_guard<std::mutex> lock(wire.mutex);
                for (const auto& packet : wire.pending) {
                    const auto frames = FrameParser{}.feed(packet.bytes);
                    if (!frames.empty() && frames.front().id == relay) bytes = packet.bytes;
                }
            }
            auto& receiver = wire.endpoints.at('H');
            if (complete) {
                wire.suppress_ack = relay;
                ModemDecode decode;
                decode.bytes = bytes;
                decode.source = "fixture link";
                decode.service = svc;
                decode.live = true;
                receiver.on_decode(decode);
                receiver.on_rx(bytes);
                expect(eventually([&] { tick(); return wire.ack_frames[relay] == 1; }) &&
                           events_for('C', relay, "acked by ") == 0 && at('H').get(relay).has_value(),
                       "A04/A09", "first complete copy arrives but its ACK is lost before the stop");
                wire.suppress_ack.clear();
            } else {
                // An incremental driver can hand up several physical frames
                // before it has a complete PNA1 envelope. No decode event yet.
                receiver.on_rx(bytes.substr(0, bytes.find('\n') + 5));
                expect(!at('H').get(relay) && wire.ack_frames[relay] == 0,
                       "A04/A09", "partial first transfer alone creates no delivery or ACK");
            }
            const int stopped = wire.interrupted;
            const auto flash = str(queue('C', svc, address(prefix, 'G'), "FRAME-STOP FLASH", 'Z'), "id");
            expect(eventually([&] {
                tick();
                return wire.interrupted == stopped + 1 && wire.transmissions[flash] > 0 &&
                       wire.transmissions[relay] > 0;
            }), "A09", "FLASH stops the relay and the whole original ID is resent");
            const bool settled = eventually([&] {
                tick();
                return str(detail(at('C'), input, "inbox"), "relay_state") == "relayed" &&
                       str(detail(at('H'), relay, "inbox"), "frame_ack") == "sent";
            }, 2500);
            const auto received = at('H').get(relay);
            const auto outbound = at('C').get(relay);
            // A lost ACK must be repeated on the wire. Each transport ID
            // still has one ACK record and one closure at the sender.
            expect(settled && events_for('C', relay, "acked by ") == 1 &&
                       legs('C', input).size() == 1 &&
                       wire.ack_frames[relay] >= (complete ? 2 : 1),
                   "A04/A09", "one ACK accepted and one relay leg closes; lost wire ACK is repeated");
            const auto rows = at('H').list(200);
            const bool mixed = std::any_of(rows.begin(), rows.end(),
                                           [&](const Message& row) { return row.id.rfind(relay + "-G", 0) == 0; });
            expect(received && outbound && received->world == svc && received->body == outbound->body &&
                       events_for('H', relay, "received ") == 1 && !mixed && processed_locally(at('H'), relay),
                   "A04/A09", "receiver records one intact delivery and no mixed copy");
            if (outbound) {
                const auto other = str(queue('C', svc, address(prefix, 'H'), outbound->body), "id");
                expect(other != relay && eventually([&] { tick(); return at('H').get(other).has_value(); }) &&
                           at('H').get(other)->body == outbound->body &&
                           processed_locally(at('H'), other) && events_for('H', other, "received ") == 1,
                       "A04/A09", "same content with a different ID is delivered separately");
            }
        }
    }
    expect(wire.invalid == 0, "A06/T02", "split traffic stays within its service and fixture topology");
    for (auto& [name, core] : nodes) {
        bbs::stop(*core);
        core->stop();
    }
    std::cout << "NETWORK seed 127126, stations A-H, baseline MARS delivered 4 with 1 unroutable and 1 held notice, amateur delivered 2 with 1 unroutable and 1 FLASH refusal\n";
}

}  // namespace

int main() {
    const auto root = fs::temp_directory_path() / ("pna-acp-routing-" + std::to_string(::getpid()));
    fs::create_directories(root);
    {
        Circuit net(root);
        exercise(net);
        policies(root);
        network(root);
    }
    fs::remove_all(root);

    return failures ? 1 : 0;
}
