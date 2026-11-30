// The round-trip test (docs/api.md, "Round-trip test"; Application): the
// kiosk's STEPS "Run test". roundtrip_status reads the harness's summaries
// and gale-roundtrip.service's state; roundtrip_start creates the trigger file
// that greybeard-ale's root path unit watches. The core never runs the test,
// needs no sudo and passes nothing to the unit.
#pragma once

#include <map>
#include <optional>
#include <string>

namespace pna {
class Core;

struct RoundtripConfig {
    std::string dir = "/var/lib/gale-roundtrip";         // --roundtrip-dir
    std::string trigger = "/run/gale-roundtrip/start";   // --roundtrip-trigger
    // The program asked for the unit's state, with a fixed argv and no shell.
    // Only the tests change it (a fake systemctl); no setting names it.
    std::string systemctl = "/usr/bin/systemctl";
    int systemctl_ms = 2000;
};

void set_roundtrip_config(const RoundtripConfig& c);
RoundtripConfig roundtrip_config();

// A round-trip call: roundtrip_status or roundtrip_start.
bool is_roundtrip_call(const std::string& cmd);

// The reply for a round-trip call, or nullopt when `cmd` isn't one. In
// training the status answers the same and the start is refused.
std::optional<std::string> handle_roundtrip(Core& core, const std::string& cmd,
                                            std::map<std::string, std::string>& req, bool training);

constexpr const char* kRoundtripUnit = "gale-roundtrip.service";
constexpr const char* kRoundtripNoConfirm = "confirm=Y is the operator's y: nothing is started";
constexpr const char* kRoundtripTraining =
    "training: the round-trip test keys the real radios and is not run in practice";
constexpr const char* kRoundtripEmcon = "EMCON is on: nothing keys";
constexpr const char* kRoundtripNotConfirmed =
    "the dummy load is not confirmed on this station: confirm it on STEPS (Dummy load confirmed, Enter) first";
constexpr const char* kRoundtripRunning = "a round-trip test is already running";
constexpr const char* kRoundtripNoUnit = "this station has no round-trip unit";
constexpr long kRoundtripMaxBytes = 16 * 1024;  // a summary file over this is not read
}  // namespace pna
