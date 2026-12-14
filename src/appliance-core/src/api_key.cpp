#include "api_key.h"

#include "ale_host.h"
#include "channels.h"
#include "gale_key.h"
#include "json.h"

#include <filesystem>

namespace pna {

namespace {

std::string err(const std::string& why) {
    JsonWriter w;
    w.begin_object().field("ok", false).field("error", no_frequency(why)).end_object();
    return w.str();
}

// The controller's answer, as the kiosk may see it: never a token, never a
// frequency. `controller`, and the same object as `gale_key` for one release.
void write_reply(JsonWriter& w, const GaleKeyReply& r) {
    for (const char* k : {"controller", "gale_key"})
        w.begin_object(k)
            .field("reached", r.reached)
            .field("answered", r.answered)
            .field("ok", r.ok)
            .field("accepted", r.accepted)
            .field("exit", r.exit)
            .field("reason", no_frequency(r.reason))
            .end_object();
}

std::string fitted_why(AleHost& core) {
    std::string why;
    core.gale_key_fitted(&why);
    return why;
}

bool is_y(const std::string& v) { return v == "Y" || v == "y"; }

}  // namespace

void write_keying(JsonWriter& w, AleHost& core) {
    GaleKey* gk = core.gale_key();
    w.begin_object("keying");
    if (!gk) {
        w.field("controller", "none")
            .field("gale_key", "none")
            .field("gale_key_fitted", false)
            .field("fitted", false)
            .field("gale_key_why", fitted_why(core))
            .field("why", "no station controller is set up for this station: nothing is keyed");
        w.begin_array("standing").end_array().field("held", 0);
        w.field("answers_written", static_cast<long long>(core.answer_bursts())).end_object();
        return;
    }
    std::string why;
    std::string state = gk->last_state(&why);
    std::error_code ec;
    const std::string where = gk->where();
    if (!where.empty() && !std::filesystem::exists(where, ec)) {
        state = "not answering";
        why = "the station controller isn't running (no socket at " + where +
              "): nothing is keyed, bursts stay written";
    } else if (state.empty()) {
        state = "not asked yet";
    }
    // gale_key (one release) is the controller's state: the core never reaches
    // gale-key. Where the radio table keys no radio by gale-key, none is fitted.
    std::string fitted_why_text;
    const bool fitted = core.gale_key_fitted(&fitted_why_text);
    w.field("controller", state).field("gale_key", fitted ? state : std::string("none"));
    w.field("gale_key_fitted", fitted).field("fitted", fitted);
    if (!fitted) w.field("gale_key_why", fitted_why_text);
    w.field("socket", where).field("why", no_frequency(why));
    w.begin_array("standing");
    for (auto& m : gk->standing()) w.field("", m);
    w.end_array().field("held", static_cast<long long>(gk->held()));
    // Grants and revokes the controller answered busy, still asked (#27), and
    // the grants that ran out while it was: never silent.
    w.begin_array("standing_waiting");
    for (const auto& x : gk->standing_waiting()) {
        w.begin_object().field("what", x.what).field("mode", x.mode);
        if (!x.service.empty()) w.field("service", x.service);
        w.field("busy", x.busy).field("for_s", static_cast<long long>(x.for_s));
        if (x.left_s >= 0) w.field("left_s", static_cast<long long>(x.left_s));
        else w.field("overdue", x.overdue);
        w.end_object();
    }
    w.end_array();
    w.begin_array("standing_failed");
    for (const auto& [mode, f] : gk->standing_failed())
        w.begin_object().field("mode", mode).field("service", f.first).field("why", no_frequency(f.second)).end_object();
    w.end_array();
    const auto controller = gk->controller_status();
    if (controller.key_cap) {
        const auto& cap = *controller.key_cap;
        w.begin_object("key_cap").field("per_hour", cap.per_hour).field("used", cap.used)
            .field("room", std::max(0, cap.per_hour - cap.used)).field("resets_at", cap.resets_at)
            .end_object();
    }
    if (controller.grants_known) {
        w.begin_array("grants");
        for (const auto& [service, mode] : controller.grants)
            w.begin_object().field("service", service).field("mode", mode).end_object();
        w.end_array();
    }
    // ACK and orderwire bursts in the outbox with no result yet (keyed under machine only).
    w.field("answers_written", static_cast<long long>(core.answer_bursts())).end_object();
}

void write_radio_channel(JsonWriter& w, const char* key, AleHost& core) {
    // The controller's report of the radio's channel and its service; no
    // longer a label the core was told (docs/api.md, status).
    RadioReport rc = core.radio_channel();
    w.begin_object(key);
    if (rc.known && !rc.label.empty()) {
        std::string service = rc.service;
        if (service.empty() && core.channel_plan())
            if (auto c = core.channel_plan()->get(rc.label)) service = c->world;
        w.field("label", rc.label);
        if (service.empty()) w.field_null("service").field_null("world");
        else w.field("service", service).field("world", service);
        if (rc.since.empty()) w.field_null("since");
        else w.field("since", rc.since);
    } else {
        w.field_null("label").field_null("service").field_null("world").field_null("since");
    }
    w.field("source", "controller").end_object();
}

std::optional<std::string> handle_key(AleHost& core, const std::string& cmd, std::map<std::string, std::string>& req) {
    if (cmd != "key_prepare" && cmd != "standing_prepare" && cmd != "key_confirm" && cmd != "key_cancel" &&
        cmd != "standing_off" && cmd != "key_status")
        return std::nullopt;
    GaleKey* gk = core.gale_key();
    if (!gk) return err("no station controller is set up for this station (controller-socket): nothing is keyed");

    if (cmd == "key_prepare") {
        KeyItem it;
        std::string why;
        if (!core.key_item(req["msg_id"], req["burst"], it, &why)) return err(why);
        // A request naming a service names the message's, or it is a crossing.
        if (!req["service"].empty() && req["service"] != it.service)
            return err("refused: crossing: the request names " + req["service"] + ", and " + it.msg_id + " is " +
                       (it.service.empty() ? std::string("of no service") : "of the " + it.service + " service"));
        GaleKey::Prepared p = gk->prepare(it);
        if (!p.ok) return err(p.error);
        if (gk->controller_link()) {
            // The route function with the channel the controller would send on.
            JsonValue cf;
            parse_json(p.confirm, cf);
            const JsonValue* ch = cf.get("channel");
            if (const std::string refusal = core.route_refusal(it.service, it.to, ch ? ch->s : std::string());
                !refusal.empty()) {
                gk->cancel(p.prepare_id, false);  // never shown: no n to undo
                return err("not keyed: " + refusal);
            }
        }
        JsonWriter w;
        w.begin_object()
            .field("ok", true)
            .field("prepare_id", p.prepare_id)
            .field("expires_s", p.expires_s)
            .raw("confirm", p.confirm)
            .end_object();
        return w.str();
    }
    if (cmd == "standing_prepare") {
        const std::string mode = req["mode"];
        if (core.emcon()) return err("EMCON is on: no standing mode is turned on until it is off");
        // The mode's service is named; none is never read as MARS.
        if (req["service"].empty()) return err("give the service the mode is for (service)");
        GaleKey::Prepared p = gk->prepare_standing(mode, req["service"]);
        if (!p.ok) return err(p.error);
        JsonWriter w;
        w.begin_object()
            .field("ok", true)
            .field("prepare_id", p.prepare_id)
            .field("expires_s", p.expires_s)
            .raw("confirm", p.confirm)
            .end_object();
        return w.str();
    }
    if (cmd == "key_cancel") {
        const std::string id = req["prepare_id"];
        if (id.empty()) return err("give prepare_id");
        const bool dropped = gk->cancel(id);
        // The operator's n: a qsl receipt is cancelled, a release or requeue from held is held again.
        core.y_unanswered();
        JsonWriter w;
        w.begin_object().field("ok", true).field("prepare_id", id).field("dropped", dropped).end_object();
        return w.str();
    }
    if (cmd == "key_confirm") {
        const std::string id = req["prepare_id"];
        if (id.empty()) return err("give prepare_id");
        // The core never makes up a Y: confirm goes as the operator gave it.
        if (!is_y(req["confirm"])) return err("confirm=Y is the operator's y; nothing sent, the dialog is still held");
        GaleKey::Held h;
        std::string why;
        if (!gk->take(id, h, &why)) return err(why);
        JsonWriter w;
        if (h.kind == "standing") {
            if (core.emcon()) return err("EMCON is on: standing " + h.mode + " not granted");
            GaleKeyReply r = gk->grant(h);
            if (r.pending) {
                // The controller is keying (#27): the core goes on asking while
                // the y's token lasts; keying.standing_waiting and the standing
                // line say how it ends. Not granted yet, so not ok.
                JsonWriter p;
                p.begin_object()
                    .field("ok", false)
                    .field("pending", true)
                    .field("kind", "standing")
                    .field("mode", h.mode)
                    .field("service", h.service)
                    .field("error", no_frequency("standing " + h.mode + " not granted yet: " + r.reason +
                                                 "; the standing grants line names it once it is on"))
                    .end_object();
                return p.str();
            }
            if (!(r.answered && r.ok))
                return err("standing " + h.mode + " not granted: " + (r.reason.empty() ? "no reason given" : r.reason));
            w.begin_object()
                .field("ok", true)
                .field("kind", "standing")
                .field("mode", h.mode)
                .field("service", h.service)
                .field("on", true);
            write_reply(w, r);
            w.end_object();
            return w.str();
        }
        // The very burst the token was prepared for: same WAV, same bytes, and
        // (claim_key) still written, same world and channel, not yet asked.
        if (!gk->unchanged(h, &why)) return err(why);
        if (gk->controller_link()) {
            // Just before the submit, status.send_channel again: if the radio
            // moved, nothing is sent and the y is asked again on the new channel.
            const std::string now = gk->send_channel(h.item.service, &why);
            if (now.empty()) return err("not keyed: " + why + "; " + h.item.burst + " stays written");
            if (now != h.item.channel) {
                KeyItem again = h.item;
                again.channel = now;
                GaleKey::Prepared p = gk->prepare(again);
                if (!p.ok) return err(p.error);
                w.begin_object()
                    .field("ok", true)
                    .field("kind", "air")
                    .field("msg_id", h.item.msg_id)
                    .field("burst", h.item.burst)
                    .field("asked", false)
                    .field("channel_was", h.item.channel)
                    .field("channel", now)
                    .field("prepare_id", p.prepare_id)
                    .field("expires_s", p.expires_s)
                    .raw("confirm", p.confirm)
                    .field("note", "the station controller's channel moved from " + h.item.channel + " to " + now +
                                       ": nothing sent; ask the y again")
                    .end_object();
                return w.str();
            }
        }
        if (!core.claim_key(h.item, &why)) return err(why);
        GaleKeyReply r = gk->key(h);
        if (!r.reached) {
            core.unclaim_key(h.item);
            return err("not keyed: " + r.reason + "; " + h.item.burst + " stays written");
        }
        if (r.answered && !r.accepted) {
            // Refused at the controller: no result file comes, so the burst may be prepared again.
            core.unclaim_key(h.item);
            return err("not keyed: the controller refused it: " + (r.reason.empty() ? "no reason given" : r.reason) +
                       "; " + h.item.burst + " stays written");
        }
        w.begin_object()
            .field("ok", true)
            .field("kind", "air")
            .field("msg_id", h.item.msg_id)
            .field("burst", h.item.burst)
            .field("asked", true);
        write_reply(w, r);
        w.field("note", gk->controller_link()
                            ? "the message stays written until the SIS answer: a confirm (sent) or a reject (failed)"
                            : "the message stays written until BURST.key.json says keyed (sent) or refused (failed)")
            .end_object();
        return w.str();
    }
    if (cmd == "standing_off") {
        const std::string mode = req["mode"];
        if (mode != "all" && !core_standing_mode(mode)) return err("mode is machine, routing, auto_qsl, ale, ale_follow_on or all");
        GaleKeyReply r = gk->revoke(mode, "turned off by the operator");
        JsonWriter w;
        w.begin_object().field("ok", true).field("mode", mode).field("on", false);
        // Answered busy: off here, and the core goes on asking the controller (#27).
        if (r.pending) w.field("pending", true);
        write_reply(w, r);
        w.end_object();
        return w.str();
    }
    // key_status: gale-key's own status, the parts the kiosk shows.
    GaleKeyReply r = gk->status();
    JsonWriter w;
    w.begin_object().field("ok", true);
    write_keying(w, core);
    write_reply(w, r);
    if (r.answered) {
        w.begin_object("station");
        if (const JsonValue* x = r.body.get("ready"); x && x->type == JsonValue::Type::Bool) w.field("ready", x->b);
        if (const JsonValue* x = r.body.get("keyed"); x && x->type == JsonValue::Type::Bool) w.field("keyed", x->b);
        if (const JsonValue* x = r.body.get("ptt"); x && x->type == JsonValue::Type::String &&
                                                    (x->s == "rts" || x->s == "dtr"))
            w.field("ptt", x->s);
        w.begin_array("why_not");
        if (const JsonValue* x = r.body.get("why_not"); x && x->is_array())
            for (auto& e : x->arr)
                if (e.type == JsonValue::Type::String) w.field("", no_frequency(e.s));
        w.end_array();
        w.begin_array("grants");
        if (const JsonValue* x = r.body.get("grants"); x && x->is_object())
            for (auto& [m, v] : x->obj)
                if (core_standing_mode(m)) w.field("", m);
        if (const JsonValue* x = r.body.get("grants"); x && x->is_array()) {
            for (const auto& [service, mode] : read_controller_grants(*x))
                w.begin_object().field("service", no_frequency(service)).field("mode", mode).end_object();
            for (const auto& e : x->arr)
                if (e.type == JsonValue::Type::String && core_standing_mode(e.s)) w.field("", e.s);
        }
        w.end_array();
        write_radio_channel(w, "channel", core);
        // Why a send waits or was refused, from the controller's status.
        w.begin_array("waiting");
        if (const JsonValue* x = r.body.get("waiting"); x && x->is_array())
            for (auto& e : x->arr) {
                if (!e.is_object()) continue;
                auto t = [&](const char* k) {
                    const JsonValue* y = e.get(k);
                    return y && y->type == JsonValue::Type::String ? no_frequency(y->s) : std::string();
                };
                w.begin_object().field("service", t("service")).field("channel", t("channel")).field("why", t("why"))
                    .end_object();
            }
        w.end_array();
        w.end_object();
    }
    w.end_object();
    return w.str();
}

}  // namespace pna
