// The station-wide calls that need nothing of a message core (ale_host.h):
// status, emcon, rx_raw, voice_audio, station_log, setup_status and
// setup_station. A host with no messages answers them from AleHost's
// defaults (zero counts, an empty log). The messaging core's own API answers
// the same calls through this.
#pragma once

#include <map>
#include <optional>
#include <string>

namespace pna {

class AleHost;

// The reply for one of those calls, or nullopt when `cmd` isn't one.
std::optional<std::string> handle_station(AleHost& host, const std::string& cmd,
                                          std::map<std::string, std::string>& req);

// `status` (docs/api.md, status).
std::string status_reply(AleHost& host);

}  // namespace pna
