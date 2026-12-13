// What the ALE side's API calls (api_ale, api_key, api_steps, api_audio) need
// of the station they run in, and nothing more. The messaging core (core.h)
// implements it; a terminal that has no message core (pna_ale alone) supplies
// its own. Every method has the answer for a host with no messages, so a host
// overrides only what it has.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "gale_key.h"
#include "link_monitor.h"
#include "services.h"

namespace pna {

class ChannelPlan;
class LinkMonitor;
class TunerKeying;

// What `status` says of the message side. A host with no message core says
// zeros and its own station, call and EMCON.
struct StatusHead {
    std::string station, modem, sending;
    bool modem_ready = false, modem_busy = false, emcon = false, link_gate = false;
    int queued = 0, sent = 0, delivered = 0, acked = 0, failed = 0, received = 0, unacked = 0, held = 0, cancelled = 0,
        overheard = 0, garbled = 0, unverified = 0, written = 0, receipted = 0, unacked_not_receipted = 0;
    int acks_waiting = 0, held_for_link = 0;
    long long frames_dropped = 0;
    LinkState link;  // socket empty: no link source
};

// One source of the per-hour airtime cap `status` reports, besides the
// controller's own count of keys (api_station.h).
struct CapSource {
    std::string name;
    bool active = true;
    int cap = -1;  // -1: no cap
    int used = 0;
    int64_t oldest = 0;
    int room = -1;  // -1: from cap - used
};

// A burst the controller reported keyed in the last hour.
struct KeyedBurst {
    std::string burst, msg_id, service;
    int64_t at = 0;
};

// The station log's rows (station_log).
struct StationLogEntry {
    long long id = 0, at = 0;
    std::string kind, text, net;
    bool exercise = false;
};

// The duty and net fields of `status`.
struct DutyView {
    std::string on_duty, net;
    bool has_next = false;
    std::string next_name, next_state, next_net;
    long long next_start = 0, next_end = 0;
};

class AleHost {
public:
    virtual ~AleHost() = default;

    // The service tables (services.h), or null for none.
    virtual const Services* services() const { return nullptr; }
    // The services worked now: each a table marked worked, unless the host says fewer.
    virtual bool service_on(const std::string& name) const;
    virtual std::vector<std::string> services_on() const;
    // greybeard-ale's link state (link_monitor.h), or null for none.
    virtual LinkMonitor* link_monitor() const { return nullptr; }
    // The antenna tuner's daemon (tuner.h), or null for none.
    virtual TunerKeying* tuner() const { return nullptr; }

    // The station controller's caller (gale_key.h), or null for none.
    virtual GaleKey* gale_key() const = 0;
    // This station's call.
    virtual const std::string& station() const = 0;
    // Transmit hold: nothing goes on the air while it is on. A host keeps it
    // in memory unless it overrides both.
    virtual bool emcon() { return ale_emcon_; }
    virtual void set_emcon(bool on) { ale_emcon_ = on; }
    // One line for the operator's log.
    virtual void note(const std::string& text) = 0;
    // The station's channel labels (channels.h), or null for none.
    virtual ChannelPlan* channel_plan() { return nullptr; }
    // The radio's channel as the controller reports it.
    virtual RadioReport radio_channel() { return gale_key() ? gale_key()->radio() : RadioReport(); }
    // Whether the radio table keys a radio by gale-key; why says so when not
    // (station_view.h).
    virtual bool gale_key_fitted(std::string* why);

    // The messaging side of a y dialog. A host with no message store has no
    // message to key: key_item refuses, and the rest are no-ops.
    // The burst an operator's y would key, by message id or burst file name.
    virtual bool key_item(const std::string& msg_id, const std::string& burst, KeyItem& it, std::string* error) {
        (void)msg_id;
        (void)burst;
        (void)it;
        if (error) *error = "this station holds no messages: nothing to key";
        return false;
    }
    // The same checks again, then the burst is marked asked, just before the key goes.
    virtual bool claim_key(const KeyItem& it, std::string* error) {
        (void)it;
        (void)error;
        return true;
    }
    // The controller never got the key: the burst may be asked again.
    virtual void unclaim_key(const KeyItem& it) { (void)it; }
    // Runs the undo of every y dialog dropped so far.
    virtual void y_unanswered() {}
    // The refusal of the route function for this service, destination and
    // channel, or "" when it is allowed (no routing: allowed).
    virtual std::string route_refusal(const std::string& service, const std::string& to, const std::string& channel) {
        (void)service;
        (void)to;
        (void)channel;
        return "";
    }
    // ACK and orderwire bursts written and not yet answered.
    virtual size_t answer_bursts() { return 0; }

    // The rest of `status`, rx_raw, voice_audio and station_log: what a host
    // with no message core has none of.
    virtual StatusHead status_head();
    // The cap's sources other than the controller's keys, and the ids they counted.
    virtual void cap_sources(std::vector<CapSource>& sources, std::set<std::string>& sent_ids) {
        (void)sources;
        (void)sent_ids;
    }
    virtual std::vector<KeyedBurst> keyed_bursts_last_hour() { return {}; }
    virtual std::string advisor_name() { return ""; }
    virtual DutyView duty_view() { return DutyView(); }
    virtual std::string raw_rx_tail(size_t max) {
        (void)max;
        return "";
    }
    // The controller's report of how a received message was heard (the JSON
    // the voice_audio call reads), by message id; none without messages.
    virtual std::optional<std::string> reception_block(const std::string& msg_id) {
        (void)msg_id;
        return std::nullopt;
    }
    virtual int64_t log_now();
    virtual std::vector<StationLogEntry> station_log(int64_t from, int64_t to, int limit) {
        (void)from;
        (void)to;
        (void)limit;
        return {};
    }
    // Whether channels_reload, with no controller, reads the plan file again
    // and succeeds (a box with no message core never has a controller); the
    // message core refuses, as it always has.
    virtual bool reload_plan_without_controller() const { return true; }
    // Whether identity_get, with no service tables, answers with the station
    // file's call and its own-address file (a box with no message core).
    virtual bool identity_from_station_file() const { return true; }
    // This station's own copies of guide pages (guide.h).
    virtual std::string guide_dir() const;

protected:
    std::atomic<bool> ale_emcon_{false};
};

}  // namespace pna
