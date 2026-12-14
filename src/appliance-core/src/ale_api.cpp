// See ale_api.h.
#include "ale_api.h"

#include "api_ale.h"
#include "api_audio.h"
#include "api_channels.h"
#include "channels.h"
#include "station_view.h"
#include "tuner.h"
#include "api_help.h"
#include "api_key.h"
#include "api_station.h"
#include "api_steps.h"
#include "json.h"
#include "records.h"
#include "settings.h"
#include "store_mode.h"

#include <ctime>
#include <map>

namespace pna {

namespace {
std::string error_reply(const std::string& why) {
    JsonWriter w;
    w.begin_object().field("ok", false).field("error", why).end_object();
    return w.str();
}
}  // namespace

AleApi::AleApi(AleHost& host, uint16_t port)
    : server_([&host](const std::string& line) { return handle(host, line); }, port) {}

// Every reply ends with "store_mode": a host with no message core has no
// training store, so it is always "real", and a request that expects the
// training store is refused (docs/api.md, store_mode; api_server.cpp does the
// same for the full core).
std::string AleApi::handle(AleHost& host, const std::string& line) {
    std::map<std::string, std::string> req;
    if (!parse_flat_object(line, req)) return with_store_mode(error_reply("request must be one flat JSON object"), "real");
    auto it = req.find("expect_store");
    if (it == req.end()) return with_store_mode(dispatch(host, line), "real");
    if (!it->second.empty()) {
        if (it->second != "real" && it->second != "training")
            return with_store_mode(error_reply("expect_store is real or training"), "real");
        if (it->second != "real") return store_mismatch_reply(it->second, "real");
    }
    // The stamp is for this check only: no call sees it.
    req.erase(it);
    JsonWriter w;
    w.begin_object();
    for (auto& kv : req) w.field(kv.first, kv.second);
    w.end_object();
    return with_store_mode(dispatch(host, w.str()), "real");
}

std::string AleApi::dispatch(AleHost& host, const std::string& line) {
    std::map<std::string, std::string> req;
    if (!parse_flat_object(line, req)) return error_reply("request must be one flat JSON object");
    const std::string cmd = req["cmd"];
    try {
        // A call that changes a kind of record the host locked is refused
        // before any handler.
        std::string kind, why = records::refusal(cmd, &kind);
        if (!why.empty()) {
            host.note("refused " + cmd + ": " + kind + " is locked in appliance.conf");
            JsonWriter w;
            w.begin_object().field("ok", false).field("error", why).field("refused", "locked").field("record", kind)
                .end_object();
            return w.str();
        }
        if (auto r = handle_station(host, cmd, req)) return *r;
        if (auto r = handle_help(host, cmd, req)) return *r;
        if (auto r = settings::handle(cmd, req, static_cast<int64_t>(std::time(nullptr)))) return *r;
        if (auto r = handle_key(host, cmd, req)) return *r;
        if (auto r = handle_steps(host, cmd, req)) return *r;
        if (auto r = handle_audio(host, cmd, req)) return *r;
        if (auto r = handle_ale(host, cmd, req)) return *r;
        if (auto r = handle_channels(host, host.gale_key(), cmd, req)) return *r;
        {
            ChannelPlan* plan = host.channel_plan();
            auto lookup = [plan](const std::string& name) -> std::optional<Channel> {
                return plan ? plan->get(name) : std::nullopt;
            };
            if (auto r = handle_tuner(host.tuner(), cmd, req, lookup, host.emcon())) return *r;
        }
        if (auto r = sv::handle(host, cmd, req)) return *r;
    } catch (const std::exception& e) {
        return error_reply(std::string("not done: ") + e.what());
    }
    return error_reply("unknown command: " + cmd);
}

}  // namespace pna
