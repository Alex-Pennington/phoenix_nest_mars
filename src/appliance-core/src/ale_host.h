// What the ALE side's API calls (api_ale, api_key, api_steps, api_audio) need
// of the station they run in, and nothing more. The messaging core (core.h)
// implements it; a terminal that has no message core (pna_ale alone) supplies
// its own. Every method has the answer for a host with no messages, so a host
// overrides only what it has.
#pragma once

#include <cstddef>
#include <string>

#include "gale_key.h"

namespace pna {

class ChannelPlan;

class AleHost {
public:
    virtual ~AleHost() = default;

    // The station controller's caller (gale_key.h), or null for none.
    virtual GaleKey* gale_key() const = 0;
    // This station's call.
    virtual const std::string& station() const = 0;
    // Transmit hold: nothing goes on the air while it is on.
    virtual bool emcon() { return false; }
    // One line for the operator's log.
    virtual void note(const std::string& text) = 0;
    // The station's channel labels (channels.h), or null for none.
    virtual ChannelPlan* channel_plan() { return nullptr; }
    // The radio's channel as the controller reports it.
    virtual RadioReport radio_channel() { return gale_key() ? gale_key()->radio() : RadioReport(); }
    // Whether the radio table keys a radio by gale-key; why says so when not.
    virtual bool gale_key_fitted(std::string* why) {
        if (gale_key()) return true;
        if (why) *why = "no gale-key: no station controller is set up for this station";
        return false;
    }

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
};

}  // namespace pna
