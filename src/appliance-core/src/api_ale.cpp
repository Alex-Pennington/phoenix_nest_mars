#include "api_ale.h"

#include "ale_host.h"
#include "channels.h"
#include "gale_key.h"
#include "json.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <deque>
#include <mutex>
#include <optional>
#include <set>

namespace pna {

namespace {

constexpr const char* kNoController =
    "no station controller is set up for this station (controller-socket): no ALE call is placed";
constexpr const char* kNotAddress =
    "to is an individual ALE address (1 to 15 of A-Z and 0-9), a group call (individual addresses joined by commas), "
    "an AllCall (@?@, or selective @A@) or an AnyCall (@@?, selective @@A, double selective @AB)";

// A call the operator placed here: the controller's claim, and what was asked.
struct Placed {
    std::string claim, to, service, channel, placed;
};

// The calls placed, per core (a loopback pair has two), newest first.
std::mutex g_mu;
std::map<const AleHost*, std::deque<Placed>> g_placed;

std::string err(const std::string& why) {
    JsonWriter w;
    w.begin_object().field("ok", false).field("error", no_frequency(why)).end_object();
    return w.str();
}

std::string now_text() {
    char b[32];
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    gmtime_r(&t, &tm);
    std::strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &tm);
    return b;
}

const JsonValue* member(const JsonValue& v, const char* k) { return v.is_object() ? v.get(k) : nullptr; }
bool bool_of(const JsonValue& v, const char* k) {
    const JsonValue* x = member(v, k);
    return x && x->type == JsonValue::Type::Bool && x->b;
}

std::string str_of(const JsonValue& v, const char* k) {
    const JsonValue* x = member(v, k);
    return x && x->type == JsonValue::Type::String ? no_frequency(x->s) : std::string();
}

// A finite number to 0.1 (the controller's reply start and Twr, ms), as JSON text; "null" otherwise.
std::string ms_text(const JsonValue* x) {
    if (!x || x->type != JsonValue::Type::Number || !std::isfinite(x->n)) return "null";
    char b[40];
    std::snprintf(b, sizeof b, "%.1f", x->n);
    return b;
}

// The terms the controller names as not in the reply start: each a lower-case name ([a-z_], 1 to 32), as
// JSON text; anything else is left out.
std::string terms_text(const JsonValue* x) {
    std::string out = "[";
    if (x && x->is_array())
        for (auto& t : x->arr) {
            if (t.type != JsonValue::Type::String || t.s.empty() || t.s.size() > 32) continue;
            bool ok = true;
            for (char c : t.s) ok = ok && ((c >= 'a' && c <= 'z') || c == '_');
            if (ok) out += (out.size() > 1 ? ",\"" : "\"") + t.s + "\"";
        }
    return out + "]";
}

// One way of an LQA measurement, as the controller gives it: "BER/SINAD" (an outcome's lqa) or {"ber":B,"sinad":S}
// (its LQA store). Each a code 0 to 30 (MIL-STD-188-141B Table A-XIII; SINAD in dB), else -1: 31 is no measurement,
// and anything else is not one.
void lqa_way(const JsonValue* x, int& ber, int& sinad) {
    ber = sinad = -1;
    auto code = [](double v) { return std::isfinite(v) && v >= 0 && v <= 30 && v == std::floor(v) ? int(v) : -1; };
    if (x && x->type == JsonValue::Type::String) {
        int b = -1, s = -1;
        char tail = 0;
        if (std::sscanf(x->s.c_str(), "%d/%d%c", &b, &s, &tail) == 2) {
            ber = code(b);
            sinad = code(s);
        }
    } else if (x && x->is_object()) {
        const JsonValue* b = x->get("ber");
        const JsonValue* s = x->get("sinad");
        if (b && b->type == JsonValue::Type::Number) ber = code(b->n);
        if (s && s->type == JsonValue::Type::Number) sinad = code(s->n);
    }
}

// The measurement both ways, as JSON text (the contract's AleLqa), from an object with rx and tx (an outcome's lqa,
// or an LQA store entry): rx how this station heard the other, tx how the other heard this station; "null" when
// there is no object.
std::string lqa_text(const JsonValue* x) {
    if (!x || !x->is_object()) return "null";
    int v[4];
    lqa_way(x->get("rx"), v[0], v[1]);
    lqa_way(x->get("tx"), v[2], v[3]);
    std::string out = "{";
    const char* keys[4] = {"rx_ber", "rx_sinad", "tx_ber", "tx_sinad"};
    for (int i = 0; i < 4; i++)
        out += std::string(i ? "," : "") + "\"" + keys[i] + "\":" + (v[i] < 0 ? "null" : std::to_string(v[i]));
    return out + "}";
}

std::string silence(const GaleKeyReply& r) {
    return "the station controller isn't answering: " +
           (r.reason.empty() ? std::string("no reply") : no_frequency(r.reason));
}
std::string refusal(const GaleKeyReply& r, const char* none) {
    std::string why = r.reason.empty() ? str_of(r.body, "error") : no_frequency(r.reason);
    return "the station controller: " + (why.empty() ? std::string(none) : why);
}

// The controller's `status`, or ok false with why.
bool read_status(GaleKey& gk, JsonValue& out, std::string* why) {
    GaleKeyReply r = gk.ask_within("{\"cmd\":\"status\"}", kAleReadMs);
    if (!r.answered) {
        *why = silence(r);
        return false;
    }
    if (!r.ok) {
        *why = refusal(r, "it refused status, and gave no reason");
        return false;
    }
    out = r.body;
    return true;
}

// Why this station has no ALE link control now, or "" (status.ale).
std::string no_ale(const JsonValue& st) {
    const JsonValue* ale = member(st, "ale");
    if (!ale || !ale->is_object()) return "the station controller reports no ALE link control";
    if (str_of(*ale, "radio").empty()) {
        const std::string why = str_of(*ale, "why");
        return "no ALE link control on this station" + (why.empty() ? std::string() : ": " + why);
    }
    return "";
}

// Why a collective call (group, AllCall or AnyCall) cannot carry the options asked for, or "".
std::string collective_refusal(AleCall call, bool follow_on, bool poll, bool select) {
    const std::string what = call == AleCall::group ? "a group call" : call == AleCall::allcall ? "an AllCall" : "an AnyCall";
    if (follow_on) {
        if (call == AleCall::group)
            return "follow_on is an AQC-ALE follow-on, and AQC-ALE has no group call (MIL-STD-188-141B A.5.2.4.6, "
                   "A.5.8.1.4.3)";
        if (call == AleCall::allcall)
            return "follow_on moves a link, and an AllCall makes no handshake and no link (MIL-STD-188-141B A.5.5.4.4)";
        return "follow_on moves the link with the one station called, and an AnyCall names no station (MIL-STD-188-141B "
               "A.5.2.4.8)";
    }
    if (poll) {
        if (call == AleCall::allcall)
            return "lqa_poll asks for a response, and an AllCall requests none (MIL-STD-188-141B A.5.2.4.7, A.5.5.4.4)";
        return "lqa_poll reports one station's measurement both ways, and " + what +
               " is answered in slots by several (MIL-STD-188-141B A.5.5.4.1)";
    }
    if (select) return "lqa_select ranks channels by one station's LQA, and " + what + " names no one station: choose the channel";
    return "";
}

std::string prepare_reply(AleHost& core, GaleKey& gk, std::map<std::string, std::string>& req) {
    const std::string service = req["service"], to = req["to"];
    if (service.empty()) return err("give the service the ALE call is in (service)");
    const AleAddress address = ale_address(to);
    if (address.call == AleCall::invalid) return err(std::string(kNotAddress) + ": " + address.why);
    const auto follow_on = req.find("follow_on");
    if (follow_on != req.end() && follow_on->second != "voice" && follow_on->second != "data")
        return err("follow_on must be voice or data");
    if (core.emcon()) return err("EMCON is on: no ALE call is placed until it is off; nothing sent");
    const auto amd = req.find("amd");
    if (amd != req.end()) {
        // Expanded-64 (MIL-STD-188-141B A.5.7.2.3, Table A-XV).
        const auto& text = amd->second;
        if (text.empty() || text.size() > 90 ||
            std::any_of(text.begin(), text.end(), [](unsigned char c) { return c < ' ' || c > '_'; }))
            return err("amd must be 1 to 90 characters from ASCII space through underscore; nothing sent");
        if (follow_on != req.end()) return err("amd cannot be combined with follow_on; nothing sent");
    }
    // Each LQA option is Y or N, as the kiosk sends every flag (gale-web core/api.ts encode), or true or false.
    bool chosen[2] = {false, false};
    int n = 0;
    for (const char* option : {"lqa_poll", "lqa_select"}) {
        const auto it = req.find(option);
        bool& on = chosen[n++];
        if (it == req.end()) continue;
        if (it->second == "Y" || it->second == "true") on = true;
        else if (it->second != "N" && it->second != "false")
            return err(std::string(option) + " must be Y or N");
    }
    const bool poll = chosen[0];
    const bool select = chosen[1];
    if (amd != req.end() && poll) return err("amd cannot be combined with lqa_poll; nothing sent");
    if (address.call != AleCall::individual)
        if (std::string why = collective_refusal(address.call, follow_on != req.end(), poll, select); !why.empty())
            return err(why + "; nothing sent");
    JsonValue st;
    std::string why;
    if (!read_status(gk, st, &why)) return err(why + "; not prepared");
    if (why = no_ale(st); !why.empty()) return err(why + "; not prepared");
    const auto& ale = *member(st, "ale");
    if (poll && !bool_of(ale, "lqa_poll")) return err("lqa_poll is unavailable on this station");
    if (select && !bool_of(ale, "lqa_select")) return err("lqa_select is unavailable on this station");
    if (select && !req["channel"].empty())
        return err("choose either an explicit channel or LQA selection");
    // The channel the call goes on. The operator may pick one of the service's channels (BOOK's pick; the
    // calling station chooses the channel it calls on, MIL-STD-188-141B A.5.5.2.3): it must be a channel of
    // the service in this core's channel plan, and the controller checks it again as it checks every claim's
    // channel. Without a pick, the controller's send channel for the service, as before. The claim names it,
    // so the call goes where the y said.
    std::string channel;
    bool ranked = false;
    if (select) {
        JsonWriter q;
        q.begin_object().field("cmd", "ale_lqa_channel").field("service", service).field("to", to).end_object();
        const auto r = gk.ask_within(q.str(), kAleReadMs);
        if (!r.answered) return err(silence(r) + "; not prepared");
        if (!r.ok) return err(refusal(r, "it refused LQA selection") + "; not prepared");
        channel = str_of(r.body, "channel");
        const auto c = core.channel_plan() ? core.channel_plan()->by_label(channel) : std::nullopt;
        if (!c || c->world != service)
            return err("the LQA channel is unavailable in this service's channel plan");
        ranked = bool_of(r.body, "ranked");
    } else if (const std::string pick = no_frequency(req["channel"]); !pick.empty()) {
        std::optional<Channel> c = core.channel_plan() ? core.channel_plan()->by_label(pick) : std::nullopt;
        if (!c || c->world != service)
            return err("channel `" + pick + "` is not a channel of " + service + " in the channel plan; not prepared");
        channel = c->label.empty() ? c->name : c->label;
    } else {
        const JsonValue* sc = member(st, "send_channel");
        channel = sc ? str_of(*sc, service.c_str()) : std::string();
    }
    if (channel.empty())
        return err("the station controller names no send channel for " + service + ": no ALE call in it; not prepared");
    GaleKey::Held h;
    h.service = service;
    h.item.service = service;
    h.item.to = to;
    h.item.channel = channel;
    if (follow_on != req.end()) h.follow_on = follow_on->second;
    if (amd != req.end()) h.amd = amd->second;
    h.ale_lqa_poll = poll;
    int expires_s = 0;
    const std::string id = gk.hold_ale_call(h, &expires_s);
    JsonWriter w;
    w.begin_object().field("ok", true).field("prepare_id", id).field("expires_s", expires_s);
    w.begin_object("confirm")
        .field("kind", "ale_call")
        .field("to", to)
        .field("service", service)
        .field("channel", channel)
        .field("lqa_poll", poll)
        .field("lqa_select", select)
        .field("lqa_ranked", ranked)
        .field("control", "local");
    if (!h.follow_on.empty()) w.field("follow_on", h.follow_on);
    if (!h.amd.empty()) w.field("amd", h.amd).field("text", "AMD: " + h.amd);
    if (address.call != AleCall::individual) w.field("call", ale_call_name(address.call));
    w.end_object().end_object();
    core.note("ALE call to " + to + " (" + service + ", " + channel + ") prepared for the operator's y");
    return w.str();
}

std::string confirm_reply(AleHost& core, GaleKey& gk, std::map<std::string, std::string>& req) {
    if (req.count("amd")) return err("amd is set when preparing the ALE call");
    if (req.count("follow_on")) return err("follow_on is set when preparing the ALE call");
    const std::string id = req["prepare_id"];
    if (id.empty()) return err("give prepare_id");
    // The core never makes up a Y: confirm goes as the operator gave it.
    if (req["confirm"] != "Y" && req["confirm"] != "y")
        return err("confirm=Y is the operator's y; nothing sent, the dialog is still held");
    if (core.emcon()) return err("EMCON is on: no ALE call is placed until it is off; nothing sent, still held");
    GaleKey::Held h;
    std::string why;
    if (!gk.take_ale_call(id, h, &why)) return err(why);
    // An operator claim with `to`: the controller tunes the channel, reads it
    // back, and keys each frame of the call through gale-key, control local.
    JsonWriter q;
    q.begin_object()
        .field("cmd", "claim")
        .field("owner", "core")
        .field("service", h.service)
        .field("kind", "operator")
        .field("to", h.item.to)
        .field("channel", h.item.channel)
        .field("confirmed", true);
    if (!h.amd.empty()) q.field("amd", h.amd);
    if (!h.follow_on.empty()) q.field("follow_on", h.follow_on);
    if (h.ale_lqa_poll) q.field("lqa_poll", true);
    // A collective call names its kind; an individual call's claim is as it always was.
    const AleCall call = ale_address(h.item.to).call;
    if (call != AleCall::individual) q.field("call", ale_call_name(call));
    q.end_object();
    GaleKeyReply r = gk.ask_within(q.str(), kAleClaimMs);
    if (!r.reached) {
        core.note("ALE call to " + h.item.to + " not sent: " + no_frequency(r.reason));
        return err(silence(r) + "; not sent: nothing is keyed, place the call again");
    }
    if (!r.answered) {
        core.note("ALE call to " + h.item.to + ": the station controller took it and did not answer");
        return err(silence(r) + "; it took the call: read ale_calls before calling again");
    }
    if (!r.ok) {
        core.note("ALE call to " + h.item.to + " refused: " + refusal(r, "no reason given"));
        return err(refusal(r, "it refused the call, and gave no reason") + "; nothing is keyed");
    }
    const std::string claim = str_of(r.body, "claim");
    const JsonValue* g = member(r.body, "granted");
    const bool granted = g && g->type == JsonValue::Type::Bool && g->b;
    {
        std::lock_guard<std::mutex> l(g_mu);
        auto& d = g_placed[&core];
        d.push_front({claim, h.item.to, h.service, h.item.channel, now_text()});
        while (d.size() > kAleCallsKept) d.pop_back();
    }
    core.note("ALE call to " + h.item.to + " (" + h.service + ", " + h.item.channel +
              ") placed on the operator's y: claim " + claim + (granted ? ", granted" : ", waiting for the radio"));
    JsonWriter w;
    w.begin_object()
        .field("ok", true)
        .field("kind", "ale_call")
        .field("claim", claim)
        .field("to", h.item.to)
        .field("service", h.service)
        .field("channel", h.item.channel)
        .field("granted", granted);
    if (call != AleCall::individual) w.field("call", ale_call_name(call));
    if (!granted) w.field("waiting", str_of(r.body, "waiting"));
    w.end_object();
    return w.str();
}

std::string cancel_reply(GaleKey& gk, std::map<std::string, std::string>& req) {
    const std::string id = req["prepare_id"];
    if (id.empty()) return err("give prepare_id");
    const GaleKey::StepDrop d = gk.cancel_ale_call(id);
    if (d == GaleKey::StepDrop::other_connection)
        return err("that ALE call was prepared on another connection: cancel it there; nothing sent");
    JsonWriter w;
    w.begin_object().field("ok", true).field("prepare_id", id).field("dropped", d == GaleKey::StepDrop::dropped).end_object();
    return w.str();
}

// One call's state, from the controller's status: linked while status.linked
// holds its claim; else the newest outcome status.ale.last gives for it;
// else calling while a radio holds the claim, waiting while it is in line,
// and ended with no outcome when the controller no longer has it. With it,
// where the called station's reply started after the call ended, Twr, the
// most it can read early (null: not bounded), the terms not in it, and the
// late terms the controller measured (the call's player start-up to its sound
// card's start, and the receive path's lag to ale-link; null: not measured):
// from the newest outcome of the claim that carries
// reply_ms (greybeard-ale docs/ale-link.md, "The reply's start"), else null.
void write_state(JsonWriter& w, const Placed& p, const JsonValue& st) {
    std::string state, why, since, at;
    const JsonValue* reply = nullptr;
    const JsonValue* outcome = nullptr;  // the outcome state is read from, when it is
    if (const JsonValue* ale = member(st, "ale"); ale && ale->is_object() && !p.claim.empty())
        if (const JsonValue* last = member(*ale, "last"); last && last->is_array())
            for (auto& e : last->arr)
                if (str_of(e, "claim") == p.claim)
                    if (const JsonValue* r = member(e, "reply_ms"); r && r->type == JsonValue::Type::Number) {
                        reply = &e;
                        break;
                    }
    if (const JsonValue* l = member(st, "linked"); l && l->is_array())
        for (auto& e : l->arr)
            if (str_of(e, "claim") == p.claim && !p.claim.empty()) {
                state = "linked";
                since = str_of(e, "since");
                break;
            }
    if (state.empty())
        if (const JsonValue* ale = member(st, "ale"); ale && ale->is_object())
            if (const JsonValue* last = member(*ale, "last"); last && last->is_array())
                for (auto& e : last->arr)
                    if (str_of(e, "claim") == p.claim && !p.claim.empty()) {
                        const std::string res = str_of(e, "result");
                        state = res == "released" ? "ended" : res;
                        why = str_of(e, "why");
                        at = str_of(e, "at");  // when the controller gave the outcome: the link's end, or the call's failure
                        outcome = &e;
                        break;
                    }
    if (state.empty())
        if (const JsonValue* rs = member(st, "radios"); rs && rs->is_array())
            for (auto& e : rs->arr)
                if (const JsonValue* c = member(e, "claim"); c && c->is_object() && str_of(*c, "claim") == p.claim)
                    state = "calling";
    if (state.empty())
        if (const JsonValue* ws = member(st, "waiting"); ws && ws->is_array())
            for (auto& e : ws->arr)
                if (str_of(e, "claim") == p.claim) {
                    state = "waiting";
                    why = str_of(e, "why");
                }
    if (state.empty()) {
        state = "ended";
        why = "the station controller no longer holds it, and gave no outcome";
    }
    w.begin_object()
        .field("claim", p.claim)
        .field("to", p.to)
        .field("service", p.service)
        .field("channel", p.channel)
        .field("placed", p.placed)
        .field("state", state)
        .field("why", why)
        .field("since", since)
        .field("at", at)
        .raw("reply_ms", ms_text(reply ? member(*reply, "reply_ms") : nullptr))
        .raw("twr_ms", ms_text(reply ? member(*reply, "twr_ms") : nullptr))
        .raw("reply_early_ms", ms_text(reply ? member(*reply, "reply_early_ms") : nullptr))
        .raw("reply_unmeasured", terms_text(reply ? member(*reply, "reply_unmeasured") : nullptr))
        .raw("reply_tx_start_ms", ms_text(reply ? member(*reply, "reply_tx_start_ms") : nullptr))
        .raw("reply_rx_path_ms", ms_text(reply ? member(*reply, "reply_rx_path_ms") : nullptr))
        // An LQA poll's measurement, both ways, from its polled outcome; null for any other state.
        .raw("lqa", state == "polled" && outcome ? lqa_text(member(*outcome, "lqa")) : "null")
        .end_object();
}

std::string calls_reply(AleHost& core, GaleKey& gk) {
    JsonValue st;
    std::string why;
    if (!read_status(gk, st, &why)) return err(why);
    std::deque<Placed> placed;
    {
        std::lock_guard<std::mutex> l(g_mu);
        placed = g_placed[&core];
    }
    JsonWriter w;
    w.begin_object().field("ok", true);
    const JsonValue* ale = member(st, "ale");
    static const JsonValue none;
    const JsonValue& a = ale && ale->is_object() ? *ale : none;
    const JsonValue* run = member(a, "running");
    w.begin_object("ale")
        .field("radio", str_of(a, "radio"))
        .field("running", run && run->type == JsonValue::Type::Bool && run->b)
        .field("lqa_poll", bool_of(a, "lqa_poll"))
        .field("lqa_select", bool_of(a, "lqa_select"))
        .field("service", str_of(a, "service"))
        .field("why", no_ale(st).empty() ? str_of(a, "why") : no_ale(st));
    if (const auto* choices = member(a, "follow_on"); choices && choices->is_array()) {
        w.begin_array("follow_on");
        for (const auto& item : choices->arr) {
            const auto service = no_frequency(str_of(item, "service"));
            const auto channel = no_frequency(str_of(item, "channel"));
            const auto role = str_of(item, "role");
            if (!service.empty() && !channel.empty() && (role == "data" || role == "voice"))
                w.begin_object().field("service", service).field("channel", channel).field("role", role).end_object();
        }
        w.end_array();
    }
    // The controller's LQA store (status.ale.lqa), read only: per service, station and channel label, its newest
    // measurement both ways, or failed for a no-response outcome. BOOK's pick shows it beside each channel.
    w.begin_array("lqa");
    if (const JsonValue* store = member(a, "lqa"); store && store->is_array())
        for (auto& e : store->arr) {
            const std::string svc = str_of(e, "service"), to = str_of(e, "to"), channel = str_of(e, "channel");
            if (svc.empty() || to.empty() || channel.empty()) continue;
            const bool failed = bool_of(e, "failed");
            w.begin_object()
                .field("service", svc)
                .field("to", to)
                .field("channel", channel)
                .field("failed", failed)
                .raw("lqa", failed ? "null" : lqa_text(&e))
                .end_object();
        }
    w.end_array();
    w.end_object();
    w.begin_array("calls");
    for (auto& p : placed) write_state(w, p, st);
    w.end_array();
    // Every link now, this station's calls and the calls it answered (labels only, never a dial).
    w.begin_array("linked");
    if (const JsonValue* l = member(st, "linked"); l && l->is_array())
        for (auto& e : l->arr)
            w.begin_object()
                .field("to", str_of(e, "to"))
                .field("role", str_of(e, "role"))
                .field("service", str_of(e, "service"))
                .field("channel", str_of(e, "channel"))
                .field("since", str_of(e, "since"))
                .end_object();
    w.end_array();
    // The calls to this station it answered or would not answer, newest first:
    // status.ale.last's outcomes whose role is called (an answer is the
    // controller's own claim; a refused answer has none). With each, the
    // answer phase by phase as the controller timed it, in ms (greybeard-ale
    // docs/ale-link.md, "The answer's timing"); null where it gave none.
    w.begin_array("answers");
    if (const JsonValue* last = member(a, "last"); last && last->is_array())
        for (auto& e : last->arr) {
            const std::string c = str_of(e, "claim");
            bool mine = false;
            for (auto& p : placed) mine = mine || (!c.empty() && p.claim == c);
            if (mine || str_of(e, "role") != "called") continue;
            w.begin_object()
                .field("from", str_of(e, "to"))
                .field("service", str_of(e, "service"))
                .field("channel", str_of(e, "channel"))
                .field("result", str_of(e, "result"))
                .field("why", str_of(e, "why"))
                .field("at", str_of(e, "at"));
            for (const char* k : {"answer_tx_ms", "answer_order_ms", "answer_gate_ms", "answer_send_ms", "answer_ptt_ms",
                                  "answer_play_ms", "answer_sum_ms", "answer_rx_ms"})
                w.raw(k, ms_text(member(e, k)));
            // An LQA poll this station answered: the measurement both ways, as it reported it; null otherwise.
            w.raw("lqa", str_of(e, "result") == "polled" ? lqa_text(member(e, "lqa")) : "null");
            w.end_object();
        }
    w.end_array();
    w.end_object();
    return w.str();
}

std::string release_reply(AleHost& core, GaleKey& gk, std::map<std::string, std::string>& req) {
    const std::string claim = req["claim"];
    if (claim.empty()) return err("give claim");
    std::string to;
    {
        std::lock_guard<std::mutex> l(g_mu);
        for (auto& p : g_placed[&core])
            if (p.claim == claim) to = p.to;
    }
    if (to.empty()) return err("claim " + claim + " is not an ALE call placed here: nothing sent");
    JsonWriter q;
    q.begin_object().field("cmd", "release").field("claim", claim).end_object();
    GaleKeyReply r = gk.ask_within(q.str(), kAleClaimMs);
    if (!r.answered) return err(silence(r) + "; read ale_calls before ending it again");
    if (!r.ok) return err(refusal(r, "it refused the release, and gave no reason"));
    const JsonValue* rel = member(r.body, "released");
    const bool released = rel && rel->type == JsonValue::Type::Bool && rel->b;
    core.note("ALE call to " + to + ": the operator ended it (claim " + claim + ")");
    JsonWriter w;
    w.begin_object()
        .field("ok", true)
        .field("claim", claim)
        .field("to", to)
        .field("released", released)
        .field("why", str_of(r.body, "why"))
        .end_object();
    return w.str();
}

}  // namespace

