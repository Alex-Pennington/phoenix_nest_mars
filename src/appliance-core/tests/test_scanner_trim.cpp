// scanner_trim (docs/api.md): forwarded to the scanner's control socket as
// `trim on|off`; the reply is the scanner's. The core keeps no trim of its own.
#include "../src/link_monitor.h"
#include "radio_calls_fixture.h"

using namespace rc;

int main() {
    Scratch s("pna_scanner_trim");
    auto core = make_core(s.dir);

    // No scanner socket: refused before anything is sent.
    pna::JsonValue v = parsed(api(*core, R"({"cmd":"scanner_trim","on":"Y"})"));
    CHECK(!okv(v) && contains(str(v, "error"), "link-socket"));

    bool trim = false;
    bool mars = false;
    FakeSocket sc((s.dir / "scan.sock").string(), [&](const std::string& line) -> std::string {
        if (line == "status")
            return std::string(R"({"ok":true,"state":"scan","world":"amateur","trim_available":true,"trim_active":)") +
                   (trim ? "true" : "false") + "}";
        if (line == "trim on" || line == "trim off") {
            if (mars) return R"({"ok":false,"error":"trim: no trim file in the mars world"})";
            trim = line == "trim on";
            return std::string(R"({"ok":true,"trim_active":)") + (trim ? "true" : "false") +
                   R"(,"windows":3,"channels":7})";
        }
        return R"({"ok":false,"error":"unknown command"})";
    });
    auto lm = std::make_shared<pna::LinkMonitor>((s.dir / "scan.sock").string(), 60000);
    lm->poll_once();
    core->set_link_monitor(lm);

    // On, with the line API's Y and with a JSON boolean.
    v = parsed(api(*core, R"({"cmd":"scanner_trim","on":"Y"})"));
    CHECK(okv(v) && bl(v, "trim_active") && nm(v, "windows") == 3 && nm(v, "channels") == 7);
    CHECK(bl(sub(parsed(api(*core, R"({"cmd":"scanner_status"})")), "scanner"), "trim_active"));
    v = parsed(api(*core, R"({"cmd":"scanner_trim","on":false})"));
    CHECK(okv(v) && has(v, "trim_active") && !bl(v, "trim_active"));
    v = parsed(api(*core, R"({"cmd":"scanner_trim","on":true})"));
    CHECK(okv(v) && bl(v, "trim_active"));
    v = parsed(api(*core, R"({"cmd":"scanner_trim","on":"n"})"));
    CHECK(okv(v) && !bl(v, "trim_active"));

    // The scanner's refusal comes back as it gave it.
    mars = true;
    v = parsed(api(*core, R"({"cmd":"scanner_trim","on":"Y"})"));
    CHECK(!okv(v) && contains(str(v, "error"), "mars world"));

    // A bad or missing `on`: refused here, never sent.
    size_t before = sc.lines().size();
    for (const char* bad : {R"({"cmd":"scanner_trim"})", R"({"cmd":"scanner_trim","on":"maybe"})",
                            R"({"cmd":"scanner_trim","on":"Y\nrelease"})"}) {
        v = parsed(api(*core, bad));
        CHECK(!okv(v) && contains(str(v, "error"), "on:"));
    }
    CHECK(sc.lines().size() == before);

    // What went down the socket: the orders only, word for word.
    std::vector<std::string> orders;
    for (auto& l : sc.lines())
        if (l != "status") orders.push_back(l);
    CHECK(orders.size() == 5);
    if (orders.size() == 5) {
        CHECK(orders[0] == "trim on" && orders[1] == "trim off" && orders[2] == "trim on");
        CHECK(orders[3] == "trim off" && orders[4] == "trim on");
    }

    core.reset();
    return check::report("test_scanner_trim");
}
