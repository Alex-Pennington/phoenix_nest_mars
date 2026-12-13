// GUIDE's Ask and the guide's pages on the ALE side (api_help.h).
#include "api_help.h"

#include "ale_host.h"
#include "gale_key.h"
#include "guide.h"
#include "help_ask.h"
#include "json.h"
#include "settings.h"
#include "station_view.h"

#include <algorithm>
#include <ctime>

namespace pna {

namespace {

// The station's read-only facts for the help runner (help_ask.h): what the
// core already holds, each string scrubbed (radio and receiver models only
// stripped and cut: configured data, kept whole), nothing written.
help::Facts facts_of(AleHost& core) {
#ifndef PNA_BUILD_ID
#define PNA_BUILD_ID "unknown"
#define PNA_VERSION_ID "unknown"
#endif
    help::Facts f;
    f.build = PNA_BUILD_ID;
    f.version = PNA_VERSION_ID;
    // "<profile>:<language>" (settings.cpp, screen-profile).
    const std::string sp = settings::value("screen-profile");
    const size_t colon = sp.find(':');
    f.profile = help::scrub(sp.substr(0, colon));
    f.language = help::scrub(colon == std::string::npos ? "" : sp.substr(colon + 1));
    f.services = core.services_on();
    f.emcon = core.emcon() ? "on" : "off";
    std::vector<std::string> errors;
    const sv::RadioTable table = sv::radio_table();
    auto row = [&](const std::string& name) -> const sv::TableRadio* {
        for (auto& r : table.radios)
            if (r.radio == name) return &r;
        return nullptr;
    };
    auto add = [](std::vector<std::string>& v, const std::string& s) {
        const std::string c = help::model_name(s, 80);
        if (!c.empty() && std::find(v.begin(), v.end(), c) == v.end()) v.push_back(c);
    };
    if (GaleKey* gk = core.gale_key()) {
        const ControllerStatus cs = gk->controller_status();
        for (auto& r : cs.radios) {
            const sv::TableRadio* tr = row(r.radio);
            if (tr ? tr->transmit : r.transmit) add(f.radios, r.radio);
            if (!tr || tr->receive) add(f.receivers, r.radio);
        }
        if (cs.answered && !cs.last_ok && !cs.why.empty()) errors.push_back("station controller: " + cs.why);
        std::string why;
        const std::string st = gk->last_state(&why);
        if (st == "not answering") errors.push_back("key link: not answering" + (why.empty() ? "" : ": " + why));
    } else {
        for (auto& r : table.radios) {
            if (r.transmit) add(f.radios, r.radio);
            if (r.receive) add(f.receivers, r.radio);
        }
    }
    if (!core.status_head().modem_ready) errors.push_back("modem not ready");
    for (auto& e : errors) f.errors.push_back(help::scrub(e));
    return f;
}

// help_ask {question, screen, thread?, choice?}: GUIDE's Ask. `screen` is the JSON text of
// {id, lines[], elements[{testid, text}]} (a request is one flat object, so the
// lists ride in a string). Read-only on the station: nothing is changed, keyed
// or sent; the one outward act is the question to the local help runner.
std::string help_ask(AleHost& core, std::map<std::string, std::string>& req) {
    auto err = [](const std::string& m) {
        JsonWriter w;
        w.begin_object().field("ok", false).field("error", m).end_object();
        return w.str();
    };
    const std::string unit = settings::value("help-unit");
    const bool alpha = unit.size() > 6 && unit.compare(0, 6, "alpha-") == 0 &&
                       std::all_of(unit.begin() + 6, unit.end(), [](unsigned char c) { return std::isdigit(c); });
    if (!alpha && unit != "gangleri" && unit != "har")
        return err("help-unit is not set: set it in appliance.conf to alpha-NN, gangleri or har");
    std::string host = "127.0.0.1", why, question;
    int port = 7381;
    if (const std::string r = settings::value("help-runner"); !r.empty() && !help::parse_runner(r, &host, &port))
        return err("help-runner is HOST:PORT");
    int timeout_s = 330;
    if (const std::string t = settings::value("help-timeout-s"); !t.empty()) {
        try {
            timeout_s = std::stoi(t);
        } catch (...) {
            return err("help-timeout-s is a number of seconds");
        }
        if (timeout_s < 1 || timeout_s > 3600) return err("help-timeout-s is 1 to 3600");
    }
    question = req["question"];
    if (!req.count("screen")) return err("help_ask needs question and screen");
    std::string body;
    // thread and choice are optional; a choice is a digit string (a JSON number arrives as its text).
    const std::string thread = req.count("thread") ? req["thread"] : "";
    int choice = 0;
    if (req.count("choice")) {
        const std::string& c = req["choice"];
        if (c.size() != 1 || c[0] < '1' || c[0] > '9') return err("not asked: choice is 1 to 9");
        choice = c[0] - '0';
    }
    if (!help::build_question(unit, static_cast<int64_t>(std::time(nullptr)), question, req["screen"], facts_of(core),
                              &body, &why, thread, choice))
        return err("not asked: " + why);
    int status = 0;
    std::string reply;
    const bool got = help::post_json(host, port, "/ask", body, timeout_s * 1000, &status, &reply, &why);
    return help::answer_reply(got, status, reply);
}

}  // namespace

std::optional<std::string> handle_help(AleHost& host, const std::string& cmd, std::map<std::string, std::string>& req,
                                       bool training) {
    if (cmd == "help_ask") return help_ask(host, req);
    if (cmd.rfind("guide_", 0) != 0) return std::nullopt;
    // The pages built in and the host's own copies; no forms and no message
    // types here, and the walkthrough knows only the call.
    guide::Library pages(host.guide_dir());
    guide::Context ctx;
    ctx.pages = &pages;
    ctx.training = training;
    const bool call_set = !host.station().empty();
    ctx.steps = [call_set] { return guide::setup_steps(call_set); };
    return guide::handle(ctx, cmd, req);
}

}  // namespace pna
