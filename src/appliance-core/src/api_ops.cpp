#include "api_ops.h"

#include "acp126.h"
#include "core.h"
#include "frame.h"
#include "gale_key.h"
#include "json.h"
#include "ops.h"
#include "channels.h"
#include "compose.h"
#include "mars_import.h"
#include "services.h"
#include "table.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <set>

namespace pna {

namespace {

std::string err_reply(const std::string& why) {
    JsonWriter w;
    w.begin_object().field("ok", false).field("error", why).end_object();
    return w.str();
}

std::string ok_reply() {
    JsonWriter w;
    w.begin_object().field("ok", true).end_object();
    return w.str();
}

bool truthy(const std::string& s) { return s == "true" || s == "1" || s == "Y" || s == "y" || s == "yes"; }

std::vector<std::string> list_of(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s + sep) {
        if (c == sep) {
            if (!book_key(cur).empty()) out.push_back(book_key(cur));
            cur.clear();
        } else {
            cur += c;
        }
    }
    return out;
}

void strings(JsonWriter& w, const std::string& key, const std::vector<std::string>& v) {
    w.begin_array(key);
    for (auto& s : v) w.field("", s);
    w.end_array();
}

void write_entry(JsonWriter& w, const BookEntry& e) {
    w.begin_object().field("name", e.name).field("kind", e.kind).field("call", e.call).field("ri", e.ri)
        .field("ale", e.ale);
    strings(w, "members", e.members);
    // The entry's service (docs/api.md, Services); `world` carries the same
    // value for one release.
    w.field("note", e.note).field("source", e.source).field("service", e.world).field("world", e.world).end_object();
}

// A net's or schedule's service: its channel's, null with none (docs/api.md, Nets).
thread_local Ops* g_svc_ops = nullptr;  // the ops of the call being answered
void svc_of_channel(JsonWriter& w, const std::string& channel) {
    auto c = g_svc_ops && !channel.empty() ? g_svc_ops->channels().get(channel) : std::nullopt;
    if (c && !c->world.empty()) w.field("service", c->world).field("world", c->world);
    else w.field_null("service").field_null("world");
}

void write_net(JsonWriter& w, const Net& n, bool with_checkins) {
    w.begin_object()
        .field("id", n.id)
        .field("name", n.name)
        .field("ncs", n.ncs)
        .field("exercise", n.exercise)
        .field("open", n.closed_at == 0)
        .field("opened_at", static_cast<long long>(n.opened_at))
        .field("closed_at", static_cast<long long>(n.closed_at))
        .field("checked_in", static_cast<int>(n.checkins.size()))
        .field("channel", n.channel)
        .field("sitting_end", static_cast<long long>(n.sitting_end));
    svc_of_channel(w, n.channel);
    strings(w, "roster", n.roster);
    strings(w, "missing", n.missing());
    if (with_checkins) {
        w.field("note", n.note).begin_array("checkins");
        for (auto& c : n.checkins)
            w.begin_object()
                .field("station", c.station)
                .field("at", static_cast<long long>(c.at))
                .field("out_at", static_cast<long long>(c.out_at))
                .field("via", c.via)
                .field("traffic", c.traffic)
                .field("remark", c.remark)
                .field("in_roster", c.in_roster)
                .end_object();
        w.end_array();
    }
    w.end_object();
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

std::string hhmm(int m) {
    char b[24];
    std::snprintf(b, sizeof b, "%02d%02d", m / 60, m % 60);
    return b;
}

void write_sched(JsonWriter& w, const NetSchedule& s, const std::optional<NetSitting>& st) {
    w.begin_object()
        .field("name", s.name)
        .field("days", s.days)
        .field("time", hhmm(s.start))
        .field("minutes", s.minutes);
    strings(w, "roster", s.roster);
    w.field("exercise", s.exercise).field("ncs", s.ncs).field("note", s.note).field("auto_open", s.auto_open);
    w.field("channel", s.channel).field("plan", s.plan);
    svc_of_channel(w, s.channel);
    if (s.rx_index >= 0) w.field("index", s.rx_index);
    else w.field_null("index");
    w.field("mode", s.rx_mode);
    if (st)
        w.field("state", st->state)
            .field("start", static_cast<long long>(st->start))
            .field("end", static_cast<long long>(st->end))
            .field("net", st->net);
    else
        w.field("state", "none");
    w.end_object();
}

// The call-up text: our own plain wording, in capitals, a line each.
std::string callup_text(const Net& n, const std::vector<std::string>& called, bool listed_missing,
                        const std::string& extra) {
    std::vector<std::string> L;
    if (n.exercise) L.push_back("EXERCISE EXERCISE EXERCISE");
    L.push_back("NET " + n.name + " IS OPEN. NET CONTROL IS " + n.ncs + ".");
    if (listed_missing && !called.empty()) {
        std::string line = "NOT YET CHECKED IN:";
        for (auto& c : called) line += " " + c;
        L.push_back(line);
    }
    L.push_back("CHECK IN WITH NET CONTROL.");
    if (!book_key(extra).empty()) L.push_back(book_key(extra));
    if (n.exercise) L.push_back("EXERCISE EXERCISE EXERCISE");
    std::string out;
    for (size_t i = 0; i < L.size(); ++i) out += (i ? "\n" : "") + L[i];
    return out;
}

// ---- The channel table of record (docs/api.md; greybeard-ale
// docs/station-controller.md, "The view and the reload"). Network
// management: the controller's table by label, service and mode. Nothing of
// its reply is stored, and no dial is read from it.

constexpr int kChannelsAskMs = 1000;     // `channels`, read only
constexpr int kChannelsReloadMs = 10000;  // `channels_reload`, which rebuilds the scan set before it answers
constexpr const char* kSourceRecord = "table of record";
constexpr const char* kNoController = "no station controller is set up for this station (controller-socket)";

std::string upper(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string trimmed(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::string text_in(const JsonValue& v, const std::string& k, bool* present = nullptr) {
    const JsonValue* x = v.is_object() ? v.get(k) : nullptr;
    const bool is = x && x->type == JsonValue::Type::String;
    if (present) *present = is;
    return is ? x->s : "";
}

// A port as the table gives it: 1 or 2, else 0 (not given).
int port_in(const JsonValue& v, const std::string& k) {
    const JsonValue* x = v.is_object() ? v.get(k) : nullptr;
    if (!x || x->type != JsonValue::Type::Number) return 0;
    return x->n == 1 ? 1 : x->n == 2 ? 2 : 0;
}

// Text from the controller for a reply: never a frequency.
std::string shown(const std::string& s) { return printable(no_frequency(s)); }

// A time as the controller writes it (2026-11-29T15:00:00.000Z): digits and
// - : . T Z only, else "". Never read as a frequency, never anything else.
std::string time_text(const std::string& s) {
    if (s.empty() || s.size() > 40) return "";
    for (char c : s)
        if (!std::isdigit(static_cast<unsigned char>(c)) && c != '-' && c != ':' && c != '.' && c != 'T' && c != 'Z')
            return "";
    return s;
}

// The plan file keeps a channel's source in capitals; the reply gives the
// table of record's as the API writes it.
bool from_record(const std::string& source) { return upper(source) == upper(kSourceRecord); }
std::string source_text(const std::string& source) { return from_record(source) ? kSourceRecord : source; }

struct RecordRow {
    std::string label;    // as the table gives it
    std::string service;  // lower case
    std::string mode;     // for display only
    bool has_mode = false;
    std::string use;      // "" when the row has none
    bool has_use = false;
    int ant_rx = 0, ant_tx = 0;  // 0: the row has none
    std::string designator() const { return upper(label); }
};

struct ChannelRecord {
    std::string state;  // "table of record", "none" or "not answering"
    std::string why, loaded_at, from;
    int count = 0;
    std::vector<std::pair<std::string, std::string>> refused;  // file, why
    std::vector<RecordRow> rows;
    // The row of the table for a designator in a service, or nullptr.
    const RecordRow* find(const std::string& name, const std::string& service) const {
        if (service.empty()) return nullptr;
        for (auto& r : rows)
            if (r.service == service && r.designator() == name) return &r;
        return nullptr;
    }
};

std::vector<std::pair<std::string, std::string>> refused_in(const JsonValue& body) {
    std::vector<std::pair<std::string, std::string>> out;
    const JsonValue* rf = body.get("refused");
    if (rf && rf->is_array())
        for (auto& e : rf->arr) out.emplace_back(shown(text_in(e, "file")), shown(text_in(e, "why")));
    return out;
}

// The controller's rows, by label, service and mode. Any dial_hz is never read.
std::vector<RecordRow> rows_in(const JsonValue& body) {
    std::vector<RecordRow> out;
    const JsonValue* ch = body.get("channels");
    if (!ch || !ch->is_array()) return out;
    for (auto& e : ch->arr) {
        RecordRow r;
        r.label = trimmed(text_in(e, "label"));
        r.service = trimmed(text_in(e, "service"));
        for (auto& c : r.service) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (r.label.empty() || r.service.empty()) continue;
        r.mode = shown(trimmed(text_in(e, "mode", &r.has_mode)));
        r.use = trimmed(text_in(e, "use", &r.has_use));
        if (no_frequency(r.use) != r.use) r.use.clear();  // the controller's text: no_frequency's rule
        r.ant_rx = port_in(e, "ant_rx");
        r.ant_tx = port_in(e, "ant_tx");
        out.push_back(r);
    }
    return out;
}

ChannelRecord read_record(GaleKey* gk) {
    ChannelRecord rec;
    if (!gk) {
        rec.state = "none";
        rec.why = kNoController;
        return rec;
    }
    GaleKeyReply r = gk->ask_within("{\"cmd\":\"channels\"}", kChannelsAskMs);
    if (!r.answered) {
        rec.state = "not answering";
        rec.why = "the station controller isn't answering: " + shown(r.reason);
        return rec;
    }
    if (!r.ok) {
        std::string why = text_in(r.body, "reason");
        if (why.empty()) why = text_in(r.body, "error");
        rec.state = "not answering";
        rec.why = "the station controller: " + (why.empty() ? std::string("it refused channels") : shown(why));
        return rec;
    }
    if (text_in(r.body, "record") != kSourceRecord) {
        rec.state = "none";
        rec.why = shown(text_in(r.body, "why"));
        if (rec.why.empty()) rec.why = "the station controller has no channel table of record";
        return rec;
    }
    rec.state = kSourceRecord;
    rec.loaded_at = time_text(text_in(r.body, "loaded_at"));
    rec.from = shown(text_in(r.body, "from"));
    rec.refused = refused_in(r.body);
    rec.rows = rows_in(r.body);
    rec.count = static_cast<int>(rec.rows.size());
    return rec;
}

// A table row's name on the screen: its designator, else its label as given
// (never one shaped like a frequency).
std::string row_name(const RecordRow& r) {
    if (valid_designator(r.designator())) return r.designator();
    if (no_frequency(r.label) != r.label)  // the controller's text: no_frequency's rule
        return "(a label shaped like a frequency; not shown)";
    return printable(r.label);
}

// How many rows of the table carry each designator.
std::map<std::string, int> designator_count(const ChannelRecord& rec) {
    std::map<std::string, int> n;
    for (auto& r : rec.rows) ++n[r.designator()];
    return n;
}

// Why the reload would not put a row in the plan ("" when it would).
std::string not_loadable_why(Core& plan, const RecordRow& r, const std::map<std::string, int>& counts) {
    if (!valid_designator(r.designator())) return "not a designator";
    if (!plan.services() || !plan.services()->valid(r.service)) return "no table for its service";
    auto it = counts.find(r.designator());
    if (it != counts.end() && it->second > 1) return "the table holds the designator twice";
    return "";
}

void write_refused(JsonWriter& w, const std::vector<std::pair<std::string, std::string>>& refused) {
    w.begin_array("refused");
    for (auto& f : refused) w.begin_object().field("file", f.first).field("why", f.second).end_object();
    w.end_array();
}

std::string channels_list_reply(Core& plan, Ops& ops, GaleKey* gk, bool full) {
    const ChannelRecord rec = read_record(gk);
    const auto counts = designator_count(rec);
    auto list = ops.channels().list();
    std::set<std::pair<std::string, std::string>> held;  // (designator, service) the plan holds
    JsonWriter w;
    w.begin_object().field("ok", true).begin_array("channels");
    for (auto& c : list) {
        // The channel's service as the plan holds it (docs/api.md, Services),
        // never mapped here; `world` carries the same value for one release.
        held.insert({c.name, c.world});
        const RecordRow* r = rec.find(c.name, c.world);
        w.begin_object()
            .field("name", c.name)
            .field("service", c.world)
            .field("world", c.world)
            .field("label", c.label)
            .field("use", c.use)
            .field("source", source_text(c.source))
            .field("ant_rx", c.ant_rx)
            .field("ant_tx", c.ant_tx);
        // The table's mode, for the screen only: the plan holds none.
        if (r && r->has_mode) w.field("mode", r->mode);
        else w.field_null("mode");
        w.field("in_record", r != nullptr).field("held", true).end_object();
    }
    for (auto& r : rec.rows) {
        if (held.count({r.designator(), r.service})) continue;
        w.begin_object()
            .field("name", row_name(r))
            .field("label", "")
            .field("service", r.service)
            .field("world", r.service)
            .field("use", r.use)
            .field("source", kSourceRecord)
            .field("ant_rx", r.ant_rx ? r.ant_rx : 1)
            .field("ant_tx", r.ant_tx ? r.ant_tx : 1);
        if (r.has_mode) w.field("mode", r.mode);
        else w.field_null("mode");
        w.field("in_record", true).field("held", false).field("loadable", not_loadable_why(plan, r, counts).empty());
        w.end_object();
    }
    w.end_array();
    w.begin_object("record").field("state", rec.state);
    if (rec.state == kSourceRecord) {
        w.field("loaded_at", rec.loaded_at).field("from", rec.from).field("count", rec.count);
        write_refused(w, rec.refused);
    } else {
        w.field("why", rec.why);
    }
    w.end_object();
    // channels_get_full retires: for one release it answers as channels_list does.
    if (full) w.field("note", "frequencies and modes are the station controller's channel table");
    w.end_object();
    return w.str();
}

std::string channels_reload_reply(Core& plan, Ops& ops, GaleKey* gk) {
    if (!gk) return err_reply(std::string(kNoController) + ": nothing reloaded");
    GaleKeyReply r = gk->ask_within("{\"cmd\":\"channels_reload\"}", kChannelsReloadMs);
    if (!r.answered) {
        plan.note("channels reload: the station controller isn't answering");
        return err_reply("the station controller isn't answering: nothing reloaded");
    }
    if (!r.ok) {
        std::string why = text_in(r.body, "reason");
        if (why.empty()) why = text_in(r.body, "error");
        why = why.empty() ? std::string("it refused the reload") : shown(why);
        plan.note("channels reload refused by the station controller: " + why);
        JsonWriter w;
        w.begin_object().field("ok", false).field("error", "the station controller: " + why);
        auto refused = refused_in(r.body);
        if (!refused.empty()) write_refused(w, refused);
        w.end_object();
        return w.str();
    }
    ChannelRecord rec;
    rec.rows = rows_in(r.body);
    const auto counts = designator_count(rec);
    int added = 0, replaced = 0, same = 0;
    struct Move { std::string name, from, to; };
    std::vector<Move> moved;
    std::vector<std::string> not_loadable, not_in_record;
    std::vector<Channel> puts;
    for (auto& row : rec.rows) {
        if (!not_loadable_why(plan, row, counts).empty()) {
            not_loadable.push_back(row_name(row) == row.designator() ? row.designator() : row_name(row));
            continue;
        }
        const std::string name = row.designator();
        auto old = ops.channels().get(name);
        Channel c;
        c.name = name;
        c.world = row.service;
        // A label the plan holds is kept; a channel with none takes its designator when it fits.
        c.label = old && !old->label.empty() ? old->label : valid_channel_label(name) ? name : "";
        c.label_given = true;
        if (row.has_use) {
            c.use = upper(row.use);
            if (c.use.size() > 40) c.use.resize(40);
        } else {
            c.use = old ? old->use : "";
        }
        c.ant_rx = row.ant_rx ? row.ant_rx : old ? old->ant_rx : 1;
        c.ant_tx = row.ant_tx ? row.ant_tx : old ? old->ant_tx : 1;
        c.source = kSourceRecord;
        if (!old) {
            ++added;
            puts.push_back(c);
            continue;
        }
        if (!old->world.empty() && old->world != c.world) moved.push_back({name, old->world, c.world});
        if (old->world == c.world && old->label == c.label && old->use == c.use && old->ant_rx == c.ant_rx &&
            old->ant_tx == c.ant_tx && from_record(old->source)) {
            ++same;
            continue;
        }
        ++replaced;
        puts.push_back(c);
    }
    if (!puts.empty()) {
        std::vector<std::string> errors;
        if (!ops.channels().put_all(puts, &errors) || !errors.empty()) {
            std::string e;
            for (auto& x : errors) e += (e.empty() ? "" : "; ") + x;
            plan.note("channels reload: the channel plan: " + e);
            return err_reply("the channel plan isn't written whole: " + e);
        }
    }
    // A table row the new table no longer holds is kept, and named.
    for (auto& c : ops.channels().list())
        if (from_record(c.source) && !rec.find(c.name, c.world)) not_in_record.push_back(c.name);
    plan.note("channels reloaded from the table of record: " + std::to_string(added) + " added, " +
              std::to_string(replaced) + " replaced, " + std::to_string(same) + " same, " +
              std::to_string(moved.size()) + " moved, " + std::to_string(not_loadable.size()) + " not loadable, " +
              std::to_string(not_in_record.size()) + " no longer in the table");
    JsonWriter w;
    w.begin_object().field("ok", true).field("added", added).field("replaced", replaced).field("same", same);
    w.begin_array("moved");
    for (auto& m : moved) w.begin_object().field("name", m.name).field("from", m.from).field("to", m.to).end_object();
    w.end_array();
    strings(w, "not_loadable", not_loadable);
    strings(w, "not_in_record", not_in_record);
    const JsonValue* nf = r.body.get("names_file");
    if (nf && nf->is_object()) {
        w.begin_object("names_file").field("written_at", time_text(text_in(*nf, "written_at")));
        for (const char* k : {"rows", "left_out"}) {
            const JsonValue* x = nf->get(k);
            if (x && x->type == JsonValue::Type::Number) w.field(k, static_cast<long long>(x->n));
        }
        w.end_object();
    } else {
        w.field_null("names_file");
        std::string why = shown(text_in(r.body, "names_why"));
        if (!why.empty()) w.field("names_why", why);
    }
    w.end_object();
    return w.str();
}

}  // namespace

std::optional<std::string> handle_channels(Core& plan, GaleKey* gk, const std::string& cmd,
                                           std::map<std::string, std::string>& req) {
    if (cmd != "channels_list" && cmd != "channels_get_full" && cmd != "channel_put" && cmd != "channel_remove" &&
        cmd != "channels_reload")
        return std::nullopt;
    Ops* ops = plan.ops();
    if (!ops) return err_reply("this station has no book");
    std::string err;
    Core& core = plan;
    if (cmd == "channels_list" || cmd == "channels_get_full")
        return channels_list_reply(plan, *ops, gk, cmd == "channels_get_full");
    if (cmd == "channels_reload") return channels_reload_reply(plan, *ops, gk);
    if (cmd == "channel_put") {
        // One channel's label entry, by hand (docs/api.md, "Station files"). No
        // frequency and no mode: an older client's are ignored, with a note, for
        // one release, and nothing of them is read or stored.
        const bool has_use = req.count("use") > 0;
        Channel c;
        c.name = req["name"];
        for (auto& ch : c.name) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        std::vector<std::string> ignored;
        for (const char* k : {"frequency", "unit", "mode"})
            if (req.count(k)) ignored.push_back(k);
        auto old = ops->channels().get(c.name);
        // The channel's service and HFLink label. Left out, each keeps what
        // the channel had (a new channel must name its service); an empty
        // label clears it.
        if (req.count("world") || req.count("service")) {
            c.world = req["service"].empty() ? req["world"] : req["service"];
            for (auto& ch : c.world) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (!core.services() || !core.services()->valid(c.world)) return err_reply("service: " + no_table(c.world));
        }
        if (req.count("label")) {
            c.label = req["label"];
            for (auto& ch : c.label) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
            if (!c.label.empty() && !valid_channel_label(c.label))
                return err_reply("label: the HFLink label, 1 to 16 letters, digits or - / . _, never a frequency");
            c.label_given = true;
        }
        c.use = req["use"];
        for (auto& ch : c.use) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        if (compose::looks_like_frequency(c.use)) c.use.clear();
        c.source = "entered by hand";
        // The tuner's antenna ports (docs/forms.md, CHANNEL): 1 or 2. Left
        // out, the channel keeps what it had (1 for a new one); blank is 1.
        for (auto [key, port] : {std::pair<const char*, int*>{"ant_rx", &c.ant_rx}, {"ant_tx", &c.ant_tx}}) {
            if (!req.count(key)) continue;
            const std::string& v = req[key];
            if (v.empty() || v == "1") *port = 1;
            else if (v == "2") *port = 2;
            else return err_reply(std::string(key) + ": the tuner port, 1 or 2");
        }
        if (old && !has_use) c.use = old->use;
        if (c.ant_rx == 0) c.ant_rx = old ? old->ant_rx : 1;
        if (c.ant_tx == 0) c.ant_tx = old ? old->ant_tx : 1;
        if (c.world.empty() && old) c.world = old->world;  // a new channel names its service: no default
        // A channel of the table of record keeps the table's service (docs/api.md,
        // "The channel table of record"): the controller is asked only for a move.
        if (old && !old->world.empty() && c.world != old->world && read_record(gk).find(old->name, old->world))
            return err_reply("channel " + old->name + " is a channel of the table of record, in service " + old->world +
                             ": the table gives its service");
        if (!c.label_given) c.label = old ? old->label : "";
        c.label_given = true;
        bool same = old && old->use == c.use && old->ant_rx == c.ant_rx && old->ant_tx == c.ant_tx &&
                    old->world == c.world && old->label == c.label;
        if (!same && !ops->channels().put(c, &err)) return err_reply(err);
        auto now = ops->channels().get(c.name);
        std::string result = same ? "same" : old ? "replaced" : "added";
        if (!same) core.note("channel " + c.name + " " + result + " by hand");
        JsonWriter w;
        w.begin_object()
            .field("ok", true)
            .field("name", now ? now->name : c.name)
            .field("result", result)
            .field("use", now ? now->use : c.use)
            .field("ant_rx", now ? now->ant_rx : c.ant_rx)
            .field("ant_tx", now ? now->ant_tx : c.ant_tx)
            .field("service", now ? now->world : c.world)
            .field("world", now ? now->world : c.world)
            .field("label", now ? now->label : c.label);
        if (!ignored.empty()) {
            w.begin_array("ignored");
            for (auto& k : ignored) w.field("", k);
            w.end_array().field("note", "frequency and mode are the station controller's: not stored");
        }
        w.end_object();
        return w.str();
    }
    if (cmd == "channel_remove") {
        auto old = ops->channels().get(req["name"]);
        if (!old) return err_reply("no such channel in the plan");
        // A channel of the table of record leaves the plan with the table.
        if (read_record(gk).find(old->name, old->world))
            return err_reply("channel " + old->name + " is a channel of the table of record: it leaves with the table");
        return ops->channels().remove(old->name) ? ok_reply() : err_reply("no such channel in the plan");
    }
    return std::nullopt;
}

std::optional<std::string> handle_ops(Core& core, const std::string& cmd, std::map<std::string, std::string>& req) {
    static const char* kCmds[] = {"book_put", "book_remove", "book_get", "book_list", "book_import", "book_export",
                                  "book_resolve", "net_open", "net_checkin", "net_checkout", "net_close", "net_status",
                                  "net_list", "duty_on", "duty_off", "duty_status", "log_add", "station_log",
                                  "report_monthly", "sched_put", "sched_remove", "sched_list", "sched_next",
                                  "sched_open", "net_callup", "mars_import", "channels_list", "channel_remove",
                                  "channel_put", "channels_get_full", "channels_reload"};
    bool ours = false;
    for (auto c : kCmds)
        if (cmd == c) ours = true;
    if (!ours) return std::nullopt;
    Ops* ops = core.ops();
    g_svc_ops = ops;
    if (!ops) return err_reply("this station has no book");
    if (auto r = handle_channels(core, core.gale_key(), cmd, req)) return r;
    std::string err;

    if (cmd == "book_put") {
        BookEntry e;
        e.name = req["name"];
        e.kind = req["kind"];
        e.call = req["call"];
        e.ri = req["ri"];
        e.ale = req["ale"];
        // Members split on ; or , (STA-B;STA-C or STA-B, STA-C).
        std::string members = req["members"];
        std::replace(members.begin(), members.end(), ',', ';');
        e.members = list_of(members, ';');
        e.note = req["note"];
        e.world = req["service"].empty() ? req["world"] : req["service"];
        if (!ops->book_put(e, &err)) return err_reply(err);
        return ok_reply();
    }
    if (cmd == "book_remove") return ops->book_remove(req["name"]) ? ok_reply() : err_reply("no such name in the book");
    if (cmd == "book_get") {
        auto e = ops->book_find(req["name"]);
        if (!e) return err_reply("not in the book");
        JsonWriter w;
        w.begin_object().field("ok", true).begin_array("entries");
        write_entry(w, *e);
        w.end_array().end_object();
        return w.str();
    }
    if (cmd == "book_list") {
        JsonWriter w;
        w.begin_object().field("ok", true).begin_array("entries");
        for (auto& e : ops->book_list()) write_entry(w, e);
        w.end_array().end_object();
        return w.str();
    }
    if (cmd == "book_import") {
        std::vector<std::string> dropped, errors;
        int n = ops->book_import(req["csv"], req["source"], &dropped, &errors,
                                 req["service"].empty() ? req["world"] : req["service"]);
        JsonWriter w;
        w.begin_object().field("ok", errors.empty() || n > 0).field("imported", n);
        strings(w, "dropped_columns", dropped);
        strings(w, "errors", errors);
        if (!dropped.empty())
            w.field("note", "the book keeps no personal details; those columns were not imported");
        w.end_object();
        return w.str();
    }
    if (cmd == "mars_import") {
        // A roster, address book, frequency card or net schedule: data is the
        // file in base64 (a spreadsheet or text), or text is the text itself.
        std::string bytes = req["text"];
        if (!req["data"].empty() && !base64_decode(req["data"], bytes)) return err_reply("data isn't base64");
        if (bytes.empty()) return err_reply("give the file as data (base64) or text");
        if (bytes.size() > (16u << 20)) return err_reply("the file is over 16 MB");
        auto res = marsio::import_file(*ops, bytes, req["kind"], req["source"], &err, req["service"]);
        if (res.empty()) return err_reply(err.empty() ? "nothing in the file to read" : err);
        int total = 0;
        JsonWriter w;
        w.begin_object().begin_array("sheets");
        for (auto& r : res) {
            total += r.imported;
            w.begin_object()
                .field("sheet", r.sheet)
                .field("kind", r.kind)
                .field("header_row", r.header_row)
                .field("rows", r.rows)
                .field("imported", r.imported);
            strings(w, "names", r.names);
            strings(w, "left_out", r.left_out);
            strings(w, "problems", r.problems);
            if (r.frequencies_withheld)
                w.field("frequencies_withheld", r.frequencies_withheld)
                    .field("note", "some rows gave a frequency the channel plan doesn't hold; load the frequency "
                                   "card first, or give the channel's designator");
            w.end_object();
        }
        w.end_array().field("ok", total > 0).field("imported", total);
        if (total == 0) w.field("error", "nothing was imported");
        w.end_object();
        core.note("import" + (req["source"].empty() ? std::string() : " from " + req["source"]) + ": " +
                  std::to_string(total) + " entries");
        return w.str();
    }
    if (cmd == "book_export") {
        JsonWriter w;
        w.begin_object().field("ok", true).field("csv", ops->book_export()).end_object();
        return w.str();
    }
    if (cmd == "book_resolve") {
        Resolved r = ops->resolve(req["to"]);
        JsonWriter w;
        w.begin_object().field("ok", true).begin_array("stations");
        for (auto& e : r.stations) write_entry(w, e);
        w.end_array();
        strings(w, "unknown", r.unknown);
        strings(w, "loops", r.loops);
        w.end_object();
        return w.str();
    }

    if (cmd == "net_open") {
        const std::string ch = book_key(req["channel"]);
        auto plan_ch = ch.empty() ? std::nullopt : ops->channels().get(ch);
        if (!ch.empty() && !plan_ch) return err_reply("no channel " + ch + " in the channel plan");
        std::string id = ops->net_open(req["name"], list_of(req["roster"], ','), truthy(req["exercise"]), req["ncs"],
                                       req["note"], &err, ch);
        if (id.empty()) return err_reply(err);
        auto n = ops->net_get(id);
        JsonWriter out;
        out.begin_object().field("ok", true).field("id", id).begin_array("net");
        if (n) write_net(out, *n, false);
        out.end_array().end_object();
        return out.str();
    }
    if (cmd == "net_checkin") {
        long long traffic = 0;
        if (!req["traffic"].empty() && !to_int(req["traffic"], &traffic)) return err_reply("traffic must be a number");
        if (!ops->net_checkin(req["net"], req["station"], "manual", static_cast<int>(traffic), req["remark"], &err))
            return err_reply(err);
        return ok_reply();
    }
    if (cmd == "net_checkout")
        return ops->net_checkout(req["net"], req["station"], &err) ? ok_reply() : err_reply(err);
    if (cmd == "net_close") {
        std::string id = req["net"].empty() ? ops->current_net() : req["net"];
        if (!ops->net_close(id, &err)) return err_reply(err);
        auto n = ops->net_get(id);
        JsonWriter w;
        w.begin_object().field("ok", true).begin_array("net");
        if (n) write_net(w, *n, true);
        w.end_array().end_object();
        return w.str();
    }
    if (cmd == "net_status") {
        auto n = ops->net_get(req["net"]);
        if (!n) return err_reply(req["net"].empty() ? "no net is open, or more than one is" : "no such net");
        JsonWriter w;
        w.begin_object().field("ok", true).begin_array("net");
        write_net(w, *n, true);
        w.end_array().end_object();
        return w.str();
    }
    if (cmd == "net_list") {
        long long limit = 20;
        if (!req["limit"].empty() && !to_int(req["limit"], &limit)) return err_reply("limit must be a number");
        JsonWriter w;
        w.begin_object().field("ok", true).begin_array("nets");
        for (auto& n : ops->net_list(static_cast<int>(limit < 1 || limit > 500 ? 20 : limit))) write_net(w, n, false);
        w.end_array().end_object();
        return w.str();
    }

    if (cmd == "duty_on") return ops->duty_on(req["operator"], req["note"], &err) ? ok_reply() : err_reply(err);
    if (cmd == "duty_off") return ops->duty_off(req["turnover"], &err) ? ok_reply() : err_reply(err);
    if (cmd == "duty_status") {
        auto d = ops->duty_current();
        JsonWriter w;
        w.begin_object().field("ok", true).field("on_duty", d.has_value()).field("operator", d ? d->op : "")
            .field("since", static_cast<long long>(d ? d->on_at : 0));
        // The last turnover note, for the operator coming on.
        auto past = ops->duty_list(0, ops->now() + 1);
        std::string turnover;
        for (auto it = past.rbegin(); it != past.rend(); ++it)
            if (it->off_at && !it->turnover.empty()) {
                turnover = it->turnover;
                break;
            }
        w.field("last_turnover", turnover).end_object();
        return w.str();
    }

    if (cmd == "log_add") {
        std::string kind = req["kind"].empty() ? "note" : req["kind"];
        if (kind != "note" && kind != "comspot" && kind != "beadwindow")
            return err_reply("kind must be note, comspot or beadwindow");
        if (book_key(req["text"]).empty()) return err_reply("text: say what to log");
        std::string net = ops->current_net();
        auto n = net.empty() ? std::nullopt : ops->net_get(net);
        long long id = ops->log_add(kind, req["text"], net, n && n->exercise);
        JsonWriter w;
        w.begin_object().field("ok", true).field("id", id).end_object();
        return w.str();
    }
    if (cmd == "station_log") {
        long long from = 0, to = 0, limit = 200;
        if (!req["from"].empty() && !to_int(req["from"], &from)) return err_reply("from must be unix seconds");
        if (!req["to"].empty() && !to_int(req["to"], &to)) return err_reply("to must be unix seconds");
        if (!req["limit"].empty() && !to_int(req["limit"], &limit)) return err_reply("limit must be a number");
        if (!to) to = ops->now() + 1;
        JsonWriter w;
        w.begin_object().field("ok", true).begin_array("entries");
        for (auto& e : ops->log_list(from, to, static_cast<int>(limit < 1 || limit > 5000 ? 200 : limit)))
            w.begin_object()
                .field("id", static_cast<long long>(e.id))
                .field("at", static_cast<long long>(e.at))
                .field("kind", e.kind)
                .field("text", e.text)
                .field("net", e.net)
                .field("exercise", e.exercise)
                .end_object();
        w.end_array().end_object();
        return w.str();
    }
    if (cmd == "report_monthly") {
        std::string month = req["month"];
        if (month.empty()) {
            std::time_t t = static_cast<std::time_t>(ops->now());
            std::tm u{};
            gmtime_r(&t, &u);
            char b[32];
            std::snprintf(b, sizeof b, "%04d-%02d", u.tm_year + 1900, u.tm_mon + 1);
            month = b;
        }
        MonthlyReport r;
        if (!ops->monthly(month, &r, &err)) return err_reply(err);
        JsonWriter w;
        w.begin_object()
            .field("ok", true)
            .field("month", r.month)
            .field("duty_tenths", static_cast<long long>(r.duty_hours * 10 + 0.5))  // hours x 10
            .field("nets", r.nets)
            .field("nets_exercise", r.nets_exercise)
            .field("nets_as_ncs", r.nets_as_ncs)
            .field("checkins", r.checkins)
            .field("sent", r.sent)
            .field("sent_acked", r.sent_acked)
            .field("sent_failed", r.sent_failed)
            .field("received", r.received)
            .field("exercise_messages", r.exercise_msgs)
            .field("comspots", r.comspots)
            .field("beadwindows", r.beadwindows)
            .field("text", r.text)
            .end_object();
        return w.str();
    }

    if (cmd == "sched_put") {
        NetSchedule sc;
        sc.name = req["name"];
        sc.days = req["days"];
        sc.channel = req["channel"];
        if (!parse_hhmm(req["time"], &sc.start)) return err_reply("time: write the start as HHMM in UTC, like 1900");
        long long minutes = 60;
        if (!req["minutes"].empty() && !to_int(req["minutes"], &minutes)) return err_reply("minutes must be a number");
        sc.minutes = static_cast<int>(minutes);
        sc.roster = list_of(req["roster"], ',');
        sc.exercise = truthy(req["exercise"]);
        sc.ncs = req["ncs"];
        sc.note = req["note"];
        sc.auto_open = truthy(req["auto_open"]);
        // gale-rx's fields (ask 28). Each left out keeps what the schedule
        // had; sent empty, it is cleared.
        auto had = ops->sched_get(sc.name);
        sc.plan = req.count("plan") ? req["plan"] : had ? had->plan : "";
        sc.rx_mode = req.count("mode") ? req["mode"] : had ? had->rx_mode : "";
        sc.rx_index = had ? had->rx_index : -1;
        if (req.count("index")) {
            long long ix = -1;
            if (!req["index"].empty() && !to_int(req["index"], &ix)) return err_reply("index: a number, the plan's channel from 0");
            sc.rx_index = static_cast<int>(ix < -1 || ix > 999 ? -2 : ix);
        }
        if (!ops->sched_put(sc, &err)) return err_reply(err);
        auto saved = ops->sched_get(sc.name);
        JsonWriter w;
        w.begin_object().field("ok", true).begin_array("schedules");
        if (saved) write_sched(w, *saved, ops->sched_sitting(saved->name));
        w.end_array().field("rx_file", ops->write_rx_schedule(true)).end_object();
        return w.str();
    }
    if (cmd == "sched_remove") {
        if (!ops->sched_remove(req["name"])) return err_reply("no schedule by that name");
        JsonWriter w;
        w.begin_object().field("ok", true).field("rx_file", ops->write_rx_schedule(true)).end_object();
        return w.str();
    }
    if (cmd == "sched_list") {
        JsonWriter w;
        w.begin_object().field("ok", true).begin_array("schedules");
        for (auto& sc : ops->sched_list()) write_sched(w, sc, ops->sched_sitting(sc.name));
        w.end_array().end_object();
        return w.str();
    }
    if (cmd == "sched_next") {
        long long limit = 5;
        if (!req["limit"].empty() && !to_int(req["limit"], &limit)) return err_reply("limit must be a number");
        JsonWriter w;
        w.begin_object().field("ok", true).begin_array("sittings");
        for (auto& st : ops->sched_upcoming(static_cast<int>(limit < 1 || limit > 100 ? 5 : limit)))
            write_sched(w, st.sched, st);
        w.end_array().end_object();
        return w.str();
    }
    if (cmd == "sched_open") {
        std::string id = ops->sched_open(req["name"], &err);
        if (id.empty()) return err_reply(err);
        auto n = ops->net_get(id);
        JsonWriter out;
        out.begin_object().field("ok", true).field("id", id).begin_array("net");
        if (n) write_net(out, *n, false);
        out.end_array().end_object();
        return out.str();
    }

    // net_callup: one ACP 126 SIMPLE call-up from this station to every
    // station listening (the broadcast address ALL; nobody acks it). It calls
    // the roster stations not yet checked in ("who":"missing", the default),
    // or the whole roster ("who":"all").
    if (cmd == "net_callup") {
        std::string id = req["net"].empty() ? ops->current_net() : book_key(req["net"]);
        auto n = id.empty() ? std::nullopt : ops->net_get(id);
        if (!n) return err_reply(req["net"].empty() ? "no net is open, or more than one is: say which" : "no such net");
        if (n->closed_at) return err_reply(n->id + " is closed");
        std::string who = req["who"].empty() ? "missing" : req["who"];
        if (who != "missing" && who != "all") return err_reply("who must be missing or all");
        std::vector<std::string> called = who == "all" ? n->roster : n->missing();
        if (who == "missing" && called.empty())
            return err_reply(n->roster.empty() ? n->id + " has no roster: send who all to call the whole net"
                                               : "every station on the roster has checked in");
        std::string prec = req["prec"].empty() ? "R" : req["prec"];
        if (prec.size() != 1 || !valid_prec(prec[0])) return err_reply("precedence must be Z, O, P or R");

        acp126::Message m;
        m.prec = prec[0];
        m.channel = book_key(req["channel"]);
        // A broadcast needs its service named: the request's, else its channel's.
        std::string svc = req["service"];
        if (svc.empty() && !m.channel.empty())
            if (auto pc = ops->channels().get(m.channel)) svc = pc->world;
        // The call-up's DE is the service's own address (docs/api.md, Services,
        // "Each service's address on a send"). With no service named, the station's
        // call; the route function then decides the send.
        m.station = core.station();
        if (!svc.empty()) {
            std::string why;
            m.station = core.service_address(svc, &why);
            if (m.station.empty()) return err_reply("refused: " + why);
        }
        m.unclas_line = truthy(req["unclas"]);
        // Call the stations by name when they fit on the call line, else the NET.
        std::string line;
        for (auto& c : called) line += (line.empty() ? "" : " ") + c;
        if (!called.empty() && line.size() + 4 + m.station.size() + 7 <= 69) m.calls = called;
        else m.calls = {"NET"};
        m.text = callup_text(*n, called, who == "missing", req["text"]);
        if (acp126::build(m, &err).empty()) return err_reply(err);
        if (!m.channel.empty())
            m.channel_serial = static_cast<int>(core.next_counter("acp127.channel." + m.channel, 999));
        m.serial = static_cast<int>(core.next_counter("acp126.nr." + m.station, 999));
        std::string text = acp126::build(m, &err);
        if (text.empty()) return err_reply(err);
        // A call-up on a plan channel of another service is a crossing (the route function).
        if (!m.channel.empty() && ops->channels().get(m.channel))
            if (Route rt = core.route_for(svc, kBroadcast, m.channel); !rt.ok) return err_reply(rt.refusal);
        const std::string format =
            m.procedure == acp126::Message::Procedure::Plaindress ? "ACP126_PLAINDRESS" : "ACP126_SIMPLE";
        std::string msg = core.submit(kBroadcast, m.prec, text, &err, SendOpts::in(svc, "", format));
        if (msg.empty()) return err_reply(err);
        ops->log_add("net",
                     "call-up sent on " + n->id + " to " +
                         (who == "all" ? "the whole roster" : std::to_string(called.size()) + " not checked in"),
                     n->id, n->exercise);
        JsonWriter w;
        w.begin_object().field("ok", true).field("id", msg).field("net", n->id).field("to_station", kBroadcast);
        strings(w, "called", called);
        w.field("message", text).end_object();
        return w.str();
    }
    return err_reply("unknown command");
}

}  // namespace pna
