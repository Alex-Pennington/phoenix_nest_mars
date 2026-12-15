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

// An individual ALE address (141B A.5.2.4.4): 1 to 15 of A-Z and 0-9. No `@`
// (AllCall, AnyCall, a net's fill) and no `?` (a wildcard). The controller's
// own rule (tools/ale_ctl.py INDIVIDUAL_RE). A net address has the same
// structure (A.5.2.4.5). Collective calls are ale_address's.
bool ale_individual(const std::string& to);

// The call an ALE call's `to` names (docs/api.md, "ALE calls"; MIL-STD-188-141B
// Appendix A). `to` is one string:
//   individual  an individual (or net) address, ale_individual (A.5.2.4.4, A.5.2.4.5);
//   group       two or more individual addresses joined by commas, in call order: the
//               sequence of the called stations' own addresses (A.5.2.4.6), each at most
//               once, at most 12 ALE words in all and 5 unique first words (A.5.5.4.3);
//   allcall     the global AllCall `@?@` alone, or one or more selective AllCalls `@A@`
//               (A.5.2.4.7), more than one by group addressing (A.5.5.4.4);
//   anycall     the global AnyCall `@@?` alone, or one or more selective `@@A` or double
//               selective `@AB` AnyCalls (A.5.2.4.8), more than one by group addressing as for
//               the AllCall (A.5.5.4.5).
// Anything else is invalid, with why: a wildcard (A.5.2.4.9), the null address `@@@`
// (A.5.2.4.11), the in-link address `?@?` (A.5.2.4.12), and a list mixing kinds (A.5.5.4.4).
enum class AleCall { invalid, individual, group, allcall, anycall };
struct AleAddress {
    AleCall call = AleCall::invalid;
    std::string why;  // invalid: why not
};
AleAddress ale_address(const std::string& to);
// "individual", "group", "allcall", "anycall", or "" for invalid: the claim's and summary's `call`.
const char* ale_call_name(AleCall call);

// Training's refusal of every ALE call: nothing is sent to the controller.
constexpr const char* kAleTraining = "training: no ALE call is placed in practice";

// How long the core waits on the controller: `status` (read), and `claim` or
// `release` (answered when queued, not when linked).
constexpr int kAleReadMs = 5000;
constexpr int kAleClaimMs = 15000;
// How many calls placed here ale_calls reports, newest first.
constexpr size_t kAleCallsKept = 8;
}  // namespace pna
