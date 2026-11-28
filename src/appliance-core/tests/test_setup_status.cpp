// setup_status on the running station (docs/api.md, "First start"): a screen
// asks it on every load, so the station answers it, never "unknown cmd".
#include "radio_calls_fixture.h"

using namespace rc;

int main() {
    Scratch s("pna_setup_status");
    auto core = make_core(s.dir, "STA-A");

    pna::JsonValue v = parsed(api(*core, R"({"cmd":"setup_status"})"));
    CHECK(okv(v));
    CHECK(has(v, "setup_needed") && !bl(v, "setup_needed"));
    CHECK(str(v, "call") == "STA-A");
    CHECK(!str(v, "next").empty());
    CHECK(str(v, "store_mode") == "real");

    // setup_station is refused on a box whose call is set, in words.
    v = parsed(api(*core, R"({"cmd":"setup_station","call":"STA-B"})"));
    CHECK(!okv(v) && contains(str(v, "error"), "already set to STA-A"));
    CHECK(!contains(str(v, "error"), "unknown cmd"));

    // Training on: still the real box's answer.
    CHECK(okv(parsed(api(*core, R"({"cmd":"training","on":"Y"})"))));
    v = parsed(api(*core, R"({"cmd":"setup_status"})"));
    CHECK(okv(v) && !bl(v, "setup_needed") && str(v, "call") == "STA-A");
    CHECK(okv(parsed(api(*core, R"({"cmd":"training","on":"N"})"))));

    // The unknown-cmd hint names it.
    CHECK(contains(api(*core, R"({"cmd":"nope"})"), "setup_status"));

    core.reset();
    return check::report("test_setup_status");
}
