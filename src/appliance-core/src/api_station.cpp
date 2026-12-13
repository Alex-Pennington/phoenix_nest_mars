// See api_station.h.
#include "api_station.h"

#include "ale_host.h"
#include "api_key.h"
#include "frame.h"
#include "gale_key.h"
#include "json.h"
#include "link_monitor.h"
#include "services.h"
#include "station_view.h"
#include "tuner.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <set>

namespace pna {

namespace {

std::string error_reply(const std::string& why) {
    JsonWriter w;
    w.begin_object().field("ok", false).field("error", why).end_object();
    return w.str();
}

bool to_int(const std::string& s, long long* v) {
    try {
        size_t n = 0;
        *v = std::stoll(s, &n);
        return n == s.size();
    } catch (...) {
        return false;
    }
}

void write_link(JsonWriter& w, const StatusHead& s, AleHost& host) {
    const LinkState& l = s.link;
    // A station with no scanner fitted says so (station_view.h, Fitted).
    const sv::Fitted sf = sv::scanner_fitted(host);
    w.begin_object("link")
        .field("fitted", sf.fitted);
    if (!sf.fitted) w.field("why", sf.why);
    w
        .field("gate", s.link_gate)
        .field("held", s.held_for_link)
        .field("source", l.socket.empty() ? std::string() : std::string("ale-scan"))
        .field("socket", l.socket)
        .field("reachable", l.reachable)
        .field("error", l.reachable ? std::string() : l.error)
        .field("polled_at", l.polled_at)
        .field("scanner", l.scanner)
        .field("plan", l.plan)
        .field("engine", l.engine)
        .field("clock", l.clock)
        .field("last_wwv_at", l.last_wwv_at)
        .field("clock_note", clock_note(l, static_cast<long long>(std::time(nullptr))))
        .field("hold_window", l.hold_window)
        .field("links_reported", l.links_reported)
        .field("links_note", l.socket.empty() ? std::string()
                             : !l.reachable ? std::string("no link data: greybeard-ale's scanner isn't answering")
                             : !l.links_reported ? std::string("no link data from greybeard-ale yet")
                             : std::string())
        .begin_array("stations");
    for (auto& st : l.links)
        w.begin_object().field("station", st.station).field("state", st.state).field("since", st.since)
            .field("up", st.up()).end_object();
    w.end_array().end_object();
}

}  // namespace

std::string status_reply(AleHost& host) {
    const StatusHead s = host.status_head();
    JsonWriter w;
    w.begin_object()
        .field("ok", true)
        .field("station", s.station)
        .field("modem", s.modem)
        .field("modem_ready", s.modem_ready)
        .field("modem_busy", s.modem_busy)
        .field("sending", s.sending)
        .field("queued", s.queued)
        .field("sent", s.sent)
        .field("delivered", s.delivered)
        .field("acked", s.acked)
        .field("failed", s.failed)
        .field("received", s.received)
        .field("unacked", s.unacked)
        .field("held", s.held)
        .field("cancelled", s.cancelled)
        .field("overheard", s.overheard)
        .field("garbled", s.garbled)
        .field("unverified", s.unverified)
        .field("written", s.written)
        // Transport: unacked stays the Data link count (docs/api.md, status).
        .field("receipted", s.receipted)
        .field("unacked_not_receipted", s.unacked_not_receipted)
        .field("emcon", s.emcon)
        .field("acks_waiting", s.acks_waiting)
        .field("frames_dropped", s.frames_dropped);
    // The per-hour airtime cap, for the status strip: every source of
    // transmissions the operator didn't press for one by one, in one
    // number. Each source keeps its own rolling hour. The host names its own
    // sources (the message core's resend queue and BBS); the controller's
    // count of keys is added here, listed only on a station with a
    // controller. It bounds the total: no automatic send goes once the
    // controller's count is used up.
    // used counts each send once, whichever sources count it. resets_at:
    // when the oldest counted send ages out and room opens again (0 when
    // nothing counts). per_hour 0 with room -1: no cap.
    {
        std::vector<CapSource> srcs;
        std::set<std::string> sent_ids;  // every send counted, once
        host.cap_sources(srcs, sent_ids);
        const bool has_keyed = host.gale_key() != nullptr;
        if (has_keyed) {
            // Per service, as the controller counts: room is what is left
            // of each service's keys_per_hour, added up. A key of a
            // service not on this station counts in used only.
            std::map<std::string, int> per_service;
            int kc = 0, ku = 0, kroom = 0;
            int64_t ko = 0;
            for (auto& k : host.keyed_bursts_last_hour()) {
                ++ku;
                ++per_service[k.service];
                ko = ko ? std::min(ko, k.at) : k.at;
                sent_ids.insert(k.msg_id.empty() ? "burst:" + k.burst : k.msg_id);
            }
            if (const Services* sv = host.services())
                for (auto& name : host.services_on())
                    if (const Service* x = sv->find(name); x && x->transmit) {
                        const int c = std::max(0, x->keys_per_hour);
                        kc += c;
                        kroom += std::max(0, c - per_service[name]);
                    }
            srcs.push_back({"keyed", true, kc, ku, ko, kroom});
        }
        int per = 0, room = 0;
        bool uncapped = false;
        int64_t resets = 0;
        for (auto& x : srcs) {
            if (!x.active || x.name == "keyed") continue;
            if (x.cap < 0) uncapped = true;
            else {
                per += x.cap;
                room += std::max(0, x.cap - x.used);
            }
        }
        if (has_keyed) {
            const CapSource& k = srcs.back();
            per = uncapped ? k.cap : std::min(per, k.cap);
            room = uncapped ? k.room : std::min(room, k.room);
            uncapped = false;
        }
        for (auto& x : srcs)
            if (x.used > 0 && x.oldest > 0)
                resets = resets ? std::min(resets, x.oldest + 3600) : x.oldest + 3600;
        auto src_room = [](const CapSource& x) {
            return x.room >= 0 ? x.room : x.cap < 0 ? -1 : std::max(0, x.cap - x.used);
        };
        w.begin_object("cap")
            .field("per_hour", uncapped ? 0 : per)
            .field("used", static_cast<int>(sent_ids.size()))
            .field("room", uncapped ? -1 : room)
            .field("resets_at", static_cast<long long>(resets));
        w.begin_array("covers");
        for (auto& x : srcs) w.field("", x.name);
        w.end_array().begin_array("sources");
        for (auto& x : srcs)
            w.begin_object()
                .field("source", x.name)
                .field("active", x.active)
                .field("per_hour", x.cap < 0 ? 0 : x.cap)
                .field("used", x.used)
                .field("room", src_room(x))
                .field("resets_at", static_cast<long long>(x.used > 0 && x.oldest > 0 ? x.oldest + 3600 : 0))
                .end_object();
        w.end_array().end_object();
    }
    w.field("advisor", host.advisor_name());
    // The service tables are a test stand's (--services-unlocked), not root's.
    w.field("services_unlocked", host.services() ? host.services()->unlocked() : false);
    // Link state from greybeard-ale (link_monitor.h); "link": null with no source.
    write_link(w, s, host);
    // Whether the station has a clock source at all (station_health says what set it).
    {
        const sv::Fitted cf = sv::clock_fitted(host);
        w.begin_object("clock").field("fitted", cf.fitted);
        if (!cf.fitted) w.field("why", cf.why);
        w.end_object();
    }
    // gale-key (gale_key.h): answering or not and why, standing modes on.
    write_keying(w, host);
    // The radio's current channel, as tuner_channel last set it (no frequency).
    write_radio_channel(w, "radio_channel", host);
    // The tuner daemon's status block, passed through unchanged: channel
    // {ant_rx, ant_tx, recalled_on}, contract_rev, relays.antenna, ...
    // Left out when no tuner is set up or nothing answers.
    if (TunerKeying* tk = host.tuner()) {
        std::string tb = tk->status_block();
        if (!tb.empty()) w.raw("tuner", tb);
    }
    // The duty and the scheduled net that matters now: one due or open first,
    // else the next. A host with no station book says none; the fields
    // gale-web reads are still there.
    const DutyView d = host.duty_view();
    w.field("on_duty", d.on_duty).field("net", d.net);
    if (!d.has_next) {
        w.field_null("next_net");
    } else {
        w.begin_object("next_net")
            .field("name", d.next_name)
            .field("state", d.next_state)
            .field("start", d.next_start)
            .field("end", d.next_end)
            .field("net", d.next_net)
            .end_object();
    }
    w.end_object();
    return w.str();
}

std::optional<std::string> handle_station(AleHost& host, const std::string& cmd,
                                          std::map<std::string, std::string>& req) {
    if (cmd == "status") return status_reply(host);
    // First start's question, asked of the running station (docs/api.md,
    // "First start"): the call is set, so no setup.
    if (cmd == "setup_status") {
        JsonWriter w;
        w.begin_object()
            .field("ok", true)
            .field("setup_needed", false)
            .field("call", host.station())
            .field("next", "The call is set. The station is running.")
            .end_object();
        return w.str();
    }
    if (cmd == "setup_station") return error_reply("this box's call is already set to " + host.station());
    // The operator's hand on the transmit hold (docs/api.md).
    if (cmd == "emcon") {
        const std::string v = req["on"];
        if (v == "Y" || v == "y" || v == "on" || v == "1") host.set_emcon(true);
        else if (v == "N" || v == "n" || v == "off" || v == "0") host.set_emcon(false);
        else if (!v.empty()) return error_reply("on must be Y or N");
        JsonWriter w;
        w.begin_object().field("ok", true).field("emcon", host.emcon()).end_object();
        return w.str();
    }
    if (cmd == "rx_raw") {
        size_t limit = 4000;
        if (req.count("limit")) limit = static_cast<size_t>(std::max(1, std::min(200000, std::atoi(req["limit"].c_str()))));
        JsonWriter w;
        w.begin_object().field("ok", true).field("text", host.raw_rx_tail(limit)).end_object();
        return w.str();
    }
    if (cmd == "station_log") {
        long long from = 0, to = 0, limit = 200;
        if (!req["from"].empty() && !to_int(req["from"], &from)) return error_reply("from must be unix seconds");
        if (!req["to"].empty() && !to_int(req["to"], &to)) return error_reply("to must be unix seconds");
        if (!req["limit"].empty() && !to_int(req["limit"], &limit)) return error_reply("limit must be a number");
        if (!to) to = host.log_now() + 1;
        JsonWriter w;
        w.begin_object().field("ok", true).begin_array("entries");
        for (auto& e : host.station_log(from, to, static_cast<int>(limit < 1 || limit > 5000 ? 200 : limit)))
            w.begin_object()
                .field("id", e.id)
                .field("at", e.at)
                .field("kind", e.kind)
                .field("text", e.text)
                .field("net", e.net)
                .field("exercise", e.exercise)
                .end_object();
        w.end_array().end_object();
        return w.str();
    }
    if (cmd == "voice_audio") {
        auto block = host.reception_block(req["id"]);
        auto* controller = host.gale_key();
        JsonValue report;
        if (!controller || !block || !parse_json(*block, report)) return error_reply("no live speech for this message");
        const auto* voice = report.get("voice");
        const auto* service = report.get("service");
        const auto* boot = voice ? voice->get("boot") : nullptr;
        const auto* seq = voice ? voice->get("seq") : nullptr;
        if (!boot || boot->type != JsonValue::Type::String || !seq || seq->type != JsonValue::Type::Number ||
            !service || service->type != JsonValue::Type::String)
            return error_reply("no live speech for this message");
        int start, count;
        try {
            size_t n;
            start = std::stoi(req["from_sample"], &n);
            if (n != req["from_sample"].size()) return error_reply("invalid speech sample range");
            count = std::stoi(req["max_samples"], &n);
            if (n != req["max_samples"].size() || start < 0 || count < 1 || count > 16000)
                return error_reply("invalid speech sample range");
        } catch (const std::exception&) {
            return error_reply("invalid speech sample range");
        }
        JsonWriter request;
        request.begin_object().field("cmd", "voice_audio").field("service", service->s).field("boot", boot->s)
            .raw("seq", json_text(*seq)).field("from_sample", start).field("max_samples", count).end_object();
        auto reply = controller->ask_within(request.str(), kControllerTimeoutMs);
        if (!reply.ok) return error_reply(reply.reason.empty() ? "live speech could not be read" : no_frequency(reply.reason));
        JsonWriter response;
        response.begin_object().field("ok", true);
        for (const char* key : {"pcm", "rate", "channels", "seconds", "next_sample", "done"})
            if (auto value = reply.body.get(key)) response.raw(key, json_text(*value));
        return response.end_object().str();
    }
    return std::nullopt;
}

}  // namespace pna
