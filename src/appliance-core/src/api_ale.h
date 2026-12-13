// The operator's ALE call (docs/api.md, "ALE calls"; Data link: link control,
// MIL-STD-188-141B D.4.2.8.1): ale_call_prepare, ale_call_confirm,
// ale_call_cancel, ale_calls and ale_call_release, from the kiosk's station
// book to the station controller's local socket. On the operator's y the core
// sends the controller one `claim` with `to` (greybeard-ale
// docs/station-controller.md, "ALE link control"): an operator claim, whose
// frames the controller keys through gale-key under control local, as every
// operator transmission is. Never under the standing grant `ale`, which covers
// only the answer to a call. The core places a call only on that y: no
// schedule, no automatic mode, no retry.
#pragma once

#include <map>
#include <optional>
#include <string>

namespace pna {
class AleHost;

// The reply for an ALE call, or nullopt when `cmd` isn't one.
std::optional<std::string> handle_ale(AleHost& core, const std::string& cmd, std::map<std::string, std::string>& req);

// ale_call_prepare, ale_call_confirm, ale_call_cancel, ale_calls or ale_call_release.
bool is_ale_call(const std::string& cmd);

// An individual ALE address (141B A.5.2.4): 1 to 15 of A-Z and 0-9. No `@`
// (AllCall, AnyCall, a net's fill) and no `?` (a wildcard): group calls,
// AllCall and AnyCall are not placed. The controller's own rule
// (tools/ale_ctl.py INDIVIDUAL_RE).
bool ale_individual(const std::string& to);

// Training's refusal of every ALE call: nothing is sent to the controller.
constexpr const char* kAleTraining = "training: no ALE call is placed in practice";

// How long the core waits on the controller: `status` (read), and `claim` or
// `release` (answered when queued, not when linked).
constexpr int kAleReadMs = 5000;
constexpr int kAleClaimMs = 15000;
// How many calls placed here ale_calls reports, newest first.
constexpr size_t kAleCallsKept = 8;
}  // namespace pna
