#include "core.h"

#include "s5066_client.h"

#include "acp201.h"
#include "codress.h"
#include "compose.h"
#include "crypto.h"
#include "received.h"
#include "filemsg.h"
#include "parts.h"
#include "sha256.h"
#include "ops.h"
#include "channels.h"
#include "settings.h"
#include "station_view.h"
#include "route.h"

#include <algorithm>
#include <iostream>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <stdexcept>
#include <utility>
#include <set>
#include <sstream>

#include <chrono>

namespace pna {

Core::Core(CoreConfig cfg, std::unique_ptr<ModemDriver> modem)
    : cfg_(std::move(cfg)), modem_(std::move(modem)), store_(cfg_.db_path, cfg_.durable_commits) {
    emcon_ = store_.flag("emcon");
    rx_service_ = loose_service_ = cfg_.rx_service;
}

bool valid_link_format(const std::string& f) { return f == "pna1" || f == "plain"; }

Core::~Core() { stop(); }

namespace {

// The dial a capture's file name carries, "_<dial>kHz" (the engine's tag), in
// Hz; 0 when the name carries none.
int64_t dial_tag_hz(const std::string& name) {
    for (size_t at = name.find('_'); at != std::string::npos; at = name.find('_', at + 1)) {
        size_t i = at + 1;
        size_t digits = 0, dots = 0;
        while (i < name.size() && (std::isdigit(static_cast<unsigned char>(name[i])) || name[i] == '.')) {
            if (name[i] == '.') ++dots;
            else ++digits;
            ++i;
        }
        if (digits == 0 || dots > 1 || i + 3 > name.size()) continue;
        if (std::tolower(static_cast<unsigned char>(name[i])) != 'k' ||
            std::tolower(static_cast<unsigned char>(name[i + 1])) != 'h' ||
            std::tolower(static_cast<unsigned char>(name[i + 2])) != 'z')
            continue;
        const double khz = std::atof(name.substr(at + 1, i - at - 1).c_str());
        if (khz > 0) return static_cast<int64_t>(khz * 1000 + 0.5);
    }
    return 0;
}

}  // namespace

// A log line never quotes a capture's file name with its dial tag: each such
// name (a capture, its listing or a payload beside it) becomes "a capture on
// DESIGNATOR", or "a capture" when no channel has that dial.
std::string Core::without_dial_tags(const std::string& text) {
    auto stop = [](char c) {
        return std::isspace(static_cast<unsigned char>(c)) || c == '(' || c == ')' || c == ',' || c == ';' ||
               c == ':' || c == '"' || c == '\'' || c == '[' || c == ']';
    };
    std::string out;
    size_t i = 0;
    while (i < text.size()) {
        if (stop(text[i])) {
            out += text[i++];
            continue;
        }
        size_t j = i;
        while (j < text.size() && !stop(text[j])) ++j;
        const std::string tok = text.substr(i, j - i);
        if (dial_tag_hz(tok)) {
            out += "a capture";  // the core keeps no dial to name it by (labels only)
        } else {
            out += tok;
        }
        i = j;
    }
    return out;
}

void Core::log(const std::string& msg_id, const std::string& raw) {
    // caller holds mu_ (the store is not shared across threads otherwise)
    const std::string text = without_dial_tags(raw);
    // A log line the store can't take (locked past its wait) is lost, said
    // on stderr: the work that logged it goes on.
    try {
        store_.log_event(msg_id, text);
    } catch (const std::exception& e) {
        std::cerr << "appliance-core: log line not stored (" << e.what() << "): " << text << "\n";
    }
    if (log_fn_) log_fn_(msg_id.empty() ? text : msg_id + ": " + text);
}

// A thread of the core's own (the loop, a modem callback) runs f: what it
// throws is said and the thread goes on. Nothing thrown may end the process.
template <class F>
static void guarded(const char* where, F&& f) {
    try {
        f();
    } catch (const std::exception& e) {
        std::cerr << "appliance-core: " << where << " failed, carrying on: " << e.what() << "\n";
    } catch (...) {
        std::cerr << "appliance-core: " << where << " failed, carrying on\n";
    }
}

void Core::start() {
    {
        std::lock_guard<std::mutex> g(mu_);
        if (const auto tables = std::atomic_load(&services_)) {
            for (const auto* service : tables->all()) {
                if (service->flash_fallback == FlashFallback::FrameBoundary && !modem_->can_stop_between_frames())
                    throw std::runtime_error(service->name +
                        ": messages.flash_fallback frame_boundary requires modem frame-stop capability");
                if (service->batching == Batching::SameHop && !modem_->manages_tx_connections())
                    throw std::runtime_error(service->name +
                        ": messages.batching same_hop requires modem connection management");
            }
        }
        int n = store_.requeue_interrupted();
        if (n) log("", std::to_string(n) + " interrupted message(s) put back in the queue");
        log("", "station " + cfg_.station + " starting on " + modem_->describe());
        if (emcon_) log("", "EMCON is on: nothing will be sent until it is turned off");
        // link = controller: a row written and asked was handed down by a core
        // that stopped before its SIS answer. Nobody waits for that answer now,
        // so each is settled from the controller's status.last (gale_key.h).
        std::vector<KeyItem> asked;
        if (sis_link())
            for (auto& r : store_.written_asked()) asked.push_back(KeyItem{r.id, r.burst, r.world, r.channel, r.dst});
        if (!asked.empty()) {
            log("", std::to_string(asked.size()) + " message(s) were handed to the station controller before this "
                                                     "start and have no answer: each is settled from its status");
            gk_->settle(asked, "the core restarted before its answer");
        }
    }
    ModemDriver::Callbacks cb;
    cb.on_rx = [this](const std::string& b) { guarded("receive", [&] { handle_rx(b); }); };
    cb.on_decode = [this](const ModemDecode& d) { guarded("decode", [&] { decode_in(d); }); };
    cb.on_tx_done = [this](bool ok, const std::string& e) { guarded("send done", [&] { handle_tx_done(ok, e); }); };
    cb.on_manual_break = [this] {
        guarded("operator break-in", [&] {
            std::lock_guard<std::mutex> lock(mu_);
            if (!manual_break_for_.empty() && on_air_ && on_air_->type == FrameType::Msg)
                requeue_interrupted_tx();
        });
    };
    cb.on_tx_written = [this](const std::string& burst) {
        std::lock_guard<std::mutex> g(mu_);
        written_burst_ = burst;
    };
    cb.on_key_result = [this](const std::string& burst, bool keyed, const std::string& why) {
        guarded("key result", [&] { handle_key_result(burst, keyed, why); });
    };
    cb.on_event = [this](const std::string& t) {
        std::lock_guard<std::mutex> g(mu_);
        log("", t);
    };
    modem_->start(cb);
    running_ = true;
    thread_ = std::thread([this] { loop(); });
}

void Core::stop() {
    if (gk_) gk_->halt();
    if (!running_.exchange(false)) return;
    if (thread_.joinable()) thread_.join();
    {
        std::lock_guard<std::mutex> lock(mu_);
        close_tx_connection(false);
    }
    modem_->stop();
}

namespace {
bool formal_ack_body(const std::string& body) {
    std::istringstream lines(body);
    for (std::string line; std::getline(lines, line);) {
        const auto start = line.find_first_not_of(" \t\r");
        if (start == std::string::npos) continue;
        for (char& c : line) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (line.compare(start, 13, "MSGID/AKNLDG/") == 0) return true;
    }
    return false;
}
}  // namespace

std::shared_ptr<const Service> Core::service_setup(const std::string& name) const {
    const auto tables = services_ptr();
    const Service* service = tables ? tables->find(name) : nullptr;
    return service ? std::shared_ptr<const Service>(tables, service) : nullptr;
}

std::string Core::submit(const std::string& to, char prec, const std::string& body, std::string* error,
                         const SendOpts& o) {
    auto fail = [&](const std::string& e) {
        if (error) *error = e;
        return std::string();
    };
    if (!valid_station(to)) return fail("station must be 1-16 characters of A-Z, 0-9 or '-'");
    if (to == cfg_.station) return fail("that is this station");
    if (is_broadcast(cfg_.station)) return fail("this station can't be called ALL: ALL is the broadcast address");
    if (!valid_prec(prec)) return fail("precedence must be Z, O, P or R");
    if (body.empty()) return fail("message is empty");
    if (body.size() > kMaxBody) return fail("message is longer than " + std::to_string(kMaxBody) + " bytes");
    if (!o.link.empty() && o.link != "plain") return fail("link must be plain or left out");
    // link = controller: channel selection is the link controller's (D.4.2.8.2).
    if (sis_link() && !o.channel.empty()) return fail("refused: the station controller chooses the channel");
    // The one route function: the message's service, or the crossing refused.
    Route rt = route_for(o.service, to, o.channel, o.route_service);
    if (!rt.ok) return fail(rt.refusal);
    // The service's cipher lock: no enciphered traffic, and no format
    // enciphered by definition, in a service locked to plaintext. The format
    // is not a service check (docs/api.md, Services, "Format eligibility").
    std::shared_ptr<const Services> tables = std::atomic_load(&services_);
    if (const Service* sv = tables ? tables->find(rt.service) : nullptr) {
        if (o.enciphered && !sv->encryption)
            return fail("refused: the " + rt.service + " service carries no enciphered traffic");
        if (std::string why = compose::format_refusal(o.format, rt.service, sv->encryption); !why.empty())
            return fail("refused: " + why);
    }
    const auto setup = service_setup(rt.service);
    if (!setup) return fail(no_table(rt.service));
    if (prec == 'Z' && !setup->flash_allowed) return fail("FLASH is disabled for service " + rt.service);
    if (!setup->circuit.qsl) {
        acp201::Chat chat;
        if (acp201::parse(body, chat, nullptr) && chat.kind == acp201::Kind::Receipt)
            return fail("QSL is disabled for service " + rt.service);
    }
    if (!setup->circuit.formal_ack && formal_ack_body(body))
        return fail("formal acknowledgment is disabled for service " + rt.service);
    const bool held = o.held || (prec == 'Z' && setup->hold_flash);
    // The source is the service's own address, never a station-wide one.
    std::string why_no_address;
    const std::string source = service_address(rt.service, &why_no_address);
    if (source.empty()) return fail("refused: " + why_no_address);

    std::lock_guard<std::mutex> g(mu_);
    Message m;
    m.world = rt.service;
    m.channel = o.channel;
    m.link = o.link;
    m.id = cfg_.station + "-" + std::to_string(store_.next_seq());
    m.direction = "out";
    m.src = source;
    m.dst = to;
    m.prec = prec;
    m.body = body;
    m.state = held ? "held" : "queued";
    m.created_at = m.updated_at = now_utc();
    if (o.relay) {
        if (!store_.queue_relay(m, *o.relay)) return fail("relay intent is not due in its service");
    } else if (!o.misroute_for.empty()) {
        if (!store_.queue_misroute_draft(m, o.misroute_for)) return fail("misroute notice already drafted");
    } else if (o.auto_qsl_for.empty()) {
        store_.insert(m);
    } else if (!store_.queue_auto_qsl(m, o.auto_qsl_for, o.auto_qsl_at)) {
        return fail("automatic QSL is already queued or its intent is missing");
    }
    log(m.id, std::string(held ? "held " : "queued ") + prec_name(prec) + " for " + to + " (" + m.world +
                  (m.channel.empty() ? std::string() : ", channel " + m.channel) + ")");
    return m.id;
}

Route Core::route_for(const std::string& service, const std::string& to, const std::string& channel,
                      const std::string& route_service) {
    RouteAsk a;
    a.service = service;
    a.to = to;
    a.channel = channel;
    a.route_service = route_service;
    std::set<std::string> on;
    {
        std::lock_guard<std::mutex> g(on_mu_);
        if (on_set_) {
            on = on_;
            a.on = &on;
        }
    }
    std::shared_ptr<const Services> s = std::atomic_load(&services_);
    return route(s.get(), ops_.get(), a);
}

void Core::set_ops(std::shared_ptr<Ops> ops) {
    ops_ = std::move(ops);
    if (ops_)
        ops_->set_service_check([this](const std::string& name) {
            std::shared_ptr<const Services> s = std::atomic_load(&services_);
            return s && s->valid(name);
        });
}

void Core::set_services_on(const std::vector<std::string>& on) {
    std::lock_guard<std::mutex> g(on_mu_);
    on_ = std::set<std::string>(on.begin(), on.end());
    on_set_ = true;
}

bool Core::service_on(const std::string& name) const {
    std::shared_ptr<const Services> s = std::atomic_load(&services_);
    const Service* sv = s ? s->find(name) : nullptr;
    if (!sv || !sv->worked) return false;
    std::lock_guard<std::mutex> g(on_mu_);
    return !on_set_ || on_.count(name) > 0;
}

std::vector<std::string> Core::services_on() const {
    std::vector<std::string> out;
    std::shared_ptr<const Services> s = std::atomic_load(&services_);
    if (s)
        for (const Service* x : s->all())
            if (service_on(x->name)) out.push_back(x->name);
    return out;
}

namespace {
// The addresses in an identity file, in file order: the first word of each
// line, '#' comments and blank lines skipped, upper case, '@' taken off, each a
// valid station address. *found is whether the file could be read.
std::vector<std::string> identity_addresses(const std::string& file, bool* found) {
    std::vector<std::string> out;
    std::ifstream f(file);
    *found = static_cast<bool>(f);
    for (std::string line; std::getline(f, line);) {
        if (size_t h = line.find('#'); h != std::string::npos) line.resize(h);
        std::istringstream in(line);
        std::string a;
        if (!(in >> a)) continue;
        std::string c;
        for (char ch : a)
            if (ch != '@') c += static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        if (valid_station(c) && std::find(out.begin(), out.end(), c) == out.end()) out.push_back(c);
    }
    return out;
}
}  // namespace

std::string Core::own_file(const Service& sv, const sv::Paths& p) const {
    // Only a table that names an identity file has one; a test stand's own file
    // stands in for the host's, never adds one to a table with none.
    const std::string host = sv::service_own(p, sv);
    if (host.empty()) return host;
    auto it = cfg_.own_address_files.find(sv.name);
    return it == cfg_.own_address_files.end() ? host : it->second;
}

std::string Core::service_address(const std::string& service, std::string* why) const {
    auto none = [&](const std::string& what) {
        if (why) *why = "the " + service + " service has no address of its own: " + what;
        return std::string();
    };
    std::shared_ptr<const Services> tables = std::atomic_load(&services_);
    const Service* sv = tables ? tables->find(service) : nullptr;
    if (!sv) {
        if (why) *why = no_table(service);
        return "";
    }
    const std::string file = own_file(*sv, sv::paths());
    if (file.empty()) {
        // A table with no identity file: the station's call is this service's address.
        if (cfg_.station.empty()) return none("this station has no call set");
        return cfg_.station;
    }
    // Read at each send: an identity_set counts for the next message.
    bool found = false;
    auto a = identity_addresses(file, &found);
    const std::string name = std::filesystem::path(file).filename().string();
    if (!found) return none("its identity file " + name + " is not there");
    if (a.empty()) return none("its identity file " + name + " holds no address");
    return a.front();
}

bool Core::is_own_address(const std::string& call) const {
    if (call == cfg_.station) return true;
    std::shared_ptr<const Services> tables = std::atomic_load(&services_);
    if (!tables) return false;
    const sv::Paths p = sv::paths();
    for (const Service* x : tables->all()) {
        const std::string file = own_file(*x, p);
        if (file.empty()) continue;
        bool found = false;
        for (auto& a : identity_addresses(file, &found))
            if (a == call) return true;
    }
    return false;
}

bool Core::is_own_address(const std::string& call, const std::string& service) const {
    if (call.empty()) return false;
    const auto tables = std::atomic_load(&services_);
    const Service* sv = tables ? tables->find(service) : nullptr;
    if (!sv) return false;
    const auto file = own_file(*sv, sv::paths());
    if (file.empty()) return call == cfg_.station;
    bool found = false;
    const auto addresses = identity_addresses(file, &found);
    return std::find(addresses.begin(), addresses.end(), call) != addresses.end();
}

std::string Core::call_service(const std::string& call, std::string* why) const {
    std::string c;
    for (char ch : call)
        if (ch != '@' && !std::isspace(static_cast<unsigned char>(ch)))
            c += static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    if (c.empty() || is_broadcast(c)) return "";
    if (ops_)
        if (auto e = ops_->book_find(c); e && !e->world.empty()) {
            if (why) *why = "the station book has " + e->name + " in the " + e->world + " service";
            return e->world;
        }
    std::shared_ptr<const Services> s = std::atomic_load(&services_);
    auto known = sv::service_calls(s.get());
    if (auto it = known.find(c); it != known.end()) {
        if (why) *why = it->second.why;
        return it->second.service;
    }
    return "";
}

namespace {
// Whether a service's table allows an automatic mode; "ack" is the core's own
// ACKs and answers: its `acks`, or (until stage 5 sets `acks`) machine answers.
bool table_allows(const Service& sv, const std::string& mode) {
    if (mode == "ack") return sv.circuit.frame_ack && (sv.acks_traffic() || sv.allows("machine"));
    return sv.allows(mode);
}
std::string mode_words(const std::string& mode) {
    return mode == "ack" ? std::string("automatic ACKs or answers") : "automatic mode " + mode;
}
}  // namespace

std::string Core::station_refusal(const std::string& call, const std::string& mode) const {
    std::string why;
    const std::string svc = call_service(call, &why);
    if (svc.empty()) return "";
    std::shared_ptr<const Services> s = std::atomic_load(&services_);
    const Service* sv = s ? s->find(svc) : nullptr;
    if (sv && table_allows(*sv, mode)) return "";
    return call + " is a station of the " + svc + " service (" + why + "), whose table allows no " + mode_words(mode);
}

std::string Core::auto_refusal(const std::string& call, const std::string& service, const std::string& mode) const {
    if (service.empty()) return "it has no service (the message it answers has none, or its station is not in the book)";
    std::shared_ptr<const Services> s = std::atomic_load(&services_);
    const Service* sv = s ? s->find(service) : nullptr;
    if (!sv) return no_table(service);
    if (!service_on(service)) return "the " + service + " service is off on this station";
    if (!table_allows(*sv, mode)) return "the " + service + " service's table allows no " + mode_words(mode);
    std::string why;
    const std::string theirs = call_service(call, &why);
    if (!theirs.empty() && theirs != service)
        return call + " is a station of the " + theirs + " service (" + why + "), not of the " + service + " service";
    return station_refusal(call, mode);
}

RadioReport Core::radio_channel() {
    std::shared_ptr<GaleKey> gk = gk_;
    return gk ? gk->radio() : RadioReport();
}

std::string Core::radio_label_locked() {
    if (!gk_) return "";
    RadioReport r = gk_->radio();
    return r.known ? r.label : std::string();
}

std::string Core::heard_service(const ModemDecode& d) {
    // By label, never by dial (docs/api.md, Services, "Received traffic"): the
    // capture's own service, else its label's channel in the plan.
    std::shared_ptr<const Services> s = std::atomic_load(&services_);
    std::string svc = d.service;
    for (auto& c : svc) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (!svc.empty() && s && s->valid(svc)) return svc;
    if (!d.label.empty() && ops_)
        if (auto c = ops_->channels().by_label(d.label)) return c->world;
    return "";
}

std::string Core::submit_codress(const std::string& to, char prec, const std::string& codress,
                                 const std::string& clear, const std::string& key, std::string* error,
                                 const SendOpts& o) {
    if (formal_ack_body(clear)) {
        const auto route = route_for(o.service, to, o.channel, o.route_service);
        const auto setup = service_setup(route.service);
        if (route.ok && setup && !setup->circuit.formal_ack) {
            if (error) *error = "formal acknowledgment is disabled for service " + route.service;
            return "";
        }
    }
    SendOpts oc = o;
    oc.enciphered = true;
    if (oc.format.empty()) oc.format = "ACP127_CODRESS";
    std::string id = submit(to, prec, codress, error, oc);
    if (id.empty()) return id;
    std::lock_guard<std::mutex> g(mu_);
    store_.set_clear(id, clear, key);
    log(id, "enciphered with key " + key);
    return id;
}

bool Core::replace_identity(const station::Identity& id, std::string* error) {
    if (!station::save_identity(id_path_, id, error)) return false;
    std::lock_guard<std::mutex> g(mu_);
    if (id_) id_->wipe();
    id_ = std::make_shared<station::Identity>(id);
    log("", "station keys restored from backup: fingerprint " + station::fingerprint(station::card_of(id)));
    return true;
}

std::optional<station::Card> Core::card_for(const std::string& call) {
    std::lock_guard<std::mutex> g(mu_);
    if (id_ && call == id_->station) return station::card_of(*id_);
    auto row = store_.card(call);
    if (!row) return std::nullopt;
    station::Card c;
    if (!station::parse_card(row->card, c, nullptr) || c.station != call) return std::nullopt;
    return c;
}

bool Core::add_card(const std::string& text, const std::string& source, bool replace, station::Card& card,
                    std::string& what, std::string* error) {
    if (!station::parse_card(text, card, error)) return false;
    std::lock_guard<std::mutex> g(mu_);
    if (id_ && card.station == id_->station) {
        if (error) *error = "that is this station's own card";
        return false;
    }
    std::string fp = station::fingerprint(card);
    auto old = store_.card(card.station);
    if (old && old->fingerprint == fp) {
        what = "same";
        return true;
    }
    if (old && !replace) {
        if (error)
            *error = "this station already holds a different card for " + card.station + " (fingerprint " +
                     old->fingerprint + "); the new one is " + fp +
                     ". If that station was rebuilt, check the new fingerprint with it by voice and import with replace";
        log("", "a different station card for " + card.station + " was refused (" + fp + ")");
        return false;
    }
    Store::CardRow r;
    r.station = card.station;
    r.card = station::card_text(text);
    r.fingerprint = fp;
    r.source = source;
    r.added = now_utc();
    store_.put_card(r);
    what = old ? "replaced" : "added";
    log("", "station card for " + card.station + " " + what + ", fingerprint " + fp + " (not yet checked by voice)");
    return true;
}

std::vector<Store::CardRow> Core::cards() {
    std::lock_guard<std::mutex> g(mu_);
    return store_.cards();
}

bool Core::verify_card(const std::string& call, const std::string& fingerprint, std::string* error) {
    std::lock_guard<std::mutex> g(mu_);
    auto row = store_.card(call);
    if (!row) {
        if (error) *error = "no card for " + call;
        return false;
    }
    std::string a, b;
    for (char c : fingerprint)
        if (c != ' ' && c != '-') a += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    for (char c : row->fingerprint)
        if (c != ' ') b += c;
    if (a != b) {
        if (error) *error = "that is not " + call + "'s fingerprint on the card held here (" + row->fingerprint + ")";
        return false;
    }
    store_.set_card_verified(call, true);
    log("", "station card for " + call + " checked by voice");
    return true;
}

bool Core::card_verified(const std::string& call) {
    std::lock_guard<std::mutex> g(mu_);
    auto row = store_.card(call);
    return row && row->verified;
}

bool Core::set_card_keymaster(const std::string& call, bool keymaster, std::string* error) {
    std::lock_guard<std::mutex> g(mu_);
    auto row = store_.card(call);
    if (!row) {
        if (error) *error = "no card for " + call;
        return false;
    }
    if (keymaster && !row->verified) {
        if (error) *error = "check " + call + "'s fingerprint by voice first (card_check), then name it a keymaster";
        return false;
    }
    store_.set_card_keymaster(call, keymaster);
    log("", call + (keymaster ? " named a keymaster: its sealed key tapes will open here"
                              : " is no longer a keymaster here"));
    return true;
}

bool Core::card_keymaster(const std::string& call) {
    std::lock_guard<std::mutex> g(mu_);
    auto row = store_.card(call);
    return row && row->keymaster;
}

bool Core::add_trusted_card(const std::string& text, const std::string& source, bool keymaster, bool replace,
                            station::Card& card, std::string& what, std::string* error) {
    if (!station::parse_card(text, card, error)) return false;
    std::lock_guard<std::mutex> g(mu_);
    if (id_ && card.station == id_->station) {
        what = "own";
        return true;
    }
    std::string fp = station::fingerprint(card);
    auto old = store_.card(card.station);
    if (old && old->fingerprint != fp && !replace) {
        if (error)
            *error = "this station already holds a different card for " + card.station + " (" + old->fingerprint +
                     "); the one here is " + fp + ". Check it with " + card.station + " by voice before replacing";
        log("", "a different station card for " + card.station + " was refused (" + fp + ", from " + source + ")");
        return false;
    }
    Store::CardRow r;
    r.station = card.station;
    r.card = station::card_text(text);
    r.fingerprint = fp;
    r.source = source;
    r.added = old && old->fingerprint == fp ? old->added : now_utc();
    r.verified = true;
    r.keymaster = keymaster || (old && old->fingerprint == fp && old->keymaster);
    store_.put_card(r);
    what = !old ? "added" : old->fingerprint == fp ? "same" : "replaced";
    log("", "station card for " + card.station + " " + what + " from " + source + ", fingerprint " + fp +
                (r.keymaster ? ", keymaster" : ""));
    return true;
}

bool Core::accept_keymaster(const std::string& call, const std::string& fingerprint, const std::string& how,
                            std::string* error) {
    if (!verify_card(call, fingerprint, error)) return false;
    std::lock_guard<std::mutex> g(mu_);
    store_.set_card_keymaster(call, true);
    store_.clear_keymaster_refused(call);
    log("", "the member accepted " + call + " as a keymaster" + (how.empty() ? "" : " after a check " + how) +
                ": its sealed key tapes will open here");
    return true;
}

bool Core::refuse_keymaster(const std::string& call, std::string* error) {
    std::lock_guard<std::mutex> g(mu_);
    auto row = store_.card(call);
    if (!row) {
        if (error) *error = "no card for " + call;
        return false;
    }
    store_.set_card_keymaster(call, false);
    store_.set_keymaster_refused(call, row->fingerprint, now_utc());
    log("", "the member refused " + call + " (" + row->fingerprint + ") as a keymaster: its key tapes won't be taken");
    return true;
}

std::string Core::keymaster_choice(const std::string& call, const std::string& fingerprint) {
    std::lock_guard<std::mutex> g(mu_);
    if (id_ && call == id_->station) return "accepted";
    auto row = store_.card(call);
    if (row && row->fingerprint == fingerprint && row->keymaster) return "accepted";
    auto r = store_.keymaster_refused(call);
    if (r && *r == fingerprint) return "refused";
    return "undecided";
}

void Core::put_pending_handout(const Store::PendingHandout& p) {
    std::lock_guard<std::mutex> g(mu_);
    store_.put_pending_handout(p);
}

void Core::remove_pending_handout(const std::string& key) {
    std::lock_guard<std::mutex> g(mu_);
    store_.remove_pending_handout(key);
}

std::vector<Store::PendingHandout> Core::pending_handouts() {
    std::lock_guard<std::mutex> g(mu_);
    return store_.pending_handouts();
}

void Core::note(const std::string& text) {
    std::lock_guard<std::mutex> g(mu_);
    log("", text);
}

void Core::note_on(const std::string& msg_id, const std::string& text) {
    std::lock_guard<std::mutex> g(mu_);
    log(msg_id, text);
}

int Core::purge(const std::vector<std::string>& ids, const std::string& why) {
    std::lock_guard<std::mutex> g(mu_);
    int n = 0;
    for (auto& id : ids) {
        if (!store_.exists(id)) continue;
        store_.remove(id);
        told_waiting_.erase(id);
        ++n;
    }
    log("", "purged " + std::to_string(n) + " message(s): " + why);
    return n;
}

std::optional<std::pair<std::string, std::string>> Core::clear(const std::string& id) {
    std::lock_guard<std::mutex> g(mu_);
    return store_.clear(id);
}

void Core::tie_cipher() {
    auto s = cipher();
    if (!keys_) return;
    std::weak_ptr<cipher::Slot> w = s;
    keys_->set_cipher(
        s->info().name.empty() ? "none" : s->info().name,
        [w](const std::string& ind, const std::string& key, std::string* e) {
            auto sl = w.lock();
            std::string ready;
            if (!sl) return false;
            bool ok = sl->load_key(ind, key, ready, e);
            crypto::wipe(ready);
            return ok;
        },
        [w](const std::string& ind, const std::string& key) {
            auto sl = w.lock();
            std::string c;
            if (!sl || !sl->key_check(ind, key, c, nullptr)) return std::string("----");
            return c;
        });
}

void Core::read_codress(const std::string& id, const std::string& body) {
    std::string ind = codress::indicator_of(body);
    if (ind.empty()) return;
    auto slot = cipher();
    if (!slot->usable()) {
        log(id, "codress in key " + ind + " not read: " + slot->why_unusable());
        return;
    }
    std::string key;
    if (!keys_ || !keys_->receive_key(ind, key)) {
        log(id, "codress in key " + ind + ": this station holds no such key, so it can't be read here");
        return;
    }
    // ---- CIPHER HAND-OFF (receive) -----------------------------------------
    // The text as heard goes to the cipher here, at the same point where MSC's
    // CP hands received traffic to its cipher library, and comes back as the
    // clear message. Do not move this line. The enciphered-traffic header, its
    // checksum and compression are the library's side and are not read here.
    // docs/cp-link.md, "The cipher hand-off".
    // --------------------------------------------------------------------------
    std::string plain, err;
    bool ok = codress::decipher(*slot, body, key, plain, &err);
    crypto::wipe(key);
    if (!ok) {
        log(id, "codress in key " + ind + " could not be read: " + err);
        return;
    }
    store_.set_clear(id, plain, ind);
    log(id, "deciphered with key " + ind);
}

int64_t Core::next_counter(const std::string& key, int64_t wrap) {
    std::lock_guard<std::mutex> g(mu_);
    return store_.next_counter(key, wrap);
}

CoreStatus Core::status() {
    std::lock_guard<std::mutex> g(mu_);
    CoreStatus s;
    s.station = cfg_.station;
    s.modem = modem_->describe();
    s.modem_ready = modem_->ready();
    s.modem_busy = modem_->busy();
    s.sending = on_air_ ? on_air_->id + (on_air_->type == FrameType::Ack ? " (ack)" : "") : "";
    s.counts = store_.counts();
    s.frames_dropped = parser_.dropped();
    s.acks_waiting = static_cast<int>(acks_.size());
    s.link_gate = cfg_.link_gate;
    s.emcon = emcon_;
    if (link_) {
        s.link = link_->state();
        if (cfg_.link_gate)
            for (auto& m : store_.queue(1000))
                if (m.state == "queued" && !is_broadcast(m.dst) && !link_->link_up(m.dst)) ++s.held_for_link;
    }
    return s;
}

bool Core::waits_for_link(const std::string& station) const {
    if (is_broadcast(station)) return false;
    return cfg_.link_gate && (!link_ || !link_->link_up(station));
}

std::vector<Message> Core::list(int limit) {
    std::lock_guard<std::mutex> g(mu_);
    return store_.list(limit);
}

std::vector<Message> Core::queue(int limit) {
    std::lock_guard<std::mutex> g(mu_);
    return store_.queue(limit);
}

std::vector<Message> Core::written_out(int limit) {
    std::lock_guard<std::mutex> g(mu_);
    return store_.written_out(limit);
}

std::vector<Event> Core::events(int64_t after, int limit) {
    std::lock_guard<std::mutex> g(mu_);
    return store_.events(after, limit);
}

std::optional<Store::OutReceipt> Core::out_receipt(const std::string& out_id) {
    std::lock_guard<std::mutex> g(mu_);
    return store_.out_receipt(out_id);
}

std::optional<Store::OutReceipt> Core::receipt_for(const std::string& receipt_id) {
    std::lock_guard<std::mutex> g(mu_);
    return store_.receipt_for(receipt_id);
}

std::optional<Message> Core::get(const std::string& id) {
    std::lock_guard<std::mutex> g(mu_);
    return store_.get(id);
}

std::optional<Store::ReceptionRow> Core::reception(const std::string& id) {
    std::lock_guard<std::mutex> g(mu_);
    auto r = store_.reception(id);
    if (r && r->block.empty()) return std::nullopt;
    return r;
}

void Core::tick() {
    std::lock_guard<std::mutex> g(mu_);
    if (link_) {
        // Log when the clock source changes, so the log shows when message
        // times stopped (or started) coming from WWV.
        LinkState ls = link_->state();
        std::string c = ls.reachable ? (ls.clock == "wwv" ? "wwv" : "host") : "";
        if (!c.empty() && c != told_clock_) {
            log("", c == "wwv" ? "clock set by WWV" : "clock not set by WWV: times come from this computer's clock");
            told_clock_ = c;
        }
    }
    // Keys past their receive hold are zeroized (keys.h).
    if (keys_)
        for (auto& line : keys_->sweep()) log("", line);
    if (ops_ && std::chrono::steady_clock::now() >= next_sched_) {
        // Scheduled nets: open the ones set to open themselves, say the rest once.
        next_sched_ = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        for (auto& line : ops_->sched_tick()) log("", line);
    }
    // Messages whose ack is overdue go again, or wait as unacked.
    if (cfg_.ack_timeout_s > 0)
        for (auto& m : store_.overdue_acks(now_utc()))
            no_ack(m, "no ack from " + m.dst + " after " + std::to_string(cfg_.ack_timeout_s) + " s");
    // Resends held for a net slot go to the queue at its start.
    release_due_parts();
    // Automatic sends already written: gale-key is asked under their standing mode.
    key_automatic();
    // y dialogs dropped without their y (answered n, expired, closed): undone.
    undo_unanswered();
    // Handling times, expiry.
    age_queue();
    // Bare text that stopped part-way is taken as it stands.
    if (!loose_.empty() &&
        std::chrono::steady_clock::now() - last_loose_ >= std::chrono::seconds(cfg_.loose_quiet_s)) {
        rx_service_ = loose_service_;  // the held text's own service
        rx_sha_ = loose_sha_;          // and its burst's
        cut_loose(true);
    }

    if (emcon_) return;
    if (on_air_ && on_air_->type == FrameType::Msg && on_air_->prec != 'Z') {
        const auto active = store_.get(on_air_->id);
        const auto setup = active ? service_setup(active->world) : nullptr;
        if (setup && setup->flash_allowed && active->state == "sending") {
            const auto flash = store_.next_to_send(now_utc(), [&](const Message& queued) {
                return queued.prec == 'Z' && queued.world == active->world &&
                       (!cfg_.link_gate || !waits_for_link(queued.dst)) &&
                       route_for(queued.world, queued.dst, queued.channel).ok;
            });
            if (flash) {
                // ACP 127(G) §151.b and ACP 126(C) §309.a,c.
                if (modem_->can_interrupt_tx()) {
                    if (modem_->interrupt_tx()) requeue_interrupted_tx();
                } else if (setup->flash_fallback == FlashFallback::FrameBoundary) {
                    if (modem_->can_stop_between_frames() && modem_->stop_between_frames())
                        requeue_interrupted_tx();
                } else if (setup->flash_fallback == FlashFallback::OperatorBreak &&
                           manual_break_for_.empty()) {
                    manual_break_for_ = flash->id;
                    // ACP 126(C) §309.b–c: manual simplex break-in is a
                    // series of hyphens, then indication of the higher precedence.
                    // The modem confirms the manual stop before the core retransmits.
                    log(flash->id, "FLASH waiting: if using ACP 126 simplex, break in with repeated hyphens "
                                   "and indicate FLASH precedence; the interrupted copy will be resent");
                }
            }
        }
    }
    if (tx_connection_ && !on_air_ && !modem_->tx_connection_up()) close_tx_connection(true);
    if (on_air_ || !modem_->ready() || modem_->busy()) return;
    if (cfg_.tx_gap_s > 0 && std::chrono::steady_clock::now() - last_air_ < std::chrono::seconds(cfg_.tx_gap_s))
        return;

    if (!acks_.empty()) {
        Answer a = acks_.front();
        if (tx_connection_ && (a.world != tx_connection_->service || a.f.dst != tx_connection_->peer))
            close_tx_connection(false);
        // The airtime point: an ACK is an automatic send, so the table of the
        // message it answers must allow it, and so must the station's own.
        std::string why = a.orderwire ? station_refusal(a.f.dst, "ack") : auto_refusal(a.f.dst, a.world, "ack");
        if (!why.empty()) {
            acks_.pop_front();
            log(a.orderwire ? "" : a.f.id, "not sent to " + a.f.dst + ": " + why);
            if (!a.orderwire) store_.frame_ack(a.f.id, "refused", why);
            return;
        }
        if (modem_->send(a.raw.empty() ? encode(a.f) : a.raw + "\r\n")) {
            acks_.pop_front();
            on_air_ = a.f;
            on_air_plain_ = !a.raw.empty();
            if (a.orderwire) log("", "orderwire to " + a.f.dst + ": " + a.raw);
            else
                log(a.f.id, (a.raw.empty() ? "sending ack to " : "sending " + a.raw.substr(0, a.raw.find('|')) + " to ") +
                                a.f.dst);
        }
        return;
    }

    std::optional<Message> next;
    if (cfg_.link_gate) {
        next = store_.next_to_send(now_utc(), [this](const Message& message) {
            return !waits_for_link(message.dst);
        });
        // Say once per message that it waits, and for whom. One that has
        // waited link_wait_s gives up.
        auto now_s = std::chrono::steady_clock::now();
        for (auto& m : store_.queue(1000)) {
            if (m.state != "queued" || !waits_for_link(m.dst)) {
                waiting_since_.erase(m.id);
                continue;
            }
            auto since = waiting_since_.emplace(m.id, now_s).first->second;
            if (told_waiting_.insert(m.id).second) log(m.id, "waiting for a link to " + m.dst);
            if (cfg_.link_wait_s > 0 && now_s - since >= std::chrono::seconds(cfg_.link_wait_s)) {
                std::string why = "no link to " + m.dst + " after " + std::to_string(cfg_.link_wait_s) + " s";
                store_.set_state(m.id, "failed", why);
                log(m.id, "gave up: " + why + "; requeue to try again");
                waiting_since_.erase(m.id);
                told_waiting_.erase(m.id);
            }
        }
    } else {
        next = store_.next_to_send(now_utc());
    }
    if (tx_connection_) {
        const auto policy = service_setup(tx_connection_->service);
        const auto same_hop = [this](const Message& message) {
            return message.world == tx_connection_->service && message.dst == tx_connection_->peer;
        };
        std::optional<Message> within;
        if (policy && policy->batching == Batching::SameHop &&
            tx_connection_->sent.size() < static_cast<size_t>(policy->batch_limit))
            within = store_.next_to_send(now_utc(), same_hop);
        if (within && (!next || prec_rank(within->prec) <= prec_rank(next->prec))) next = std::move(within);
        else close_tx_connection(false);
    }
    if (!next) return;
    const auto setup = service_setup(next->world);
    if (next->prec == 'Z' && setup && !setup->flash_allowed) {
        store_.set_state(next->id, "failed", "FLASH is disabled for this service");
        log(next->id, "refused at the air: FLASH is disabled for this service");
        return;
    }
    // The airtime point: the route function again, with the message's own
    // service and channel, so a book entry changed since it was queued is caught.
    if (Route rt = route_for(next->world.empty() ? std::string("(none)") : next->world, next->dst, next->channel);
        !rt.ok) {
        const std::string why = rt.refusal;
        if (rt.no_table) {
            // Its service has no table (an upgrade before the tables are
            // installed): it waits queued, with the reason, and is never failed for it.
            const std::string wait = "waits: " + rt.refusal.substr(rt.refusal.rfind("refused: ", 0) == 0 ? 9 : 0);
            store_.schedule_retry(next->id, now_utc() + 5, wait);
            if (told_no_table_.insert(next->id).second) log(next->id, wait + "; it goes once the table is there");
            return;
        }
        told_no_table_.erase(next->id);
        store_.set_state(next->id, "failed", why);
        log(next->id, "refused at the air: " + why);
        waiting_since_.erase(next->id);
        told_waiting_.erase(next->id);
        return;
    }
    waiting_since_.erase(next->id);
    if (told_waiting_.erase(next->id)) log(next->id, "link to " + next->dst + " is up");
    Frame f;
    f.type = FrameType::Msg;
    f.id = next->id;
    f.src = next->src;
    f.dst = next->dst;
    f.prec = next->prec;
    f.body = next->body;
    const bool plain = next->link == "plain" || (!is_broadcast(f.dst) && store_.link_format(f.dst) == "plain");
    // An ACP 201 chat line sent plain ends its line, as an orderwire or CP
    // answer does: a receiver cuts these lines (a QSL receipt among them) only
    // at a line end or after a quiet spell, so two with none run into one.
    // ACP 127 ends at NNNN and CP's chat form at its "K DD-HHMMZ": both go as
    // they are.
    bool line = false;
    if (plain && !f.body.empty() && f.body.back() != '\n' && f.body.compare(0, 5, "chat|") != 0) {
        acp201::Chat lc;
        line = acp201::parse(f.body, lc, nullptr);
    }
    const std::string bytes = plain ? (line ? f.body + "\r\n" : f.body) : encode(f);
    if (sis_link()) {
        const uint16_t mtu = gk_->sis()->bound_mtu(next->world, false);
        if (mtu > 0 && bytes.size() > mtu) {
            const std::string why = "too long for one burst: " + std::to_string(bytes.size()) +
                                    " bytes, the station controller takes " + std::to_string(mtu);
            store_.set_state(f.id, "failed", why);
            log(f.id, "refused: " + why);
            return;
        }
    }
    if (modem_->manages_tx_connections() && !tx_connection_) {
        if (!modem_->open_tx_connection(next->world, next->dst)) {
            store_.schedule_retry(f.id, now_utc() + 2, "connection is not ready");
            return;
        }
        tx_connection_ = TxConnection{next->world, next->dst, {}};
    }
    store_.mark_sending(f.id);
    if (modem_->send(bytes)) {
        if (tx_connection_) tx_connection_->sent.push_back(f.id);
        if (f.prec == 'Z') flash_started_at_ = now_utc();
        on_air_ = f;
        on_air_plain_ = plain;
        log(f.id, std::string(plain ? "sending as plain text" : "sending") + ", attempt " +
                      std::to_string(next->attempts + 1) +
                      (next->sends ? " (sent " + std::to_string(next->sends) + " time(s) before)" : ""));
    } else {
        if (tx_connection_ && !modem_->tx_connection_up()) close_tx_connection(true);
        store_.schedule_retry(f.id, now_utc() + 2, "modem would not start the send");
    }
}

void Core::loop() {
    while (running_) {
        guarded("tick", [this] { tick(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

void Core::requeue_interrupted_tx() {
    const auto id = on_air_->id;
    if (const auto active = store_.get(id); active && active->state == "sending") {
        store_.requeue(id, true);
        log(id, "interrupted for FLASH; original copy returned to the queue");
    }
    on_air_.reset();
    on_air_plain_ = false;
    written_burst_.clear();
    manual_break_for_.clear();
}

void Core::close_tx_connection(bool lost) {
    if (!tx_connection_) return;
    if (lost) {
        const auto policy = service_setup(tx_connection_->service);
        for (const auto& id : tx_connection_->sent) {
            const auto message = store_.get(id);
            if (!message || !policy || message->state == "cancelled" || message->state == "held") continue;
            const bool acknowledged =
                (policy->delivery_close != DeliveryClose::Qsl && message->state == "acked") ||
                (policy->delivery_close != DeliveryClose::FrameAck && store_.out_receipt(id).has_value());
            if (!acknowledged) {
                store_.requeue(id, true);
                log(id, "connection dropped before delivery-close evidence; original copy returned to the queue");
            }
        }
    }
    modem_->close_tx_connection();
    tx_connection_.reset();
}

void Core::report_flash_wait(const Message& message, int64_t started) {
    if (message.prec == 'Z' && !message.sends)
        log(message.id, "FLASH queue-to-air wait: " +
                        std::to_string(std::max<int64_t>(0, started - message.created_at)) + " s");
}

void Core::handle_tx_done(bool ok, const std::string& err) {
    std::lock_guard<std::mutex> g(mu_);
    if (!on_air_) return;
    Frame f = *on_air_;
    const bool plain = on_air_plain_;
    const auto flash_started = std::exchange(flash_started_at_, 0);
    manual_break_for_.clear();
    on_air_.reset();
    on_air_plain_ = false;
    last_air_ = std::chrono::steady_clock::now();
    const std::string burst = ok ? written_burst_ : std::string();
    written_burst_.clear();

    if (f.type == FrameType::Ack) {
        const bool ow = f.id.compare(0, 3, "OW-") == 0;
        if (!ok) log(ow ? "" : f.id, (ow ? "orderwire to " : "ack to ") + f.dst + " failed: " + err);
        if (!ow) {
            if (!ok) store_.frame_ack(f.id, "failed", err.empty() ? "the modem gave no reason" : err);
            else if (burst.empty()) store_.frame_ack(f.id, "sent", "");
            else store_.frame_ack(f.id, "pending", "written to the outbox as " + burst + "; not keyed yet");
        }
        if (ok && !burst.empty()) {
            // Written to the outbox, not on the air: the controller keys it under
            // standing machine (key_answers), on the channel the radio is on.
            // It takes the service of the message it answers; an orderwire, or
            // an ACK of something not held, that of the station it goes to in
            // the book. None: it is never keyed (docs/api.md, ACK and orderwire).
            AnswerBurst a;
            a.about = ow ? std::string() : f.id;
            a.what = (ow ? "orderwire to " : "ack to ") + f.dst;
            a.dst = f.dst;
            auto m = ow ? std::nullopt : store_.get(f.id);
            a.world = m ? m->world : route_for("", f.dst).service;
            a.channel = sis_link() ? std::string() : radio_label_locked();  // the controller chooses it
            answer_bursts_[burst] = a;
            log(a.about, a.what + " written to the outbox as " + burst +
                             "; not on the air until gale-key keys it (under standing machine)");
        }
        return;
    }
    if (tx_connection_ && !modem_->tx_connection_up()) {
        close_tx_connection(true);
        return;
    }
    if (ok) {
        auto now_m = store_.get(f.id);
        if (now_m && burst.empty()) report_flash_wait(*now_m, flash_started);
        if (now_m && now_m->state == "acked") {
            log(f.id, "sent again, but it was acked meanwhile");
            return;
        }
        if (now_m && now_m->state == "cancelled") return;
        if (!burst.empty()) {
            // The write-back: a file in the outbox is not on the air. It is
            // sent only when its result file says it was keyed
            // (handle_key_result). Its channel is the operator's pick, else
            // the one the controller reports the radio on (docs/api.md, "A
            // send's channel"); the route function checks it before it is
            // handed down.
            // link = controller: none; the controller chooses it, and the y shows it.
            const std::string ch = sis_link() ? std::string()
                                   : now_m && !now_m->channel.empty() ? now_m->channel
                                                                      : radio_label_locked();
            store_.mark_written(f.id, burst, ch);
            log(f.id, "written to the outbox as " + burst + "; not on the air until the controller keys it");
            return;
        }
        // Only our own frames and CP's chat form are answered on the air.
        const bool cp_chat = plain && f.body.compare(0, 5, "chat|") == 0;
        const auto setup = now_m ? service_setup(now_m->world) : nullptr;
        const bool awaits = setup && setup->circuit.frame_ack && !is_broadcast(f.dst) &&
                            cfg_.send_acks && (!plain || cp_chat);
        store_.mark_sent(f.id, awaits && cfg_.ack_timeout_s > 0 ? now_utc() + cfg_.ack_timeout_s : 0);
        if (is_broadcast(f.dst)) log(f.id, "sent to all stations, no ack expected");
        else if (plain && !cp_chat) log(f.id, "sent as plain text; this link has no ack on the air");
        else log(f.id, awaits ? "sent, waiting for ack" : "sent");
        return;
    }
    auto m = store_.get(f.id);
    int attempts = m ? m->attempts : cfg_.max_attempts;
    if (attempts >= cfg_.max_attempts) {
        store_.set_state(f.id, "failed", err);
        log(f.id, "failed after " + std::to_string(attempts) + " attempts: " + err);
    } else {
        int delay = cfg_.retry_delay_s << (attempts - 1);
        store_.schedule_retry(f.id, now_utc() + delay, err);
        log(f.id, "send failed (" + err + "), retry in " + std::to_string(delay) + " s");
    }
}

// ---- the station controller's caller (gale_key.h) ----

void Core::set_gale_key(std::shared_ptr<GaleKey> g) {
    gk_ = std::move(g);
    if (!gk_) return;
    gk_->set_standing_check([this](const std::string& mode, const std::string& service) -> std::string {
        std::shared_ptr<const Services> s = std::atomic_load(&services_);
        const Service* sv = s ? s->find(service) : nullptr;
        if (!sv) return no_table(service);
        if (!sv->allows(mode)) return "its table allows no automatic mode " + mode;
        if (!service_on(service)) return "the " + service + " service is off on this station";
        return "";
    });
    gk_->set_log([this](const std::string& id, const std::string& text) {
        std::lock_guard<std::mutex> lk(mu_);
        log(id, text);
    });
    // A y dialog dropped without its y: its undo runs under mu_, later
    // (y_unanswered, or the loop's tick). Never mu_ here (gale_key.h).
    gk_->set_unanswered([this](const KeyItem& it, const std::string& why) {
        std::lock_guard<std::mutex> lk(y_mu_);
        y_gone_.emplace_back(it.msg_id, why);
    });
    // No tuner sequence here: the controller tells the tuner daemon the
    // channel as part of its own sequence (docs/api.md, Keying).
    // link = controller: the SIS answer is the result (docs/api.md, Transmit).
    gk_->set_sis_result([this](const std::string& burst, SisOutcome outcome, const std::string& why) {
        if (outcome == SisOutcome::unknown) handle_key_unknown(burst, why);
        else handle_key_result(burst, outcome == SisOutcome::keyed, why, "the station controller");
    });
    // link = controller: received traffic comes up as S_UNIDATA_INDICATION
    // (docs/api.md, Keying), from the link's thread with no lock held.
    gk_->set_sis_rx([this](const SisIndication& in) { sis_in(in); });
    // How each indication was heard, from the controller's status.heard, on
    // GaleKey's thread with none of its locks held (docs/api.md, "reception").
    gk_->set_sis_heard([this](const std::string& service, const std::string& sha256, const Reception& r) {
        std::lock_guard<std::mutex> lk(mu_);
        guarded("reception", [&] {
            put_reception(sha256, r,
                          r.report == "controller" ? "from the station controller's status for " + service
                                                   : "no report from the station controller for " + service);
        });
    });
}

bool Core::key_checks(const Store::KeyRow& r, std::string* error, const std::string* channel) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    if (r.state != "written" || r.burst.empty())
        return fail(r.id + " is " + r.state + ", not a burst written to the outbox waiting for its key");
    const bool sis = sis_link();
    if (r.asked)
        return fail("the controller already has " + r.burst + (sis ? "; its SIS answer decides" : "; its BURST.key.json decides"));
    const std::string& ch = channel ? *channel : r.channel;
    if (!sis && r.channel.empty())
        return fail(r.burst + " has no channel (none picked, and the controller reported none when it was "
                              "written): never handed down; requeue it once one is set");
    if (!r.mode.empty()) {
        // An automatic send: its service's table must allow the mode.
        if (std::string why = auto_refusal(r.dst, r.world, r.mode); !why.empty())
            return fail("not keyed to " + r.dst + ": " + why);
    }
    // The route function: the burst's, the message's, the destination's and
    // the channel's services are one.
    if (Route rt = route_for(r.world.empty() ? std::string("(none)") : r.world, r.dst, ch); !rt.ok)
        return fail("not keyed: " + rt.refusal);
    if (emcon_) return fail("EMCON is on: nothing is handed to the controller until it is off");
    return true;
}

bool Core::key_item(const std::string& msg_id, const std::string& burst, KeyItem& it, std::string* error) {
    std::lock_guard<std::mutex> g(mu_);
    std::optional<std::string> id = msg_id.empty() ? store_.id_by_burst(burst) : std::optional<std::string>(msg_id);
    auto r = id ? store_.key_row(*id) : std::nullopt;
    if (!r) {
        if (error)
            *error = msg_id.empty() ? (burst.empty() ? std::string("name a msg_id or a burst: a prepare is only for a "
                                                                   "burst already written to the outbox")
                                                     : burst + " is no burst of a message of ours: never handed down")
                                    : "no outgoing message " + msg_id;
        return false;
    }
    if (!burst.empty() && r->burst != burst) {
        if (error) *error = burst + " is not " + r->id + "'s burst now";
        return false;
    }
    if (!key_checks(*r, error)) return false;
    it = KeyItem{r->id, r->burst, r->world, r->channel, r->dst};
    if (const Services* sv = services())
        if (const Service* t = sv->find(r->world)) it.station_id = t->station_id;
    return true;
}

bool Core::claim_key(const KeyItem& it, std::string* error) {
    std::lock_guard<std::mutex> g(mu_);
    auto r = store_.key_row(it.msg_id);
    if (!r) {
        if (error) *error = "no outgoing message " + it.msg_id;
        return false;
    }
    // link = controller: the row holds no channel; the y's is the controller's send_channel.
    const bool sis = sis_link();
    if (r->burst != it.burst || (!sis && r->channel != it.channel) || r->world != it.service) {
        if (error) *error = it.msg_id + "'s burst changed since the y dialog opened: open it again";
        return false;
    }
    if (!key_checks(*r, error, sis ? &it.channel : nullptr)) return false;
    if (!store_.claim_key(it.msg_id, it.burst)) {
        if (error) *error = "the controller already has " + it.burst;
        return false;
    }
    return true;
}

void Core::unclaim_key(const KeyItem& it) {
    std::lock_guard<std::mutex> g(mu_);
    store_.unclaim_key(it.msg_id, it.burst);
}

void Core::undo_on_n(const std::string& out_id, const std::string& qsl_of, int64_t qsl_at) {
    if (out_id.empty()) return;
    std::lock_guard<std::mutex> g(mu_);
    YUndo u;
    u.qsl_of = qsl_of;
    u.qsl_at = qsl_at;
    y_undo_[out_id] = u;
}

void Core::y_unanswered() {
    std::lock_guard<std::mutex> g(mu_);
    undo_unanswered();
}

// Caller holds mu_.
void Core::undo_unanswered() {
    std::vector<std::pair<std::string, std::string>> gone;
    {
        std::lock_guard<std::mutex> lk(y_mu_);
        gone.swap(y_gone_);
    }
    for (auto& [id, why] : gone) {
        auto u = y_undo_.find(id);
        if (u == y_undo_.end()) continue;
        const YUndo x = u->second;
        y_undo_.erase(u);
        // Only while no y has handed it down: written and not asked, or queued again.
        auto m = store_.get(id);
        auto r = store_.key_row(id);
        if (!m || !(m->state == "queued" || (m->state == "written" && r && !r->asked))) continue;
        if (!x.qsl_of.empty()) {
            store_.set_state(id, "cancelled", "cancelled: " + why);
            log(id, "QSL receipt cancelled: " + why + " (was " + m->state + ")");
            bool cleared = false;
            if (x.qsl_at != 0) {
                try {
                    cleared = store_.clear_qsl(x.qsl_of, x.qsl_at);
                } catch (const std::exception& e) {
                    log(x.qsl_of, std::string("QSL mark not cleared: ") + e.what());
                }
            }
            if (cleared) log(x.qsl_of, "QSL mark cleared: " + why + " to the receipt " + id);
        } else if (x.held) {
            store_.set_state(id, "held", "held again: " + why);
            log(id, "held again: " + why + " (it was released or requeued from held; was " + m->state + ")");
        }
    }
}

void Core::set_key_mode(const std::string& msg_id, const std::string& mode) {
    // ale is the controller's ALE answer: no burst the core writes is keyed under it.
    if (!core_standing_mode(mode) || mode == "ale") return;
    std::lock_guard<std::mutex> g(mu_);
    store_.set_key_mode(msg_id, mode);
}

void Core::standing_off(const std::string& mode, const std::string& why) {
    if (gk_) gk_->revoke(mode, why);
}

size_t Core::answer_bursts() {
    std::lock_guard<std::mutex> g(mu_);
    return answer_bursts_.size();
}

// Caller holds mu_. ACK and orderwire bursts: keyed under standing machine
// only, MARS only, on the channel they were written on (ask 40).
void Core::key_answers(bool machine_on) {
    const auto now = std::chrono::steady_clock::now();
    for (auto it = answer_bursts_.begin(); it != answer_bursts_.end();) {
        const std::string burst = it->first;
        AnswerBurst& a = it->second;
        if (a.queued || a.asked) {
            ++it;
            continue;
        }
        std::string why = auto_refusal(a.dst, a.world, "machine");
        if (why.empty() && a.channel.empty() && !sis_link())
            why = "the controller reported no channel when it was written: never handed down";
        if (why.empty())
            if (Route rt = route_for(a.world, a.dst, a.channel); !rt.ok) why = rt.refusal;
        if (!why.empty()) {
            // Never to be keyed: said once, and not held any longer.
            log(a.about, a.what + " (" + burst + ") not handed to the controller: " + why);
            store_.frame_ack(a.about, "refused", why);
            key_told_.erase(burst);
            it = answer_bursts_.erase(it);
            continue;
        }
        ++it;
        if (!machine_on || now < a.retry) continue;
        a.queued = true;
        gk_->key_standing(
            KeyItem{a.about, burst, a.world, a.channel, a.dst}, "machine",
            [this](const KeyItem& it) {
                std::lock_guard<std::mutex> g(mu_);
                auto x = answer_bursts_.find(it.burst);
                if (x == answer_bursts_.end()) return false;
                x->second.queued = false;
                if (emcon_ || x->second.asked || !auto_refusal(x->second.dst, x->second.world, "machine").empty())
                    return false;
                // The route function again, as it goes.
                if (!route_for(x->second.world, x->second.dst, x->second.channel).ok) return false;
                x->second.asked = true;
                return true;
            },
            [this](const KeyItem& it, const GaleKeyReply& rep) {
                if (rep.reached && (!rep.answered || rep.accepted)) return;  // its result file decides
                std::lock_guard<std::mutex> g(mu_);
                auto x = answer_bursts_.find(it.burst);
                if (x == answer_bursts_.end()) return;
                if (rep.answered) {
                    // Refused at the controller: no result file comes. Logged once, not tried again.
                    log(x->second.about, x->second.what + " (" + it.burst + ") not accepted by the controller: " +
                                             no_frequency(rep.reason));
                    store_.frame_ack(x->second.about, "refused",
                                     "not accepted by the controller: " + no_frequency(rep.reason));
                    answer_bursts_.erase(x);
                    modem_->drop_burst(it.burst);  // final: its file is done with
                    return;
                }
                x->second.asked = false;
                x->second.retry = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            });
    }
}

// Only an explicit refusal can be retried here. An unknown transmit result
// remains with the operator because the receipt might already have gone out.
bool Core::retry_auto_qsl_gate(const std::string& id, const std::string& why) {
    auto row = store_.key_row(id);
    if (!row || row->mode != "auto_qsl" || !store_.has_auto_qsl_intent(id, row->world)) return false;
    if (why.rfind("no standing grant for ", 0) != 0 &&
        why.find("EMCON") == std::string::npos && why.find("hourly cap") == std::string::npos)
        return false;
    const std::string reason = no_frequency(why);
    store_.schedule_retry(id, now_utc() + 30, reason);
    log(id, "automatic QSL waits to retry: " + reason);
    return true;
}

void Core::key_automatic() {
    if (!gk_) return;
    gk_->held();  // y dialogs past gale-key's 120 s are dropped here, even if never touched again
    if (emcon_) return;
    const std::vector<std::string> on = gk_->standing();
    key_answers(std::find(on.begin(), on.end(), "machine") != on.end());
    if (on.empty()) return;
    const auto now = std::chrono::steady_clock::now();
    for (auto& r : store_.written_automatic(16)) {
        if (std::find(on.begin(), on.end(), r.mode) == on.end() || key_queued_.count(r.id)) continue;
        if (auto t = key_retry_.find(r.id); t != key_retry_.end()) {
            if (now < t->second) continue;
            key_retry_.erase(t);
        }
        std::string why;
        if (!key_checks(r, &why)) {
            if (key_told_.insert(r.burst).second) log(r.id, "not handed to the controller: " + why);
            continue;
        }
        key_queued_.insert(r.id);
        gk_->key_standing(
            KeyItem{r.id, r.burst, r.world, r.channel, r.dst}, r.mode,
            [this, mode = r.mode](const KeyItem& it) {
                std::lock_guard<std::mutex> g(mu_);
                key_queued_.erase(it.msg_id);
                auto row = store_.key_row(it.msg_id);
                std::string why;
                // Still that mode's: an operator's requeue or release made it his own.
                if (!row || row->burst != it.burst || row->mode != mode || !key_checks(*row, &why)) return false;
                return store_.claim_key(it.msg_id, it.burst);
            },
            [this](const KeyItem& it, const GaleKeyReply& rep) {
                if (rep.reached && (!rep.answered || rep.accepted)) return;  // its result file decides
                std::lock_guard<std::mutex> g(mu_);
                if (rep.answered) {
                    // Refused at the controller: no result file comes, so the refusal decides.
                    auto row = store_.key_row(it.msg_id);
                    if (!row || row->state != "written" || row->burst != it.burst) return;
                    const std::string why = "not accepted by the controller: " +
                                            no_frequency(rep.reason.empty() ? "no reason given" : rep.reason);
                    if (!retry_auto_qsl_gate(it.msg_id, rep.reason)) {
                        store_.set_state(it.msg_id, "failed", why);
                        log(it.msg_id, it.burst + " " + why + "; failed (requeue to try again)");
                    }
                    modem_->drop_burst(it.burst);  // final: a requeue writes a new one
                    return;
                }
                store_.unclaim_key(it.msg_id, it.burst);
                key_retry_[it.msg_id] = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            });
    }
}

void Core::no_grant_for(const std::string& service, const std::string& why) {
    // station-controller.md, part 3: "With none granted, the message is
    // rejected: \"no standing grant for service S\"". Its gate is per service.
    if (!sis_link() || service.empty() || why.rfind("no standing grant for service " + service, 0) != 0) return;
    for (auto& mode : gk_->forget_service(service))
        log("", "standing " + mode + " OFF: the station controller holds no grant for service " + service +
                    " any more; the operator's y turns it on again");
}

void Core::handle_key_result(const std::string& burst, bool keyed, const std::string& why, const std::string& by) {
    std::lock_guard<std::mutex> g(mu_);
    auto id = store_.id_by_burst(burst);
    auto m = id ? store_.get(*id) : std::nullopt;
    // A result, keyed or refused, is final for this burst: the core's outbox
    // file (BURST.frame, or BURST.wav on link = burst) is removed, as nothing
    // else does. A requeue writes a new one. Only a burst the core knows of.
    struct Drop {
        ModemDriver* modem;
        std::string burst;
        bool known;
        ~Drop() {
            if (known) modem->drop_burst(burst);
        }
    } drop{modem_.get(), burst, m.has_value() || answer_bursts_.count(burst) > 0};
    // From the station controller a keyed result's why names the channel it keyed on.
    const bool sis = by != "gale-key";
    const std::string kd = "keyed by " + by + (sis && keyed && !why.empty() ? " on " + why : std::string());
    const std::string said = keyed ? kd : "not keyed by " + by + ": " + (why.empty() ? "no reason given" : why);
    // Every key the core is told of counts toward the hourly room (docs/api.md,
    // status `cap`, source `keyed`), whatever state its message is in now.
    if (keyed) {
        auto a = answer_bursts_.find(burst);
        store_.add_keyed(Store::Keyed{burst, m ? m->id : std::string(),
                                      m ? m->world : a != answer_bursts_.end() ? a->second.world : std::string(),
                                      now_utc()});
    }
    if (auto a = answer_bursts_.find(burst); a != answer_bursts_.end() && !m) {
        // An ACK or orderwire: its result is logged only.
        log(a->second.about, a->second.what + " (" + burst + ") " + said);
        store_.frame_ack(a->second.about, keyed ? "sent" : "refused", keyed ? std::string() : said);
        if (!keyed) no_grant_for(a->second.world, why);
        key_told_.erase(burst);
        answer_bursts_.erase(a);
        return;
    }
    if (!m) {
        log("", burst + " " + said + " (an ack, an orderwire or traffic no longer held)");
        return;
    }
    y_undo_.erase(m->id);  // its result is in: no y of it is answered n now
    // A message failed as "result unknown" is still this burst's, and its
    // result was never known: an answer that comes late for it decides it.
    const bool unknown = m->state == "failed" && m->last_error == kSisResultUnknown;
    if (m->state != "written" && !unknown) {
        log(m->id, burst + " " + said + " (it is " + m->state + " now, so nothing changes)");
        return;
    }
    if (unknown) store_.set_state(m->id, "written", "");
    if (!keyed) {
        // gale-key revokes grants itself (EMCON, the hourly cap). A burst keyed
        // under a grant it no longer holds comes back refused with its wording,
        // and that mode goes off here too, so the next bursts wait for the y.
        if (auto row = store_.key_row(m->id); row && !row->mode.empty() && gk_ &&
                                               why.rfind("no standing grant for " + row->mode, 0) == 0) {
            gk_->forget(row->mode);
            log("", "standing " + row->mode +
                        " OFF: gale-key holds no grant for it any more; the operator's y turns it on again");
        }
        no_grant_for(m->world, why);
        if (retry_auto_qsl_gate(m->id, why)) return;
        store_.set_state(m->id, "failed", "not keyed: " + (why.empty() ? by + " gave no reason" : why));
        log(m->id, burst + " " + said + "; failed (requeue to try again)");
        return;
    }
    const bool plain = m->link == "plain" || (!is_broadcast(m->dst) && store_.link_format(m->dst) == "plain");
    const bool cp_chat = plain && m->body.compare(0, 5, "chat|") == 0;
    const auto setup = service_setup(m->world);
    const bool awaits = setup && setup->circuit.frame_ack && !is_broadcast(m->dst) &&
                        cfg_.send_acks && (!plain || cp_chat);
    report_flash_wait(*m, now_utc());
    store_.mark_sent(m->id, awaits && cfg_.ack_timeout_s > 0 ? now_utc() + cfg_.ack_timeout_s : 0);
    // The Transport ack clock (QSL, resend) starts here, at the key's result.
    if (is_broadcast(m->dst)) log(m->id, burst + " " + kd + ": sent to all stations, no ack expected");
    else if (plain && !cp_chat) log(m->id, burst + " " + kd + ": sent as plain text; this link has no ack on the air");
    else log(m->id, burst + " " + kd + (awaits ? ": sent, waiting for ack" : ": sent"));
}

void Core::handle_key_unknown(const std::string& burst, const std::string& why) {
    std::lock_guard<std::mutex> g(mu_);
    auto id = store_.id_by_burst(burst);
    auto m = id ? store_.get(*id) : std::nullopt;
    const std::string said = "the station controller does not say whether it was keyed";
    if (auto a = answer_bursts_.find(burst); a != answer_bursts_.end() && !m) {
        // An ACK or orderwire: logged only, as its result would be.
        log(a->second.about, a->second.what + " (" + burst + "): " + said);
        store_.frame_ack(a->second.about, "failed", said);
        key_told_.erase(burst);
        answer_bursts_.erase(a);
        return;
    }
    if (!m) {
        log("", burst + ": " + said + " (an ack, an orderwire or traffic no longer held)");
        return;
    }
    if (m->state != "written") {
        log(m->id, burst + ": " + said + " (it is " + m->state + " now, so nothing changes)");
        return;
    }
    // Not "not keyed": it may be on the air already. The operator reads the
    // log (the controller's, and the far station's answer) before a requeue.
    store_.set_state(m->id, "failed", why);
    log(m->id, burst + ": " + said + "; failed: " + why);
}

// Every byte of a burst, as text that hides none: printable ASCII and line
// ends as they are; a backslash as \\; a tab as \t, a carriage return as \r;
// any other byte as \xNN. The bytes can be had back exactly from it.
std::string decode_text(const std::string& bytes) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(bytes.size() + bytes.size() / 8);
    for (unsigned char c : bytes) {
        if (c == '\\') out += "\\\\";
        else if (c == '\n') out += '\n';
        else if (c == '\t') out += "\\t";
        else if (c == '\r') out += "\\r";
        else if (c >= 0x20 && c < 0x7f) out += static_cast<char>(c);
        else {
            out += "\\x";
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

// A modem decode, into the inbox as it came: state "unverified", nothing
// checked, nothing acked, no byte left out. The core still reads the same
// bytes as usual (handle_rx), so a message found in them is its own row too.
void Core::decode_in(const ModemDecode& d) {
    if (d.bytes.empty()) return;
    // A capture's radio, when its sidecar names none: the scanner's, from the
    // controller's status (read before mu_).
    const std::string scanner = d.live || !d.radio.empty() ? std::string() : scanner_radio();
    std::lock_guard<std::mutex> g(mu_);
    const std::string sha = d.sha256.empty() ? sha256_hex(d.bytes) : d.sha256;
    const std::string id = "DEC-" + sha.substr(0, 12);
    // Received traffic takes the service of the channel it was heard on: the
    // plan's channel on the dial its capture's name carries. The messages the
    // same bytes hold (handle_rx, next) take it too.
    // A decode names its channel by its capture's dial: no plan channel on
    // that dial is no service. --rx-service is for links that name no channel.
    const std::string svc = heard_service(d);
    pending_service_[std::this_thread::get_id()] = svc;
    pending_sha_[std::this_thread::get_id()] = sha;
    rx_service_ = svc;  // the decode's own row
    rx_sha_ = sha;
    // How it was heard (docs/api.md, In box, "reception"). A capture's listing
    // says now; a live burst's report comes from the controller's status.
    Reception r;
    if (d.live) {
        r = reception_none(svc, kHeardWaiting);
    } else {
        r.report = "capture";
        r.service = svc;
        r.channel = label_only(d.label);
        r.radio = label_only(d.radio.empty() ? scanner : d.radio);
        r.waveform = label_only(d.waveform);
        r.mode = label_only(d.mode);
        if (d.interleave == "S" || d.interleave == "L") r.interleave = d.interleave;
        r.has_rate = d.has_rate;
        r.rate_bps = d.rate_bps;
        double rate = 0;
        std::string il;
        if (mode_rate(r.mode, &rate, &il)) {
            if (!r.has_rate) r.has_rate = true, r.rate_bps = rate;
            if (r.interleave.empty()) r.interleave = il;
        }
        r.has_quality = d.has_quality;
        r.quality_db = d.quality_db;
        r.start_utc = iso_utc_ms(d.start_unix);
        r.end_utc = iso_utc_ms(d.end_unix);
    }
    if (store_.exists(id)) {
        log(id, "the same modem decode came again (" + d.source + "), not stored twice");
        if (!d.live) put_reception(sha, r, "from the capture's listing (" + d.source + ")");
        return;
    }
    store_in(id, "", "", 'R', decode_text(d.bytes), "unverified",
             "UNVERIFIED modem decode: " + (d.waveform.empty() ? std::string("modem") : d.waveform) + ", " +
                 std::to_string(d.bytes.size()) + " bytes from " + d.source + ", sha256 " + sha +
                 "; not checked by the core, shown whole");
    if (d.live) {
        // Its block until the controller's status says: never logged as a report.
        store_.put_reception(Store::ReceptionRow{id, sha, r.report, reception_json(r), now_utc()});
    } else {
        put_reception(sha, r, "from the capture's listing (" + d.source + ")");
    }
}

std::string Core::scanner_radio() {
    if (!gk_) return "";
    std::vector<std::string> own;
    for (auto& r : gk_->controller_status().radios)
        if (r.no_cat && !r.transmit) own.push_back(r.radio);
    return own.size() == 1 ? own[0] : std::string();
}

void Core::tie_reception(const std::string& id) {
    if (rx_sha_.empty() || store_.reception(id)) return;
    Store::ReceptionRow t{id, rx_sha_, "", "", now_utc()};
    for (auto& r : store_.receptions_of(rx_sha_))
        if (!r.block.empty()) {
            t.report = r.report;
            t.block = r.block;
            if (r.msg_id.rfind("DEC-", 0) == 0) break;  // the burst's own row first
        }
    store_.put_reception(t);
}

void Core::put_reception(const std::string& sha256, const Reception& r, const std::string& how) {
    const std::string dec = "DEC-" + sha256.substr(0, 12);
    auto rows = store_.receptions_of(sha256);
    if (std::none_of(rows.begin(), rows.end(), [&](const Store::ReceptionRow& x) { return x.msg_id == dec; }) &&
        store_.exists(dec))
        rows.push_back(Store::ReceptionRow{dec, sha256, "", "", 0});
    bool had = false;  // the burst's row already has a report: this one goes in its events only
    for (auto& x : rows)
        if (x.msg_id == dec && (x.report == "controller" || x.report == "capture")) had = true;
    const std::string block = reception_json(r);
    for (auto& x : rows)
        if (x.report.empty() || x.report == "none") {
            x.report = r.report;
            x.block = block;
            x.at = now_utc();
            store_.put_reception(x);
        }
    std::string what = "report " + r.report;
    if (!r.why.empty()) what += " (" + r.why + ")";
    what += ": service " + (r.service.empty() ? std::string("not known") : r.service);
    what += ", channel " + (label_only(r.channel).empty() ? std::string("none named") : label_only(r.channel));
    if (!label_only(r.radio).empty()) what += ", radio " + label_only(r.radio);
    what += ", " + (r.waveform.empty() ? std::string("waveform not known") : label_only(r.waveform));
    if (!r.mode.empty()) what += " " + label_only(r.mode);
    if (r.has_rate) what += ", " + std::to_string(static_cast<long long>(r.rate_bps + 0.5)) + " bps";
    if (!r.interleave.empty()) what += ", interleave " + r.interleave;
    if (r.report != "none") {
        if (r.has_quality) {
            char q[32];
            std::snprintf(q, sizeof q, "%.1f", r.quality_db);
            what += ", quality " + std::string(q) + " dB";
        } else {
            what += std::string(", ") + kNoQuality;
        }
    }
    if (!r.start_utc.empty()) what += ", from " + r.start_utc + (r.end_utc.empty() ? "" : " to " + r.end_utc);
    log(dec, (had ? "reception: a second report of the same bytes, " : "reception, ") + how + ": " + what);
}

void Core::sis_in(const SisIndication& in) {
    // As GreybeardModem::handle_listing gives a capture's burst: the decode,
    // then its bytes. Its source is the live stream, not a capture's file, and
    // its service is the socket's (never a dial). The indication names no
    // channel, so it gives no label.
    ModemDecode d;
    d.bytes = in.data;
    d.source = "SIS sis-" + in.service + ".sock SAP " + std::to_string(in.sap);
    d.waveform = "110A";
    d.sha256 = sha256_hex(in.data);
    d.service = in.service;
    d.live = true;  // its reception report comes from the controller's status (GaleKey::set_sis_heard)
    guarded("decode", [&] { decode_in(d); });
    guarded("receive", [&] { handle_rx(d.bytes); });
}

void Core::handle_rx(const std::string& bytes) {
    raw_rx(bytes);
    std::lock_guard<std::mutex> g(mu_);
    if (!bytes.empty()) last_air_ = std::chrono::steady_clock::now();
    // These bytes' service: their decode's (given on this thread), else the link's.
    std::string svc = cfg_.rx_service;
    if (auto p = pending_service_.find(std::this_thread::get_id()); p != pending_service_.end()) {
        svc = p->second;
        pending_service_.erase(p);
    }
    std::string sha;  // the decode's, for the rows these bytes make (reception)
    if (auto p = pending_sha_.find(std::this_thread::get_id()); p != pending_sha_.end()) {
        sha = p->second;
        pending_sha_.erase(p);
    }
    // Bare text held from a capture of another service is taken as it stands
    // first, in its own service, before these bytes join it.
    if (!loose_.empty() && loose_service_ != svc) {
        rx_service_ = loose_service_;
        rx_sha_ = loose_sha_;
        cut_loose(true);
    }
    rx_service_ = loose_service_ = svc;
    rx_sha_ = loose_sha_ = sha;
    // A whole decode begins a new burst. An earlier incremental transfer
    // may have stopped mid-frame and must not consume any of this burst.
    if (!sha.empty())
        if (size_t n = parser_.cut_short())
            log("DEC-" + sha.substr(0, 12), "new burst: discarded " + std::to_string(n) +
                                                " incomplete bytes from the preceding transfer");
    auto frames = parser_.feed(bytes);
    // A decode's bytes (a sha256 came with them) are one whole burst: a frame
    // still short at its end never gets the rest, so it is dropped here and
    // the next decode starts clean. Bytes a link gives in pieces (no decode)
    // keep the frame waiting for its next piece.
    if (!sha.empty())
        if (size_t n = parser_.cut_short())
            log("DEC-" + sha.substr(0, 12), "the burst ended inside a PNA1 frame: its last " + std::to_string(n) +
                                                " bytes dropped, not carried into the next decode");
    for (const Frame& f : parser_.take_garbled()) {
        // The header checked, the body didn't: keep what came, ack nothing,
        // so the sender's ack timer sends it again.
        if (!is_own_address(f.dst) && !is_broadcast(f.dst)) continue;
        heard(f.src);
        if (store_.exists(f.id)) continue;
        const std::string gid = f.id + "-G" + std::to_string(now_utc());
        store_in(gid, f.src, f.dst, f.prec, f.body, "garbled",
                 "garbled copy of " + f.id + " from " + f.src + ": not acked, so it should come again; or ask for a repeat");
        store_.frame_ack(gid, "none", "heard garbled: not acked, so it should come again", true);
    }
    loose_in(parser_.take_loose());
    for (const Frame& f : frames) {
        // Any frame from a station puts it on frequency: open nets check it in,
        // and its unacked traffic goes again.
        if (f.type != FrameType::Ack) heard(f.src);
        const bool to_all = is_broadcast(f.dst);
        if (!to_all && !is_own_address(f.dst)) {
            if (f.type == FrameType::Msg && !store_.exists(f.id)) {
                store_in(f.id, f.src, f.dst, f.prec, f.body, "overheard",
                         std::string("overheard ") + prec_name(f.prec) + " from " + f.src + " for " + f.dst);
                store_.frame_ack(f.id, "none", "overheard: traffic for " + f.dst + " is acked by " + f.dst, true);
            } else
                log(f.id, "heard traffic for " + f.dst + ", not for us");
            continue;
        }
        if (to_all && f.type == FrameType::Ack) {
            log(f.id, "heard an ack to ALL from " + f.src + ", ignored");
            continue;
        }
        if (f.type == FrameType::Ack) {
            auto m = store_.get(f.id);
            if (m && m->direction == "out" && m->dst == f.src) {
                if (rx_service_.empty() || rx_service_ != m->world) {
                    log(f.id, "refused ACK match from " + f.src + ": inbound service " +
                                  (rx_service_.empty() ? "(unknown)" : rx_service_) + " differs from outbound service " +
                                  (m->world.empty() ? "(unknown)" : m->world));
                } else if (const auto setup = service_setup(rx_service_); setup && setup->circuit.frame_ack) {
                    heard(f.src);
                    if (m->state != "acked") {
                        store_.set_state(f.id, "acked");
                        log(f.id, "acked by " + f.src);
                    }
                }
            } else {
                log(f.id, "ack from " + f.src + " for a message we did not send");
            }
            continue;
        }
        if (store_.exists(f.id)) {
            log(f.id, to_all ? "heard the broadcast from " + f.src + " again"
                             : "duplicate from " + f.src + ", acking again");
        } else {
            Message m;
            m.id = f.id;
            m.direction = "in";
            m.src = f.src;
            m.dst = f.dst;
            m.prec = f.prec;
            m.body = f.body;
            m.state = "received";
            m.world = rx_service_;  // the service of the channel it was heard on
            m.created_at = m.updated_at = now_utc();
            store_.insert(m);
            tie_reception(f.id);
            log(f.id, std::string("received ") + prec_name(f.prec) + " from " + f.src +
                          (to_all ? " to all stations" : ""));
            read_codress(f.id, f.body);
            note_file(f.id, f.body);
            // Station keys that came over the air wait for the operator.
            station::SealedHead sh;
            if (f.body.find("PNA STATION CARD 1") != std::string::npos)
                log(f.id, "a station card came in: load it with cards import " + f.id);
            parts::Head ph;
            std::string pk, ptag;
            std::vector<int> pmissing;
            if (parts::head(f.body, ph))
                log(f.id, "part " + std::to_string(ph.n) + " of " + std::to_string(ph.of) + " of " +
                              (ph.kind == "TAPE" ? "a sealed key tape" : "a startup bundle") + " (" + ph.tag + ") from " +
                              f.src + " came in: parts_list shows what is still missing");
            else if (parts::read_request(f.body, pk, ptag, pmissing))
                log(f.id, f.src + " asks for " + std::to_string(pmissing.size()) + " missing part(s) of " + ptag +
                              ": send them again with parts_resend " + f.id);
            if (station::sealed_head(f.body, sh) && id_ && sh.to == id_->station)
                log(f.id, "a sealed key tape for " + sh.net + " from " + sh.from + " came in: open it with keys open " + f.id);
        }
        // A QSL receipt in a frame: its body is the chat line (Transport).
        receipt_in(f.id, f.body);
        // Nobody acks a broadcast: every station on the net would answer at once.
        const auto setup = service_setup(rx_service_);
        if (cfg_.send_acks && !to_all && (!setup || setup->circuit.frame_ack)) {
            Answer a;
            a.f.type = FrameType::Ack;
            a.f.id = f.id;
            a.world = rx_service_;
            a.f.src = f.dst;  // the address it was sent to: this station's in that service
            a.f.dst = f.src;
            a.f.prec = f.prec;
            acks_.push_back(a);
            // Its fate is kept beside the log (docs/api.md, qsl `frame_ack`).
            store_.frame_ack(f.id, "pending", "", true);
        } else {
            store_.frame_ack(f.id, "none", to_all ? "a broadcast: no station acks it" : "this station sends no ACKs",
                             true);
        }
    }
}

// ---- the operator's hand on the queue, EMCON and link formats ----

void Core::set_emcon(bool on) {
    {
        std::lock_guard<std::mutex> g(mu_);
        if (emcon_ == on) return;
        emcon_ = on;
        store_.set_flag("emcon", on);
        log("", on ? "EMCON on: nothing is sent, acks included, until it is turned off"
                   : "EMCON off: the queue goes out again");
    }
    // gale-key revokes every standing grant on EMCON, and a revoked grant
    // doesn't come back by itself: the core's modes go off with them.
    if (on && gk_ && !gk_->standing().empty()) gk_->revoke("all", "EMCON on");
}

bool Core::emcon() {
    std::lock_guard<std::mutex> g(mu_);
    return emcon_;
}

namespace {
bool refuse(std::string* error, const std::string& why) {
    if (error) *error = why;
    return false;
}
}  // namespace

// Caller holds mu_. A written message whose burst the station controller has
// been handed (key_asked) is the controller's until its result is in: a
// requeue now would hand the same message down twice.
// True, with *error set, when it is.
bool Core::handed_down(const Message& m, std::string* error) {
    if (m.state != "written") return false;
    auto r = store_.key_row(m.id);
    if (!r || !r->asked) return false;
    refuse(error, m.id + " has been handed to the station controller; wait for its result");
    return true;
}

bool Core::cancel(const std::string& id, std::string* error, const std::string& by) {
    std::lock_guard<std::mutex> g(mu_);
    auto m = store_.get(id);
    if (!m || m->direction != "out") return refuse(error, "no message " + id + " of ours");
    if (on_air_ && on_air_->id == id && on_air_->type == FrameType::Msg)
        return refuse(error, id + " is on the air now; cancel it when the send ends");
    if (m->state != "queued" && m->state != "held" && m->state != "sent" && m->state != "unacked" &&
        m->state != "failed" && m->state != "written")
        return refuse(error, id + " is " + m->state +
                                 "; only queued, held, written, sent, unacked or failed traffic can be cancelled");
    // A handed-down message can be cancelled, but the cancel cannot stop a key already under way.
    std::string handed;
    const bool was_handed = handed_down(*m, &handed);
    store_.set_state(id, "cancelled", "cancelled by " + by);
    y_undo_.erase(id);
    log(id, "cancelled by " + by + " (was " + m->state + ")" +
                (was_handed ? "; it had been handed to the station controller, whose key may still be under way: "
                              "check the log before requeueing it"
                            : std::string()));
    return true;
}

bool Core::hold(const std::string& id, std::string* error) {
    std::lock_guard<std::mutex> g(mu_);
    auto m = store_.get(id);
    if (!m || m->direction != "out") return refuse(error, "no message " + id + " of ours");
    if (m->state != "queued") return refuse(error, id + " is " + m->state + "; only queued traffic can be held");
    store_.set_state(id, "held", "held by the operator");
    y_undo_.erase(id);
    log(id, "held by the operator");
    return true;
}

void Core::put_part_ask(const Store::PartAsk& a) {
    std::lock_guard<std::mutex> g(mu_);
    store_.put_part_ask(a);
}

void Core::set_part_ask(const std::string& request_id, int part, const std::string& state, const std::string& sent_id,
                        int64_t at) {
    std::lock_guard<std::mutex> g(mu_);
    store_.set_part_ask(request_id, part, state, sent_id, at);
}

std::vector<Store::PartAsk> Core::part_asks() {
    std::lock_guard<std::mutex> g(mu_);
    return store_.part_asks();
}

std::vector<Store::Keyed> Core::keyed_last_hour() {
    std::lock_guard<std::mutex> g(mu_);
    return store_.keyed_since(now_utc() - 3600);
}

// Caller holds mu_.
void Core::release_due_parts() {
    const int64_t now = now_utc();
    std::set<std::string> done;
    for (auto& a : store_.part_asks("held")) {
        if (a.state != "held" || a.at > now) continue;
        if (!done.count(a.sent_id)) {
            auto m = store_.get(a.sent_id);
            if (m && m->state == "held") {
                store_.set_state(a.sent_id, "queued");
                log(a.sent_id, "resent part " + std::to_string(a.part) + " of " + a.tag + " released for the net slot");
            }
            done.insert(a.sent_id);
        }
        store_.set_part_ask(a.request_id, a.part, "sent", a.sent_id, a.at);
    }
}

bool Core::release(const std::string& id, std::string* error) {
    std::lock_guard<std::mutex> g(mu_);
    auto m = store_.get(id);
    if (!m || m->direction != "out") return refuse(error, "no message " + id + " of ours");
    if (m->state != "held") return refuse(error, id + " is " + m->state + ", not held");
    const auto setup = service_setup(m->world);
    if (m->prec == 'Z' && setup && !setup->flash_allowed)
        return refuse(error, "FLASH is disabled for service " + m->world);
    // The route function, with the message's own service and channel.
    if (Route rt = route_for(m->world.empty() ? std::string("(none)") : m->world, m->dst, m->channel); !rt.ok)
        return refuse(error, rt.refusal);
    store_.set_state(id, "queued");
    // The operator's own from here: no standing grant keys it, only a y.
    store_.set_key_mode(id, "");
    // Its y answered n puts it back on hold.
    y_undo_[id] = YUndo{};
    y_undo_[id].held = true;
    log(id, "released to the queue");
    return true;
}

namespace {
std::string up_call(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    while (!s.empty() && (s.back() == '/' || s.back() == ',')) s.pop_back();
    if (s.size() > 3 && s.compare(s.size() - 3, 3, "-CM") == 0) s.resize(s.size() - 3);
    return s;
}
// A station serial as a number: "0007" and "7" are one serial; none is 0.
long serial_number(const std::string& s) {
    if (s.empty()) return 0;
    for (char c : s)
        if (c < '0' || c > '9') return -1;
    return s.size() > 9 ? -1 : std::stol(s);
}
std::string utc_text(int64_t t) {
    std::time_t tt = static_cast<std::time_t>(t);
    std::tm tm{};
    gmtime_r(&tt, &tm);
    char b[32];
    std::strftime(b, sizeof b, "%Y-%m-%d %H:%MZ", &tm);
    return b;
}
}  // namespace

bool Core::requeue(const std::string& id, std::string* error) {
    std::lock_guard<std::mutex> g(mu_);
    auto m = store_.get(id);
    if (!m || m->direction != "out") return refuse(error, "no message " + id + " of ours");
    // Delivered end to end (Transport): nothing is owed, so it never goes again.
    const auto setup = service_setup(m->world);
    if (auto r = store_.out_receipt(id); r && setup && setup->delivery_close != DeliveryClose::FrameAck)
        return refuse(error, "receipted by " + r->by + " at " + utc_text(r->at) + ": it was delivered");
    // A successful transmit result alone does not confirm a QSL-only hop.
    // Permit explicit operator retry on that same ID so the receiver can deduplicate.
    const bool awaiting_qsl = m->state == "sent" && setup && setup->circuit.qsl &&
                              !setup->circuit.frame_ack && setup->delivery_close == DeliveryClose::Qsl &&
                              store_.is_open_relay_copy(id, m->world);
    if (!awaiting_qsl && m->state != "failed" && m->state != "unacked" && m->state != "cancelled" && m->state != "held" &&
        m->state != "expired" && m->state != "written")
        return refuse(error, id + " is " + m->state +
                                 "; only failed, unacked, cancelled, expired, written or held traffic can be requeued");
    if (handed_down(*m, error)) return false;
    // The route function, with the message's own service and channel.
    if (Route rt = route_for(m->world.empty() ? std::string("(none)") : m->world, m->dst, m->channel); !rt.ok)
        return refuse(error, rt.refusal);
    overdue_.erase(id);
    if (m->state == "expired") no_expire_.insert(id);
    store_.requeue(id, awaiting_qsl);
    // The operator's own from here: no standing grant keys it, only a y.
    store_.set_key_mode(id, "");
    key_retry_.erase(id);
    // Taken from held: its y answered n puts it back on hold.
    y_undo_.erase(id);
    if (m->state == "held") y_undo_[id].held = true;
    log(id, "put back in the queue by the operator (was " + m->state + ")");
    return true;
}

bool Core::set_link_format(const std::string& station, const std::string& format, std::string* error) {
    if (!valid_station(station) || is_broadcast(station)) return refuse(error, "give one station, not ALL");
    if (!valid_link_format(format)) return refuse(error, "link format must be pna1 or plain");
    std::lock_guard<std::mutex> g(mu_);
    store_.set_link_format(station, format);
    log("", station + (format == "plain" ? " is reached as plain text (an MSC CP station)" : " is reached with PNA1 frames"));
    return true;
}

std::string Core::link_format(const std::string& station) {
    std::lock_guard<std::mutex> g(mu_);
    return store_.link_format(station);
}

std::vector<std::pair<std::string, std::string>> Core::link_formats() {
    std::lock_guard<std::mutex> g(mu_);
    return store_.link_formats();
}

// ---- receiving: what helps the far station and the operator ----

void Core::heard(const std::string& who) {
    std::string src = who;
    if (src.size() > 3 && src.compare(src.size() - 3, 3, "-CM") == 0) src.resize(src.size() - 3);
    if (src.empty() || src == cfg_.station || is_broadcast(src)) return;
    // Audit C: a net takes only stations heard on its own channel (the one
    // the radio was last set to through the tuner calls), and never a station
    // of another service than the net's. The station's service: its book
    // entry's, else what its calls are known by, else where it was heard.
    if (ops_) {
        const std::string ch = tuner_ ? tuner_->current_channel() : std::string();
        std::string svc = call_service(src);
        if (svc.empty()) svc = rx_service_;
        ops_->heard(src, ch, svc);
        // Ask 30: with book-auto-add-heard on, a station heard that the book
        // doesn't know goes in it, in the service of the channel it was heard on.
        if (settings::value("book-auto-add-heard") == "yes" && !ops_->book_find(src) && !rx_service_.empty()) {
            BookEntry e;
            e.name = src;
            e.kind = "station";
            e.call = src;
            e.source = "heard";
            e.world = rx_service_;
            std::string err;
            if (ops_->book_put(e, &err)) log("", "heard " + src + ": added to the book");
        }
    }
    // Traffic that went unanswered goes again now the station is on frequency.
    auto un = store_.out_to(src, "unacked");
    if (un.empty()) return;
    // Each goes again on its own route: a station now known to be of another
    // service is a crossing, refused, never sent again.
    size_t again = 0;
    for (auto& m : un) {
        if (waits_for_y(m.id)) continue;  // the operator's requeue sends it, never the core by itself
        const auto setup = service_setup(m.world);
        if (setup && setup->delivery_close != DeliveryClose::FrameAck && store_.out_receipt(m.id)) continue;
        Route rt = route_for(m.world.empty() ? std::string("(none)") : m.world, m.dst, m.channel);
        if (!rt.ok && !rt.no_table) {
            store_.set_state(m.id, "failed", rt.refusal);
            log(m.id, "not sent again: " + rt.refusal);
            continue;
        }
        store_.requeue(m.id, false);
        ++again;
    }
    if (!again) return;
    log("", "heard " + src + ": sending its " + std::to_string(again) + " unacked message(s) again");
}

bool Core::waits_for_y(const std::string& id) {
    if (!gk_) return false;
    auto r = store_.key_row(id);
    return r && r->mode.empty();
}

void Core::no_ack(const Message& m, const std::string& why) {
    if (waits_for_y(m.id)) {
        // Written again it would only wait for a y nobody was asked for, and
        // show as written though it went (ROADMAP Later 7). It was sent and no
        // ack came: that is unacked, and the operator's requeue sends it again.
        store_.set_state(m.id, "unacked", why);
        log(m.id, why + ", after " + std::to_string(m.sends) +
                      " send(s): unacked. The station controller keys it only on your y, so it is not written again "
                      "by itself: requeue it to send it again");
        return;
    }
    if (m.sends <= cfg_.ack_retries) {
        store_.requeue(m.id, true);
        log(m.id, why + ", sending again (" + std::to_string(m.sends + 1) + " of " +
                      std::to_string(cfg_.ack_retries + 1) + ")");
    } else {
        store_.set_state(m.id, "unacked", why);
        log(m.id, why + ", after " + std::to_string(m.sends) + " sends: unacked. It goes again when " + m.dst +
                      " is heard, or requeue it");
    }
}

bool Core::for_us(const std::string& call) const {
    return call == cfg_.station || (call.size() > cfg_.station.size() && call.compare(0, cfg_.station.size(), cfg_.station) == 0 &&
                                    call[cfg_.station.size()] == '-');
}

void Core::store_in(const std::string& id, const std::string& src, const std::string& dst, char prec,
                    const std::string& body, const std::string& state, const std::string& what) {
    Message m;
    m.id = id;
    m.direction = "in";
    m.src = src.empty() ? "UNKNOWN" : src;
    m.dst = dst.empty() ? "UNKNOWN" : dst;
    m.prec = valid_prec(prec) ? prec : 'R';
    m.body = body;
    m.state = state;
    m.world = rx_service_;  // the service of the channel it was heard on ("" not known)
    m.created_at = m.updated_at = now_utc();
    store_.insert(m);
    tie_reception(id);
    log(id, what);
    if (state == "received") note_file(id, body);
}

namespace {
const char* const kStarts[] = {"chat|", "nack|", "ack|", "canx|", "ZCZC"};

std::string crc_id(const std::string& prefix, const std::string& text) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%08X", crc32(text.data(), text.size()));
    return prefix + buf;
}

std::string first_word(const std::string& s) {
    std::istringstream in(s);
    std::string w;
    in >> w;
    return w;
}
}  // namespace

void Core::loose_in(const std::string& bytes) {
    if (bytes.empty()) return;
    loose_ += bytes;
    last_loose_ = std::chrono::steady_clock::now();
    if (loose_.size() > 2 * kMaxBody) loose_.erase(0, loose_.size() - 2 * kMaxBody);
    cut_loose(false);
}

// Cuts bare text into messages, as an MSC CP station sends them: ACP 127
// traffic from ZCZC to NNNN (several may come in one burst), CP chat from
// "chat|" to its "K DD-HHMMZ", CP's "ack|ID" answers, and older MARS chat
// lines. Anything else is noise between them.
void Core::cut_loose(bool flush) {
    static const std::regex cp_end(R"((K|AR) \d\d-\d{4}Z)");
    for (;;) {
        size_t best = std::string::npos;
        int which = -1;
        for (int i = 0; i < 5; ++i) {
            size_t p = loose_.find(kStarts[i]);
            if (p < best) best = p, which = i;
        }
        if (which == 4 && best > 0 && loose_[best - 1] == 'V') --best;
        // Whole lines before the first start: older MARS chat lines are chat.
        std::string head = loose_.substr(0, best == std::string::npos ? loose_.size() : best);
        size_t used = 0;
        for (size_t nl; (nl = head.find('\n', used)) != std::string::npos; used = nl + 1) {
            std::string line = head.substr(used, nl - used);
            acp201::Chat c;
            if (acp201::parse(line, c, nullptr)) plain_chat(line);
        }
        if (best == std::string::npos) {
            if (flush) {
                acp201::Chat c;
                if (acp201::parse(head.substr(used), c, nullptr)) plain_chat(head.substr(used));
                loose_.clear();
            } else {
                loose_.erase(0, used);
            }
            return;
        }
        loose_.erase(0, best);
        size_t end = std::string::npos;
        if (which == 0) {
            std::smatch mm;
            if (std::regex_search(loose_, mm, cp_end)) end = static_cast<size_t>(mm.position(0) + mm.length(0));
        } else if (which <= 3) {
            end = loose_.find_first_of("\r\n");
        } else {
            size_t n = loose_.find("NNNN");
            if (n != std::string::npos) end = n + 4;
        }
        // Another start before this one's end: this one was cut off.
        size_t next = std::string::npos;
        for (auto* m : kStarts) {
            size_t p = loose_.find(m, 6);
            if (p != std::string::npos && std::string(m) == "ZCZC" && loose_[p - 1] == 'V') --p;
            if (p < next && p > 0) next = p;
        }
        if (next != std::string::npos && (end == std::string::npos || next < end)) {
            plain_unit(loose_.substr(0, next), false);
            loose_.erase(0, next);
            continue;
        }
        if (end == std::string::npos) {
            if (!flush) return;
            plain_unit(loose_, which >= 1 && which <= 3);
            loose_.clear();
            return;
        }
        plain_unit(loose_.substr(0, end), true);
        loose_.erase(0, end);
    }
}


// Caller holds mu_. A QSL receipt received for this station, framed or plain:
// matched to the message of ours it answers (docs/api.md, "A receipt back").
// The receipt is Transport; nothing here touches the frame ACK's state.
void Core::receipt_in(const std::string& rid, const std::string& text) {
    acp201::Chat c;
    if (!acp201::parse(text, c, nullptr) || c.kind != acp201::Kind::Receipt) return;
    const auto setup = service_setup(rx_service_);
    if (!setup || !setup->circuit.qsl) return;
    const std::string from = up_call(first_word(c.from));
    if (auto done = store_.receipt_for(rid)) {
        auto m = store_.get(done->out_id);
        if (m && !rx_service_.empty() && rx_service_ == m->world) {
            log(rid, "the receipt from " + from + " heard again: it is " + done->out_id + "'s already");
            return;
        }
    }
    std::set<std::string> by;
    for (auto& b : c.receipt_by) by.insert(up_call(b));
    const std::string of = up_call(c.receipt_of);
    const long serial = serial_number(c.receipt_serial);
    const std::string what = "QSL _" + std::string(1, c.prec) + "_" + c.receipt_of + " #" + c.receipt_serial + " " +
                             c.receipt_time + " from " + from;
    // The station it went to sent it, and names itself as a receiving station.
    std::optional<Message> hit, taken;
    // Each candidate that didn't match, with the condition it failed: said in
    // the log when nothing matches, so a miss names its cause.
    std::vector<std::string> misses;
    auto miss = [&](const Message& m, const std::string& why) { misses.push_back(m.id + ": " + why); };
    const auto candidates = store_.out_for(from);
    for (const Message& m : candidates) {
        const std::string to = up_call(first_word(m.dst));
        if (from != to) {
            miss(m, "sent to " + to + ", not to " + from);
            continue;
        }
        if (!by.count(to)) {
            miss(m, "the receipt's receiving stations don't name " + to);
            continue;
        }
        received::Message rm;
        if (!received::parse(m.body, rm, nullptr)) {
            miss(m, "its body is not ACP 127");
            continue;
        }
        if (rm.time_filed != c.receipt_time) {
            miss(m, "time filed " + (rm.time_filed.empty() ? std::string("(none)") : rm.time_filed) + ", not " +
                        c.receipt_time);
            continue;
        }
        if (serial < 0 || serial_number(rm.serial) != serial) {
            miss(m, "serial " + (rm.serial.empty() ? std::string("(none)") : rm.serial) + ", not " + c.receipt_serial);
            continue;
        }
        // Its originator is the address the message went out under.
        const std::string de = up_call(first_word(rm.originator));
        if (of != de && of != up_call(m.src) && of != up_call(cfg_.station)) {
            miss(m, "went out under " + de + " (from " + m.src + "), not " + of);
            continue;
        }
        if (rx_service_.empty() || rx_service_ != m.world) {
            log(rid, "refused receipt match for " + m.id + ": inbound service " +
                         (rx_service_.empty() ? "(unknown)" : rx_service_) + " differs from outbound service " +
                         (m.world.empty() ? "(unknown)" : m.world));
            continue;
        }
        // Newest first (list's order): the newest not yet receipted takes it.
        if (store_.out_receipt(m.id)) {
            if (!taken) taken = m;
            continue;
        }
        hit = m;
        break;
    }
    if (!hit) {
        if (taken) {
            auto r = store_.out_receipt(taken->id);
            log(rid, "a second receipt for " + taken->id + " (" + what + "): it was receipted by " + r->by + " at " +
                         utc_text(r->at) + " (" + r->receipt_id + "); nothing changes");
            log(taken->id, "another receipt from " + from + " (" + rid + "): receipted already, nothing changes");
        } else {
            std::string why;
            if (candidates.empty()) why = "; no message of ours went to " + from;
            for (size_t i = 0; i < misses.size() && i < 8; ++i) why += (i ? "; " : "; not ") + misses[i];
            if (misses.size() > 8) why += "; and " + std::to_string(misses.size() - 8) + " more";
            log(rid, "a receipt for no message of ours (" + what + "): nothing changes" + why);
        }
        return;
    }
    const int64_t at = now_utc();
    if (!store_.add_out_receipt({hit->id, rid, from, at})) return;
    const bool closes = setup->delivery_close != DeliveryClose::FrameAck;
    const bool dropped = closes && store_.stop_resend(hit->id);
    log(hit->id, "receipted by " + from + " at " + utc_text(at) + (closes ? ": resends stopped" : ": link ACK still required") +
                     (dropped ? " (the resend the ack timer queued is dropped)" : "") + "; receipt " + rid);
    log(rid, "the receipt for " + hit->id + ", our message to " + hit->dst);
}

void Core::plain_chat(const std::string& text) {
    acp201::Chat c;
    if (!acp201::parse(text, c, nullptr)) return;
    std::string dst = first_word(c.to);
    // Ours: to this station's call, or (a receipt to the originator) to an
    // address of ours in a service, -CM taken off.
    const bool mine = for_us(dst) || is_own_address(up_call(dst)) || is_broadcast(dst) || dst.compare(0, 4, "ALL-") == 0;
    std::string id = c.cp_id.empty() ? crc_id("CHAT-", text) : "CHAT-" + c.cp_id;
    if (store_.exists(id)) {
        log(id, "heard the chat from " + c.from + " again");
    } else {
        store_in(id, c.from, dst, 'R', text, mine ? "received" : "overheard",
                 std::string(mine ? "received chat from " : "overheard chat from ") + c.from +
                     (mine ? "" : " for " + dst) + (c.cp_id.empty() ? "" : " (CP chat form)"));
    }
    if (mine && store_.get(id) && store_.get(id)->state == "received") receipt_in(id, text);
    heard(c.from);
    // CP answers chat to its own call, never to ALL, and answers a repeat again.
    if (!c.cp_id.empty() && dst == cfg_.station && cfg_.send_acks) {
        Answer a;
        a.f.type = FrameType::Ack;
        a.f.id = id;
        a.world = rx_service_;
        a.f.src = cfg_.station;
        a.f.dst = c.from;
        a.f.prec = 'P';
        a.raw = acp201::build_cp_reply({acp201::CpReply::Kind::Ack, c.cp_id, ""});
        acks_.push_back(a);
    }
}

void Core::plain_unit(const std::string& raw, bool complete) {
    std::string u = printable(raw);
    size_t a = u.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return;
    u.erase(0, a);

    if (u.compare(0, 4, "ack|") == 0 || u.compare(0, 5, "nack|") == 0 || u.compare(0, 5, "canx|") == 0) {
        acp201::CpReply r;
        if (!acp201::parse_cp_reply(u.substr(0, u.find_first_of("\r\n")), r)) return;
        auto m = store_.out_with_prefix("chat|" + r.id + "|");
        const char* what = r.kind == acp201::CpReply::Kind::Ack ? "ack" : r.kind == acp201::CpReply::Kind::Nack ? "nack" : "canx";
        if (!m) {
            log("", std::string("heard ") + what + " for chat " + r.id + ", which we did not send");
            return;
        }
        heard(m->dst);
        if (r.kind == acp201::CpReply::Kind::Ack) {
            if (m->state != "acked") {
                store_.set_state(m->id, "acked");
                log(m->id, "acked by " + m->dst + (r.from.empty() ? "" : " via " + r.from));
            }
        } else if (r.kind == acp201::CpReply::Kind::Nack) {
            if (m->state == "sent") no_ack(*m, m->dst + " answered nack: its copy came garbled");
            else log(m->id, m->dst + " answered nack");
        } else {
            log(m->id, m->dst + " sent canx for this chat");
        }
        return;
    }

    if (u.compare(0, 5, "chat|") == 0) {
        acp201::Chat c;
        if (complete && acp201::parse(u, c, nullptr)) {
            plain_chat(u);
            return;
        }
        // A chat cut short: keep it, and answer nack if it was for us.
        size_t bar = u.find('|', 5);
        std::string cp_id = bar == std::string::npos ? "" : u.substr(5, bar - 5);
        size_t de = u.find(" DE ");
        std::string dst = bar != std::string::npos && de != std::string::npos && de > bar ? first_word(u.substr(bar + 1, de - bar - 1)) : "";
        std::string src = de != std::string::npos ? first_word(u.substr(de + 4)) : "";
        store_in(crc_id("CHAT-G", u), src, dst, 'R', u, "garbled",
                 "garbled chat" + (src.empty() ? std::string() : " from " + src) + ": ask for a repeat");
        if (!cp_id.empty() && dst == cfg_.station && !src.empty() && cfg_.send_acks) {
            Answer n;
            n.f.type = FrameType::Ack;
            n.f.id = "CHAT-" + cp_id;
            n.world = rx_service_;
            n.f.src = cfg_.station;
            n.f.dst = src;
            n.f.prec = 'P';
            n.raw = acp201::build_cp_reply({acp201::CpReply::Kind::Nack, cp_id, ""});
            acks_.push_back(n);
        }
        return;
    }

    // ACP 127 traffic, ZCZC to NNNN.
    received::Message rm;
    std::string err;
    const bool ok = complete && received::parse(u, rm, &err);
    std::string src = rm.originator;
    std::string id = crc_id("PLAIN-", u);
    if (store_.exists(id)) {
        log(id, "heard the plain traffic from " + (src.empty() ? std::string("UNKNOWN") : src) + " again");
        return;
    }
    if (!ok) {
        store_in(id, src, "", 'R', u, "garbled",
                 "garbled plain traffic" + (src.empty() ? std::string() : " from " + src) + " (" +
                     (complete ? err : "it stopped before NNNN") + "): ask for a repeat");
        return;
    }
    // Ours when any address on it names this station.
    auto names_us = [&](const std::string& s) {
        std::istringstream in(s);
        for (std::string w; in >> w;) {
            while (!w.empty() && (w.back() == '/' || w.back() == ',' || w.back() == '.')) w.pop_back();
            if (for_us(w)) return true;
        }
        return false;
    };
    bool mine = false;
    std::string dst;
    for (auto& r : rm.routing) mine = mine || names_us(r);
    for (auto* list : {&rm.to, &rm.info, &rm.xmt})
        for (auto& ad : *list) {
            if (dst.empty()) dst = first_word(ad.plain.empty() ? ad.ri : ad.plain);
            mine = mine || names_us(ad.ri) || names_us(ad.plain);
        }
    if (mine) dst = cfg_.station;
    char prec = rm.prec ? rm.prec : 'R';
    store_in(id, src, dst, prec, u, mine ? "received" : "overheard",
             std::string(mine ? "received " : "overheard ") + prec_name(prec) + " plain traffic from " +
                 (src.empty() ? std::string("UNKNOWN") : src));
    if (mine) read_codress(id, u);
    if (!src.empty()) heard(src);
}

// ---- ACP 127 handling: orderwire, handling times, expiry, raw receive log, files ----

bool Core::orderwire(const std::string& to, const std::string& text, std::string* error) {
    std::string dst = to.empty() ? std::string(kBroadcast) : to;
    if (!is_broadcast(dst) && !valid_station(dst)) return refuse(error, "station must be 1-16 characters of A-Z, 0-9 or '-'");
    if (text.empty()) return refuse(error, "orderwire is empty");
    if (text.size() > 512) return refuse(error, "orderwire is longer than 512 characters; send a message instead");
    for (char c : text)
        if (c == '\r' || c == '\n' || static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7E)
            return refuse(error, "orderwire is one line of printable text");
    std::lock_guard<std::mutex> g(mu_);
    Answer a;
    a.f.type = FrameType::Ack;
    a.f.id = "OW-" + std::to_string(++orderwire_seq_);
    a.f.src = cfg_.station;
    a.f.dst = dst;
    a.f.prec = 'Z';
    a.raw = text;
    a.orderwire = true;
    acks_.push_back(a);
    log("", "orderwire to " + dst + " queued" + (emcon_ ? " (EMCON is on: it waits)" : ""));
    return true;
}

// Caller holds mu_.
void Core::age_queue() {
    int64_t now = now_utc();
    for (auto& m : store_.unfinished(1000)) {
        int64_t age = now - m.created_at;
        if (cfg_.expire_h > 0 && age >= int64_t(cfg_.expire_h) * 3600 && !no_expire_.count(m.id)) {
            std::string was = m.state;
            store_.set_state(m.id, "expired", "not through " + std::to_string(cfg_.expire_h) + " h after it was filed");
            overdue_.erase(m.id);
            log(m.id, "expired: still " + was + " " + std::to_string(cfg_.expire_h) +
                          " h after it was filed; requeue to send it again");
            continue;
        }
        int r = prec_rank(m.prec);
        int lim = (r >= 0 && r < 4) ? cfg_.handling_min[r] : 0;
        if (lim > 0 && age >= int64_t(lim) * 60 && overdue_.insert(m.id).second)
            log(m.id, std::string("past the handling time for ") + prec_name(m.prec) + " (" + std::to_string(lim) +
                          " min) and still " + m.state);
    }
}

std::vector<std::string> Core::overdue() {
    std::lock_guard<std::mutex> g(mu_);
    std::vector<std::string> out;
    for (auto& m : store_.unfinished(1000))
        if (overdue_.count(m.id)) out.push_back(m.id);
    return out;
}

namespace {
std::string utc_stamp(bool day_only) {
    std::time_t t = std::time(nullptr);
    std::tm u{};
    gmtime_r(&t, &u);
    char buf[32];
    std::strftime(buf, sizeof buf, day_only ? "%Y-%m-%d" : "%Y-%m-%dT%H:%M:%SZ", &u);
    return buf;
}
}  // namespace

void Core::raw_rx(const std::string& bytes) {
    if (cfg_.raw_rx_dir.empty() || bytes.empty()) return;
    std::lock_guard<std::mutex> g(raw_mu_);
    std::error_code ec;
    std::filesystem::create_directories(cfg_.raw_rx_dir, ec);
    std::ofstream f(cfg_.raw_rx_dir + "/" + utc_stamp(true) + ".log", std::ios::app | std::ios::binary);
    if (!f) return;
    f << "== " << utc_stamp(false) << " " << bytes.size() << " bytes\n" << bytes << "\n";
}

std::string Core::raw_rx_tail(size_t max) {
    if (cfg_.raw_rx_dir.empty()) return "";
    std::lock_guard<std::mutex> g(raw_mu_);
    std::ifstream f(cfg_.raw_rx_dir + "/" + utc_stamp(true) + ".log", std::ios::binary);
    if (!f) return "";
    std::string all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (all.size() > max) all.erase(0, all.size() - max);
    for (auto& c : all)
        if (c != '\n' && (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7E)) c = '.';
    return all;
}

// Caller holds mu_.
void Core::note_file(const std::string& id, const std::string& body) {
    bool present = false;
    filemsg::File file;
    std::string err;
    if (filemsg::find(body, &present, file, &err))
        log(id, "a file came in: " + file.name + ", " + std::to_string(file.data.size()) + " bytes, CRC good");
    else if (present)
        log(id, "a file came in but can't be read: " + err);
}

}  // namespace pna