bool ale_individual(const std::string& to) {
    if (to.empty() || to.size() > 15) return false;
    for (char c : to)
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return false;
    return true;
}

namespace {

// One address of `to`, by MIL-STD-188-141B A.5.2.4: an individual address, or an AllCall or AnyCall special address,
// global or selective; or none, with why.
enum class One { invalid, individual, allcall_global, allcall_selective, anycall_global, anycall_selective };

bool alnum(char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }

One one_address(const std::string& a, std::string* why) {
    if (ale_individual(a)) return One::individual;
    if (a.size() == 3 && a[0] == '@') {
        if (a == "@?@") return One::allcall_global;                                  // A.5.2.4.7
        if (alnum(a[1]) && a[2] == '@') return One::allcall_selective;               // A.5.2.4.7, "@A@"
        if (a == "@@?") return One::anycall_global;                                  // A.5.2.4.8
        if (a[1] == '@' && alnum(a[2])) return One::anycall_selective;               // A.5.2.4.8, "@@A"
        if (alnum(a[1]) && alnum(a[2])) return One::anycall_selective;               // A.5.2.4.8, double selective "@AB"
        if (a == "@@@") {
            *why = "@@@ is the null address, directed to no station (MIL-STD-188-141B A.5.2.4.11)";
            return One::invalid;
        }
    }
    if (a.empty())
        *why = "no address";
    else if (a == "?@?")
        *why = "?@? is the in-link address, used only inside a link (MIL-STD-188-141B A.5.2.4.12)";
    else if (a.find('?') != std::string::npos)
        *why = "a wildcard (?) is not placed (MIL-STD-188-141B A.5.2.4.9; @?B and @?? are not permitted, Table A-XI)";
    else if (a.size() > 15)
        *why = "an address is at most 15 characters (MIL-STD-188-141B A.5.2.4.4.2)";
    else
        *why = "an address is A-Z and 0-9, or a special address of three characters (MIL-STD-188-141B A.5.2.4.2)";
    return One::invalid;
}

}  // namespace

