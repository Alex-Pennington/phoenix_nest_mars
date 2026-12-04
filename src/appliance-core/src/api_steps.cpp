#include "api_steps.h"

#include "core.h"
#include "gale_key.h"
#include "json.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace pna {

namespace {

constexpr const char* kNoController =
    "no station controller is set up for this station (controller-socket): no step is taken";
constexpr const char* kStepNames =
    "step is dummy_load, dummy_load_clear, bench, ptt_line, first_on_air or ale_answer";

// dummy_load_clear is the operator's clear of the dummy-load confirmation, which
// holds until it is cleared (greybeard-ale ROADMAP 4.1 rule 8). It keys nothing,
// has no service, and is passed on as dummy_load is, with its own token.
bool known_step(const std::string& s) {
    return s == "dummy_load" || s == "dummy_load_clear" || s == "bench" || s == "ptt_line" || s == "first_on_air" ||
           s == "ale_answer";
}
// The steps that key the radio, under a claim of the controller's own.
bool keys(const std::string& s) { return s == "bench" || s == "first_on_air"; }
// ale_answer is the operator's grant of the ALE answer (the standing mode ale)
// through the steps walk: it keys nothing itself and has no tone or channel,
// but it is for one service, and it is not granted under EMCON.
bool ale_answer(const std::string& s) { return s == "ale_answer"; }
// The steps that are for one service: those that key, and ale_answer.
bool for_service(const std::string& s) { return keys(s) || ale_answer(s); }
// The steps EMCON refuses: those that key, and the grant that lets a key go.
bool emcon_refuses(const std::string& s) { return keys(s) || ale_answer(s); }

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// The bench step's item (docs/api.md, step_prepare, "The bench item"): what
// gale-key keys into the dummy load in place of the 1000 Hz tone. It comes as
// flat fields beside the step, item_shape and one set per shape; each field
// left out takes its default here, and every field goes to the controller.
struct ItemField {
    const char* key;
    double def;
};
const std::vector<ItemField>& item_fields(const std::string& shape) {
    static const std::vector<ItemField> sweep = {
        {"item_f0_hz", 300}, {"item_f1_hz", 3000}, {"item_s", 20}, {"item_level_dbfs", -10}};
    static const std::vector<ItemField> stairs = {{"item_tone_hz", 1000}, {"item_from_dbfs", -30}, {"item_to_dbfs", -6},
                                                  {"item_step_db", 2},    {"item_stair_s", 1}};
    static const std::vector<ItemField> none;
    return shape == "sweep" ? sweep : shape == "stairs" ? stairs : none;
}
constexpr double kItemLowHz = 300, kItemHighHz = 3000;  // the item's audio, Hz
constexpr double kItemLowDbfs = -30, kItemHighDbfs = -6;  // its level: never above -6 dBFS

// The item's audio tones are not radio frequencies, as tone_hz is not.
bool item_audio_key(const std::string& k) { return k == "item_f0_hz" || k == "item_f1_hz" || k == "item_tone_hz"; }

// A member the kiosk never sees: one named for a frequency, a dial or a call.
// The step's audio tone (tone_hz) is not a radio frequency, nor are the bench
// item's (item_f0_hz, item_f1_hz, item_tone_hz).
bool hidden_key(const std::string& key) {
    const std::string k = lower(key);
    if (k == "tone_hz" || item_audio_key(k)) return false;
    if (k.find("freq") != std::string::npos || k.find("dial") != std::string::npos ||
        k.find("call") != std::string::npos)
        return true;
    return k == "hz" || (k.size() > 3 && k.compare(k.size() - 3, 3, "_hz") == 0);
}

// Text from the controller for the kiosk: never a frequency, never this
// station's call. An ISO 8601 date-time (no_frequency sets it aside), "N Hz
// tone" (N of at most four digits, an audio tone) and the bench item's "N-M Hz
// sweep" (each of at most four digits) are let through; any other frequency in
// the text hides it whole.
std::string shown(const std::string& s, const std::string& own_call) {
    if (!own_call.empty()) {
        std::string up = s, call = own_call;
        for (auto& c : up) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        for (auto& c : call) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (up.find(call) != std::string::npos) return "(the controller's text named a call; not shown)";
    }
    const std::string t = without_iso_times(s);
    std::string rest;
    for (size_t i = 0; i < t.size();) {
        size_t j = i;
        while (j < t.size() && std::isdigit(static_cast<unsigned char>(t[j]))) ++j;
        const bool starts = j > i && (i == 0 || !std::isalnum(static_cast<unsigned char>(t[i - 1])));
        if (starts && j - i <= 4 && j < t.size() && t[j] == '-') {
            size_t k = j + 1;
            while (k < t.size() && std::isdigit(static_cast<unsigned char>(t[k]))) ++k;
            if (k > j + 1 && k - j - 1 <= 4 && t.compare(k, 9, " Hz sweep") == 0) {
                rest += "a sweep";
                i = k + 9;
                continue;
            }
        }
        if (starts && j - i <= 4 && t.compare(j, 8, " Hz tone") == 0) {
            rest += "a tone";
            i = j + 8;
            continue;
        }
        if (j > i) {
            rest.append(t, i, j - i);
            i = j;
        } else {
            rest += t[i++];
        }
    }
    return no_frequency(rest) == rest ? s : no_frequency(rest);
}

// The controller's value, less any call or frequency.
JsonValue cleaned(const JsonValue& v, const std::string& own_call) {
    JsonValue out = v;
    if (v.type == JsonValue::Type::String) {
        out.s = shown(v.s, own_call);
    } else if (v.is_array()) {
        for (auto& e : out.arr) e = cleaned(e, own_call);
    } else if (v.is_object()) {
        out.obj.clear();
        for (auto& [k, x] : v.obj)
            if (!hidden_key(k)) out.obj[k] = cleaned(x, own_call);
    }
    return out;
}

std::string quoted(const std::string& s) { return "\"" + json_escape(s) + "\""; }

// JSON text, numbers in their shortest form (5.4, not 5.4000000000000004).
std::string text(const JsonValue& v) {
    switch (v.type) {
        case JsonValue::Type::Null: return "null";
        case JsonValue::Type::Bool: return v.b ? "true" : "false";
        case JsonValue::Type::Number: {
            if (!std::isfinite(v.n)) return "null";
            if (std::fabs(v.n) < 9007199254740992.0 && v.n == std::floor(v.n))
                return std::to_string(static_cast<long long>(v.n));
            char b[40];
            std::snprintf(b, sizeof b, "%.15g", v.n);
            return b;
        }
        case JsonValue::Type::String: return quoted(v.s);
        case JsonValue::Type::Array: {
            std::string s = "[";
            for (size_t i = 0; i < v.arr.size(); ++i) s += (i ? "," : "") + text(v.arr[i]);
            return s + "]";
        }
        case JsonValue::Type::Object: {
            std::string s = "{";
            bool first = true;
            for (auto& [k, x] : v.obj) {
                s += (first ? "" : ",") + quoted(k) + ":" + text(x);
                first = false;
            }
            return s + "}";
        }
    }
    return "null";
}

const JsonValue* member(const JsonValue& v, const char* k) { return v.is_object() ? v.get(k) : nullptr; }
std::string str_of(const JsonValue& v, const char* k) {
    const JsonValue* x = member(v, k);
    return x && x->type == JsonValue::Type::String ? x->s : std::string();
}

std::string err(const std::string& why) {
    JsonWriter w;
    w.begin_object().field("ok", false).field("error", no_frequency(why)).end_object();
    return w.str();
}

// The controller's reason for a refusal, as it gives it (less any call or frequency).
std::string reason_of(const GaleKeyReply& r, const std::string& own_call, const std::string& none) {
    std::string why = shown(r.reason.empty() ? str_of(r.body, "error") : r.reason, own_call);
    return why.empty() ? none : why;
}

// Every step call's error for the controller, in channels_reload's shape:
// its refusal, and its silence.
std::string refusal_error(const std::string& reason) { return "the station controller: " + reason; }
std::string silence_error(const GaleKeyReply& r) {
    return "the station controller isn't answering: " +
           (r.reason.empty() ? std::string("no reply") : no_frequency(r.reason));
}

// A refusal of the controller's: {"ok":false,"error":"the station controller: <reason>"},
// with its reason and exit beside it, nothing nested.
std::string refused(const GaleKeyReply& r, const std::string& own_call, const std::string& none) {
    const std::string why = reason_of(r, own_call, none);
    JsonWriter w;
    w.begin_object().field("ok", false).field("error", refusal_error(why)).field("reason", why);
    if (r.exit >= 0) w.field("exit", r.exit);
    w.end_object();
    return w.str();
}

// Releases the controller's step claim, for a prepare the core does not hold.
// A step that keys nothing has no claim, and nothing is sent for it.
void release(GaleKey& gk, const std::string& step) {
    if (keys(step)) gk.ask_within("{\"cmd\":\"step_cancel\"}", kStepCancelMs);
}

// ok false with the why, for a station whose steps cannot be read.
std::string no_steps(const std::string& why) {
    JsonWriter w;
    w.begin_object().field("ok", false).field("error", no_frequency(why)).field("why", no_frequency(why)).end_object();
    return w.str();
}

std::string steps_reply(Core& core, GaleKey& gk) {
    GaleKeyReply r = gk.ask_within("{\"cmd\":\"steps\"}", kStepsReadMs);
    if (!r.answered) return no_steps(silence_error(r));
    if (!r.ok) return refused(r, core.station(), "it refused steps, and gave no reason");
    JsonWriter w;
    w.begin_object().field("ok", true).raw("steps", text(cleaned(r.body, core.station()))).end_object();
    return w.str();
}

// The bench item a step_prepare asks for. shape "" (no item_ field given) and
// "tone" are today's bench tone, and nothing of an item goes to the controller.
struct BenchItem {
    std::string shape;
    std::vector<std::pair<std::string, double>> fields;  // in item_fields order, defaults filled in
    double key_s = 0;                                     // how long its audio keys
    bool sent() const { return !fields.empty(); }
};

// A whole number or a decimal, as the flat request carries it; false for anything else.
bool number_of(const std::string& s, double& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    out = std::strtod(s.c_str(), &end);
    return end == s.c_str() + s.size() && std::isfinite(out);
}

std::string num_text(double n) {
    JsonValue v;
    v.type = JsonValue::Type::Number;
    v.n = n;
    return text(v);
}

// Reads and checks the item fields of req into *out. "" when they are fine
// (or there are none), else why, and nothing is sent.
std::string read_item(Core& core, const std::string& step, const std::string& service,
                      const std::map<std::string, std::string>& req, BenchItem& out) {
    bool any = false;
    for (auto& [k, v] : req)
        if (k.rfind("item_", 0) == 0) any = true;
    if (!any) return "";
    if (step != "bench") return "the item fields (item_*) are for the bench step only; nothing sent";
    auto shape_at = req.find("item_shape");
    if (shape_at == req.end() || shape_at->second.empty())
        return "give item_shape (tone, sweep or stairs) with the item's fields; nothing sent";
    out.shape = shape_at->second;
    if (out.shape != "tone" && out.shape != "sweep" && out.shape != "stairs")
        return "item_shape is tone, sweep or stairs; nothing sent";
    const auto& fields = item_fields(out.shape);
    for (auto& [k, v] : req) {
        if (k.rfind("item_", 0) != 0 || k == "item_shape") continue;
        bool known = false;
        for (auto& f : fields) known = known || k == f.key;
        if (!known) return "a " + out.shape + " item has no field " + k + "; nothing sent";
    }
    std::map<std::string, double> x;
    for (auto& f : fields) {
        double n = f.def;
        if (auto at = req.find(f.key); at != req.end() && !number_of(at->second, n))
            return std::string(f.key) + " is a number; nothing sent";
        x[f.key] = n;
        out.fields.emplace_back(f.key, n);
    }
    auto audio_ok = [](double hz) { return hz >= kItemLowHz && hz <= kItemHighHz; };
    auto level_ok = [](double db) { return db >= kItemLowDbfs && db <= kItemHighDbfs; };
    const std::string hz_range = " is 300 to 3000 (Hz of audio); nothing sent";
    const std::string db_range = " is -30 to -6 (dBFS, never above -6); nothing sent";
    if (out.shape == "sweep") {
        if (!audio_ok(x["item_f0_hz"])) return "item_f0_hz" + hz_range;
        if (!audio_ok(x["item_f1_hz"])) return "item_f1_hz" + hz_range;
        if (!(x["item_f0_hz"] < x["item_f1_hz"])) return "item_f0_hz is below item_f1_hz; nothing sent";
        if (!level_ok(x["item_level_dbfs"])) return "item_level_dbfs" + db_range;
        if (!(x["item_s"] > 0)) return "item_s is more than 0 (seconds); nothing sent";
        out.key_s = x["item_s"];
    } else if (out.shape == "stairs") {
        if (!audio_ok(x["item_tone_hz"])) return "item_tone_hz" + hz_range;
        if (!level_ok(x["item_from_dbfs"])) return "item_from_dbfs" + db_range;
        if (!level_ok(x["item_to_dbfs"])) return "item_to_dbfs" + db_range;
        if (!(x["item_from_dbfs"] <= x["item_to_dbfs"])) return "item_from_dbfs is at most item_to_dbfs; nothing sent";
        if (!(x["item_step_db"] > 0)) return "item_step_db is more than 0 (dB); nothing sent";
        if (!(x["item_stair_s"] > 0)) return "item_stair_s is more than 0 (seconds); nothing sent";
        // One stair at from, then one each step_db up to to at most.
        const double stairs = std::floor((x["item_to_dbfs"] - x["item_from_dbfs"]) / x["item_step_db"] + 1e-9) + 1;
        out.key_s = stairs * x["item_stair_s"];
    }
    if (!out.sent()) {  // tone: today's bench tone, nothing of an item sent
        out.shape.clear();
        return "";
    }
    const double step_cap_s = kStepKeyMs / 1000.0;
    if (out.key_s > step_cap_s)
        return "the item keys for " + num_text(out.key_s) + " s, over the step's " + num_text(step_cap_s) +
               " s; nothing sent";
    const Service* sv = core.services() ? core.services()->find(service) : nullptr;
    if (sv && sv->max_key_s > 0 && out.key_s > sv->max_key_s)
        return "the item keys for " + num_text(out.key_s) + " s, over " + service + "'s longest key (" +
               num_text(sv->max_key_s) + " s); nothing sent";
    return "";
}

// The controller's summary echoes the item asked for: its shape and every field.
bool echoes_item(const JsonValue& c, const BenchItem& item) {
    if (str_of(c, "item_shape") != item.shape) return false;
    for (auto& [k, n] : item.fields) {
        const JsonValue* x = member(c, k.c_str());
        if (!x || x->type != JsonValue::Type::Number || std::fabs(x->n - n) > 1e-9) return false;
    }
    return true;
}

std::string prepare_reply(Core& core, GaleKey& gk, std::map<std::string, std::string>& req) {
    const std::string step = req["step"];
    if (!known_step(step)) return err(kStepNames);
    const std::string service = for_service(step) ? req["service"] : std::string();
    const std::string channel = keys(step) ? req["channel"] : std::string();
    if (keys(step) && service.empty()) return err("give the service the " + step + " step keys in (service)");
    if (ale_answer(step) && service.empty()) return err("give the service the ALE answer is for (service)");
    if (keys(step) && core.emcon()) return err("EMCON is on: no step keys until it is off; nothing sent");
    if (ale_answer(step) && core.emcon())
        return err("EMCON is on: the ALE answer is not granted until it is off; nothing sent");
    BenchItem item;
    if (const std::string why = read_item(core, step, service, req, item); !why.empty()) return err(why);

    JsonWriter q;
    q.begin_object().field("cmd", "step_prepare").field("step", step);
    if (!service.empty()) q.field("service", service);
    if (!channel.empty()) q.field("channel", channel);
    if (item.sent()) {
        q.field("item_shape", item.shape);
        for (auto& [k, n] : item.fields) q.raw(k, num_text(n));
    }
    q.end_object();
    const double sent_at = gk.now();
    GaleKeyReply r = gk.ask_within(q.str(), kStepPrepareMs);
    const std::string call = core.station();
    if (!r.answered) {
        // It may hold a claim for a prepare that went unanswered.
        if (r.reached) release(gk, step);
        return err(silence_error(r) + "; not prepared");
    }
    if (!r.ok) return refused(r, call, "it refused the step, and gave no reason");

    const JsonValue* cf = member(r.body, "confirm");
    static const JsonValue none;
    const JsonValue& c = cf && cf->is_object() ? *cf : none;
    const std::string token = str_of(r.body, "token");
    std::string phrase = str_of(r.body, "phrase");
    if (phrase.empty()) phrase = str_of(c, "phrase");
    std::string question = str_of(r.body, "question");
    if (question.empty()) question = str_of(c, "question");
    const std::string got_step = str_of(r.body, "step").empty() ? str_of(c, "step") : str_of(r.body, "step");
    const std::string got_service = str_of(c, "service");
    const std::string got_channel = str_of(c, "channel");
    std::string why;
    if (token.empty()) why = "the controller answered ok but gave no token: nothing to confirm";
    else if (phrase.empty() || question.empty()) why = "the controller gave no question or typed answer: nothing to confirm";
    else if (!got_step.empty() && got_step != step) why = "the controller's summary names another step than " + step;
    else if (for_service(step) && got_service != service) why = "the controller's summary names another service than " + service;
    else if (keys(step) && !channel.empty() && got_channel != channel)
        why = "the controller's summary names another channel than " + channel;
    else if (keys(step) && got_channel.empty()) why = "the controller's summary names no channel";
    else if (item.sent() && !echoes_item(c, item)) why = "the controller's summary names another item than the one asked for";
    if (!why.empty()) {
        release(gk, step);
        return err(why + ": not held");
    }

    double life = kGaleKeyTokenS;
    if (const JsonValue* e = member(r.body, "expires_s"); e && e->type == JsonValue::Type::Number && e->n > 0)
        life = std::min(life, e->n);
    GaleKey::Held h;
    h.step = step;
    h.service = service;
    h.item.channel = got_channel;
    h.phrase = phrase;
    h.token = token;
    int expires_s = 0;
    const std::string id = gk.hold_step(h, sent_at, life, &expires_s);

    JsonWriter w;
    w.begin_object().field("ok", true).field("prepare_id", id).field("expires_s", expires_s);
    w.begin_object("confirm")
        .field("kind", "step")
        .field("step", step)
        .field("question", shown(question, call))
        .field("phrase", phrase);
    if (keys(step)) w.field("service", service).field("channel", shown(got_channel, call));
    else if (ale_answer(step)) w.field("service", service);
    const std::string ptt = str_of(c, "ptt");
    if (!ale_answer(step) && (ptt == "rts" || ptt == "dtr")) w.field("ptt", ptt);
    for (const char* k : {"tone_hz", "tone_s"})
        if (const JsonValue* x = member(c, k); !ale_answer(step) && x && x->type == JsonValue::Type::Number)
            w.raw(k, text(*x));
    if (item.sent()) {
        w.field("item_shape", item.shape);
        for (auto& [k, n] : item.fields) w.raw(k, num_text(n));
    }
    w.end_object().end_object();
    core.note("step " + step +
              (keys(step) ? " (" + service + ", " + got_channel + (item.sent() ? ", a " + item.shape + " item" : "") + ")"
                          : ale_answer(step) ? " (" + service + ")" : std::string()) +
              " prepared by the station controller for the operator's answer");
    return w.str();
}

std::string confirm_reply(Core& core, GaleKey& gk, std::map<std::string, std::string>& req) {
    const std::string id = req["prepare_id"];
    if (id.empty()) return err("give prepare_id");
    // The core never makes up a Y: confirm goes as the operator gave it.
    if (req["confirm"] != "Y" && req["confirm"] != "y")
        return err("confirm=Y is the operator's y; nothing sent, the step is still held");
    // Read before the token is taken, so the step stays held.
    if (emcon_refuses(gk.held_step(id)) && core.emcon())
        return err(ale_answer(gk.held_step(id))
                       ? "EMCON is on: the ALE answer is not granted until it is off; nothing sent, still held"
                       : "EMCON is on: no step keys until it is off; nothing sent, still held");
    GaleKey::Held h;
    std::string why;
    if (!gk.take(id, h, &why, true)) return err(why);
    const std::string call = core.station();
    if (req["answer"] != h.phrase) {
        release(gk, h.step);
        core.note("step " + h.step + ": the typed answer was not the step's; nothing keyed or written, step spent");
        return err("the typed answer is not " + h.phrase + ": nothing is keyed or written; the step is spent, prepare it again");
    }
    JsonWriter q;
    q.begin_object()
        .field("cmd", "step")
        .field("step", h.step)
        .field("token", h.token)
        .field("phrase", req["answer"])
        .end_object();
    GaleKeyReply r = gk.ask_within(q.str(), keys(h.step) ? kStepKeyMs : kStepActMs);
    if (!r.reached) {
        release(gk, h.step);
        core.note("step " + h.step + " not sent: " + no_frequency(r.reason));
        return err(silence_error(r) + "; not sent: nothing is keyed or written, prepare the step again");
    }
    if (!r.answered) {
        core.note("step " + h.step + ": the station controller took it and did not answer; result unknown");
        return err(silence_error(r) + (keys(h.step) ? "; it took the step, and its result is unknown: read steps before "
                                                      "stepping again"
                                                    : "; it took the step: read steps before stepping again"));
    }
    core.note("step " + h.step + " ordered on the operator's answer: the controller answered " +
              (r.ok ? std::string("ok") : "refused: " + shown(r.reason, call)));
    const JsonValue body = cleaned(r.body, call);
    JsonWriter w;
    w.begin_object().field("ok", r.ok).field("step", h.step);
    if (!r.ok) {
        const std::string why2 = reason_of(r, call, "it refused the step, and gave no reason");
        w.field("error", refusal_error(why2)).field("reason", why2);
    }
    if (keys(h.step)) {
        if (r.ok) w.field("reason", str_of(body, "reason"));
        for (const char* k : {"exit", "keyed", "keyed_s", "unkey"})
            if (const JsonValue* x = member(body, k)) w.raw(k, text(*x));
        if (h.step == "first_on_air") {
            const JsonValue* m = member(body, "marker");
            w.raw("marker", m && m->is_object() ? text(*m) : std::string("null"));
            if (const JsonValue* x = member(body, "marker_why"); x && x->type == JsonValue::Type::String)
                w.field("marker_why", x->s);
        }
    } else {
        if (const JsonValue* x = member(body, "exit"); x && !r.ok) w.raw("exit", text(*x));
        if (const JsonValue* m = member(body, "marker"); m && m->is_object()) w.raw("marker", text(*m));
    }
    w.end_object();
    return w.str();
}

std::string cancel_reply(Core& core, GaleKey& gk, std::map<std::string, std::string>& req) {
    const std::string id = req["prepare_id"];
    if (id.empty()) return err("give prepare_id");
    const GaleKey::StepDrop d = gk.cancel_step(id);
    if (d == GaleKey::StepDrop::other_connection)
        return err("that step was prepared on another connection: cancel it there; nothing sent");
    const bool dropped = d == GaleKey::StepDrop::dropped;
    // A step that keys held under another prepare_id is another operator's.
    if (!dropped && gk.keying_step_held()) {
        JsonWriter w;
        w.begin_object().field("ok", true).field("prepare_id", id).field("dropped", false).field("released", false)
            .field("note", "no such step held here, and another is held: nothing sent").end_object();
        return w.str();
    }
    GaleKeyReply r = gk.ask_within("{\"cmd\":\"step_cancel\"}", kStepCancelMs);
    core.note("step cancelled by the operator" + std::string(dropped ? "" : " (none held here)"));
    const std::string call = core.station();
    JsonWriter w;
    w.begin_object();
    if (!r.answered) {
        w.field("ok", false).field("error", silence_error(r));
    } else if (!r.ok) {
        const std::string why = reason_of(r, call, "it refused the cancel, and gave no reason");
        w.field("ok", false).field("error", refusal_error(why)).field("reason", why);
    } else {
        w.field("ok", true);
    }
    const JsonValue* rel = member(r.body, "released");
    w.field("prepare_id", id).field("dropped", dropped)
        .field("released", rel && rel->type == JsonValue::Type::Bool && rel->b)
        .end_object();
    return w.str();
}

}  // namespace

bool is_step_call(const std::string& cmd) {
    return cmd == "steps" || cmd == "step_prepare" || cmd == "step_confirm" || cmd == "step_cancel";
}

std::optional<std::string> handle_steps(Core& core, const std::string& cmd, std::map<std::string, std::string>& req) {
    if (!is_step_call(cmd)) return std::nullopt;
    GaleKey* gk = core.gale_key();
    if (!gk) return cmd == "steps" ? no_steps(kNoController) : err(kNoController);
    if (cmd == "steps") return steps_reply(core, *gk);
    if (cmd == "step_prepare") return prepare_reply(core, *gk, req);
    if (cmd == "step_confirm") return confirm_reply(core, *gk, req);
    return cancel_reply(core, *gk, req);
}

}  // namespace pna
