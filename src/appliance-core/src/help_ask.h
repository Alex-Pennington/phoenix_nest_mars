// GUIDE's Ask: the question to the local help runner (docs/api.md, help_ask;
// greybeard-guide-agent docs/protocol.md). Pure pieces, so a test can drive
// them without a running station: the question JSON built from what the
// operator typed, what the screen showed and what the station holds, and the
// call to the runner.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pna {
namespace help {

// The station's read-only facts, the schema's `station` object.
struct Facts {
    std::string build, version, profile, language, emcon;
    std::vector<std::string> services, radios, receivers, errors;
};

// "2026-12-11T09:30:00Z".
std::string utc_iso(int64_t t);

// A string made safe to hand on: a frequency (a number with Hz, kHz, MHz or
// GHz) and any word that mixes letters with digits (a call, a serial, a
// channel id) become "[x]"; control characters become spaces; at most `max`
// bytes. Used on what the core itself gathers (the errors); what gale-web
// sends on the screen is passed as given.
std::string scrub(const std::string& s, size_t max = 200);

// A radio or receiver model name from the core's radio table, which is
// configured data and not operator text: control characters become spaces, a
// frequency pattern becomes "[x]" as a guard, at most `max` bytes. Letters
// mixed with digits are kept ("FT-897D"), so the help agent can tell the radio.
std::string model_name(const std::string& s, size_t max = 80);

// The question JSON: exactly the schema's fields, in the schema's order.
// `thread` (optional: 1 to 64 of A-Za-z0-9_-) continues the runner's
// conversation; `choice` (0 = none, else 1 to 9) is the number picked from the
// last answer's choices and needs a thread. Both are sent only when given; a
// thread or choice that does not have the shape is a refusal.
// `screen_json` is the text of {id, lines[], elements[{testid, text}]}: any
// other member, at any level, is dropped. False with *why for an empty
// question or a screen that does not have the shape.
bool build_question(const std::string& unit, int64_t now, const std::string& question, const std::string& screen_json,
                    const Facts& facts, std::string* out, std::string* why, const std::string& thread = "",
                    int choice = 0);

// Where the runner is: "host:port" (default 127.0.0.1:7381). False when it
// is not that.
bool parse_runner(const std::string& addr, std::string* host, int* port);

// POST `body` (JSON) to http://host:port/path, waiting at most timeout_ms in
// all. True with the HTTP status and body when an answer came; false with
// *why when none did (refused, no route, timed out, closed).
bool post_json(const std::string& host, int port, const std::string& path, const std::string& body, int timeout_ms,
               int* status, std::string* reply, std::string* why);

// The reply to gale-web. The runner's answer is passed on member for member
// when it has the answer schema's shape; anything else, or no answer, is
// status "not-reachable". A 4xx from the runner (it refused the question's
// shape) is status "refused". That includes the answer's `thread` and
// `choices`, which pass on as the runner gave them. `lines` is empty then: the words come from the
// language sheet.
std::string answer_reply(bool got, int http_status, const std::string& body);

}  // namespace help
}  // namespace pna