const char* ale_call_name(AleCall call) {
    switch (call) {
        case AleCall::individual: return "individual";
        case AleCall::group: return "group";
        case AleCall::allcall: return "allcall";
        case AleCall::anycall: return "anycall";
        default: return "";
    }
}

AleAddress ale_address(const std::string& to) {
    AleAddress r;
    if (to.find(',') == std::string::npos) {
        switch (one_address(to, &r.why)) {
            case One::individual: r.call = AleCall::individual; break;
            case One::allcall_global:
            case One::allcall_selective: r.call = AleCall::allcall; break;
            case One::anycall_global:
            case One::anycall_selective: r.call = AleCall::anycall; break;
            default: break;
        }
        return r;
    }
    // A list: a group call, or more than one selective AllCall or AnyCall sent by group addressing (A.5.5.4.4,
    // A.5.5.4.5). Its addresses in call order, which sets each called station's slot (A.5.5.4.3.4).
    AleCall kind = AleCall::invalid;
    std::set<std::string> seen, first_words;
    size_t words = 0, start = 0, n = 0;
    for (;;) {
        const size_t comma = to.find(',', start);
        const std::string a = to.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        ++n;
        const std::string at = "address " + std::to_string(n) + " of the list: ";
        if (a.empty()) {
            r.why = at + "none (addresses are joined by single commas, with no spaces)";
            return r;
        }
        std::string why;
        const One o = one_address(a, &why);
        if (o == One::invalid) {
            r.why = at + why;
            return r;
        }
        if (o == One::allcall_global || o == One::anycall_global) {
            r.why = at + "the global " + std::string(o == One::allcall_global ? "AllCall @?@" : "AnyCall @@?") +
                    " is the only address of its call (MIL-STD-188-141B A.5.5.4.4, A.5.5.4.5)";
            return r;
        }
        const AleCall k = o == One::individual        ? AleCall::group
                          : o == One::allcall_selective ? AleCall::allcall
                                                        : AleCall::anycall;
        if (kind != AleCall::invalid && k != kind) {
            r.why = at + "a list does not mix individual addresses, AllCalls and AnyCalls: AllCall and AnyCall addresses "
                         "are the only addresses of their call (MIL-STD-188-141B A.5.5.4.4, A.5.5.4.5)";
            return r;
        }
        kind = k;
        if (!seen.insert(a).second) {
            // A station's address appears once in a group call (A.5.2.4.6). A.5.2.4.7 lets a selective AllCall's
            // "@A@" and "@B@" be the same character; the repeat selects no more stations, so the core asks for it once.
            r.why = at + a + " is already in the list: " +
                    (kind == AleCall::group ? "a station's address appears once in a group call (MIL-STD-188-141B A.5.2.4.6)"
                                            : "a repeated subset selects no more stations; give it once");
            return r;
        }
        words += (a.size() + 2) / 3;  // three characters a word (A.5.2.4.4)
        std::string first = a.substr(0, 3);
        first.resize(3, '@');  // a short address stuffed with @ (A.5.2.4.3)
        first_words.insert(first);
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    if (words > 12) {
        r.why = "the list's addresses come to " + std::to_string(words) +
                " ALE words, and a group call's are at most 12 (MIL-STD-188-141B A.5.5.4.3)";
        return r;
    }
    if (first_words.size() > 5) {
        r.why = "the list's addresses have " + std::to_string(first_words.size()) +
                " different first words, and a group call's have at most 5 (MIL-STD-188-141B A.5.5.4.3)";
        return r;
    }
    r.call = kind;
    return r;
}

bool is_ale_call(const std::string& cmd) {
    return cmd == "ale_call_prepare" || cmd == "ale_call_confirm" || cmd == "ale_call_cancel" || cmd == "ale_calls" ||
           cmd == "ale_call_release";
}

std::optional<std::string> handle_ale(AleHost& core, const std::string& cmd, std::map<std::string, std::string>& req) {
    if (!is_ale_call(cmd)) return std::nullopt;
    GaleKey* gk = core.gale_key();
    if (!gk) return err(kNoController);
    if (cmd == "ale_call_prepare") return prepare_reply(core, *gk, req);
    if (cmd == "ale_call_confirm") return confirm_reply(core, *gk, req);
    if (cmd == "ale_call_cancel") return cancel_reply(*gk, req);
    if (cmd == "ale_call_release") return release_reply(core, *gk, req);
    return calls_reply(core, *gk);
}

}  // namespace pna
