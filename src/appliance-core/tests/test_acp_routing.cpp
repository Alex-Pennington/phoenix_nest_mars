// Rule IDs refer to docs/review/acp-routing-rules.md.
#include "../src/api_server.h"
#include "../src/bbs.h"
#include "../src/core.h"
#include "../src/json.h"
#include "../src/loopback_modem.h"
#include "services_fixture.h"

#include <chrono>
#include <filesystem>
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
bool eventually(Predicate ready) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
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

}  // namespace

int main() {
    const auto root = fs::temp_directory_path() / ("pna-acp-routing-" + std::to_string(::getpid()));
    fs::create_directories(root);
    {
        Circuit net(root);
        exercise(net);
    }
    fs::remove_all(root);

    // These cases are specified here so their authority remains part of the test report.
    std::cout << "SKIP O01/R04/R05: A requests a formal acknowledgment under the approved circuit profile;"
                 " B and C respond using that profile's receipt and acknowledgment mapping.\n";
    std::cout << "SKIP O02/R06/R07: queue the designated operator-hold precedence with B unattended;"
                 " check it stays pending until the prescribed handling procedure acts.\n";
    std::cout << "SKIP O03/R10/R11: B classifies the unroutable case as unresolved misrouting;"
                 " verify the authorized responder asks A to protect delivery.\n";
    std::cout << "SKIP O04/R02/R03: discharge each formal destination only when the MARS profile's"
                 " required completion evidence is recorded.\n";
    return failures ? 1 : 0;
}
