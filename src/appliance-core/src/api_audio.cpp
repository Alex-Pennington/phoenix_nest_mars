#include "api_audio.h"

#include "ale_host.h"
#include "gale_key.h"
#include "json.h"

#include <cmath>

namespace pna {

namespace {

constexpr const char* kNoController =
    "no station controller is set up for this station (controller-socket): no audio setup to read or set";

std::string err(const std::string& why) {
    JsonWriter w;
    w.begin_object().field("ok", false).field("error", why).end_object();
    return w.str();
}

// A name the controller's table or the card gives: printable ASCII, no quote or backslash.
bool plain(const std::string& v, size_t max) {
    if (v.empty() || v.size() > max) return false;
    for (unsigned char c : v)
        if (c < 0x20 || c > 0x7e || c == '"' || c == '\\') return false;
    return true;
}

// The controller's reply as the kiosk reads it: its members, with the radios as it gave them. An
// answer that does not parse, or that refuses, is the controller's reason.
std::string pass(const GaleKeyReply& r) {
    if (!r.answered) return err("the station controller did not answer: " + r.reason);
    if (!r.ok) {
        const JsonValue* x = r.body.get("reason");
        const JsonValue* e = r.body.get("error");
        std::string why = r.reason;
        if (x && x->type == JsonValue::Type::String) why = x->s;
        else if (e && e->type == JsonValue::Type::String) why = e->s;
        return err(why.empty() ? "the station controller refused, and gave no reason" : why);
    }
    JsonWriter w;
    w.begin_object().field("ok", true);
    if (const JsonValue* radios = r.body.get("radios")) w.raw("radios", json_text(*radios));
    for (const char* k : {"radio", "direction", "control", "card"})
        if (const JsonValue* x = r.body.get(k); x && x->type == JsonValue::Type::String) w.field(k, x->s);
    if (const JsonValue* x = r.body.get("percent"); x && x->type == JsonValue::Type::Number)
        w.field("percent", static_cast<int>(std::lround(x->n)));
    w.end_object();
    return w.str();
}

}  // namespace

bool is_audio_call(const std::string& cmd) { return cmd == "audio_status" || cmd == "audio_set"; }

std::optional<std::string> handle_audio(AleHost& core, const std::string& cmd, std::map<std::string, std::string>& req) {
    if (!is_audio_call(cmd)) return std::nullopt;
    GaleKey* gk = core.gale_key();
    if (!gk) return err(kNoController);
    if (cmd == "audio_status") return pass(gk->ask_within("{\"cmd\":\"audio\"}", kAudioReadMs));
    const std::string radio = req["radio"], dir = req["direction"], control = req["control"];
    if (!plain(radio, 32)) return err("radio: the radio's name (audio_status radios)");
    if (dir != "capture" && dir != "playback")
        return err("direction: capture (the receive level) or playback (the transmit drive)");
    const std::string pct = req["percent"];
    bool digits = !pct.empty() && pct.size() <= 3;
    for (char c : pct)
        if (c < '0' || c > '9') digits = false;
    if (!digits || std::stoi(pct) > 100) return err("percent: a whole number from 0 to 100");
    if (!control.empty() && !plain(control, 64)) return err("control: a control name audio_status shows");
    JsonWriter q;
    q.begin_object().field("cmd", "audio_set").field("radio", radio).field("direction", dir).field("percent", std::stoi(pct));
    if (!control.empty()) q.field("control", control);
    q.end_object();
    return pass(gk->ask_within(q.str(), kAudioSetMs));
}

}  // namespace pna
