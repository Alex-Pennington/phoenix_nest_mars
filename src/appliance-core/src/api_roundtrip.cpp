#include "api_roundtrip.h"

#include "api_steps.h"
#include "core.h"
#include "gale_key.h"
#include "json.h"
#include "run_program.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>

namespace pna {

namespace {

std::mutex g_mu;
RoundtripConfig g_cfg;

// The scrub station_view runs over text read from another program (rx_log,
// captures): printable ASCII only, as gale_term.py's printable(), then
// no_frequency.
std::string printable(const std::string& s) {
    std::string o;
    for (unsigned char c : s) o += (c >= 0x20 && c <= 0x7E) ? static_cast<char>(c) : '?';
    return o;
}
std::string scrub(const std::string& s) { return no_frequency(printable(s)); }

// The harness's text, line by line: its line breaks are kept.
std::string scrub_text(const std::string& t) {
    std::string out;
    size_t i = 0;
    while (i < t.size()) {
        size_t e = t.find('\n', i);
        const bool nl = e != std::string::npos;
        if (!nl) e = t.size();
        std::string line = t.substr(i, e - i);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        out += scrub(line);
        if (nl) out += '\n';
        i = e + 1;
    }
    return out;
}

JsonValue scrubbed(const JsonValue& v) {
    JsonValue out = v;
    if (v.type == JsonValue::Type::String) {
        out.s = scrub(v.s);
    } else if (v.is_array()) {
        for (auto& e : out.arr) e = scrubbed(e);
    } else if (v.is_object()) {
        out.obj.clear();
        for (auto& [k, x] : v.obj) out.obj[scrub(k)] = scrubbed(x);
    }
    return out;
}

std::string err(const std::string& why) {
    JsonWriter w;
    w.begin_object().field("ok", false).field("error", why).end_object();
    return w.str();
}

// A summary file of the harness's: at most kRoundtripMaxBytes, a plain file.
// Opened without blocking, so a FIFO put there can't hold the API thread.
// False with the why; *missing when it isn't there at all.
bool read_small(const std::string& path, const std::string& name, std::string* out, std::string* why,
                bool* missing) {
    *missing = false;
    int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
    if (fd < 0) {
        if (errno == ENOENT || errno == ENOTDIR) {
            *missing = true;
            *why = name + " is missing";
        } else {
            *why = name + " can't be read: " + std::strerror(errno);
        }
        return false;
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        *why = name + " is not a plain file";
        return false;
    }
    if (st.st_size > kRoundtripMaxBytes) {
        ::close(fd);
        *why = name + " is over 16 KB";
        return false;
    }
    std::string s;
    char buf[4096];
    for (;;) {
        ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            const int e = errno;
            ::close(fd);
            *why = name + " can't be read: " + std::strerror(e);
            return false;
        }
        if (n == 0) break;
        s.append(buf, static_cast<size_t>(n));
        if (static_cast<long>(s.size()) > kRoundtripMaxBytes) {  // grew while read
            ::close(fd);
            *why = name + " is over 16 KB";
            return false;
        }
    }
    ::close(fd);
    *out = std::move(s);
    return true;
}

// One summary, preflight or last: its object's JSON text, or "" with the why.
std::string summary(const std::string& dir, const std::string& name, std::string* why) {
    const std::string base = dir + "/" + name;
    std::string js, txt;
    bool missing = false;
    if (!read_small(base + ".json", name + ".json", &js, why, &missing)) {
        if (missing) *why = "no run yet";
        return "";
    }
    JsonValue v;
    if (!parse_json(js, v) || !v.is_object()) {
        *why = name + ".json is not a JSON object";
        return "";
    }
    if (!read_small(base + ".txt", name + ".txt", &txt, why, &missing)) return "";

    JsonWriter w;
    w.begin_object();
    for (const char* k : {"run_id", "tier", "result", "started", "ended"}) {
        const JsonValue* x = v.get(k);
        if (x && x->type == JsonValue::Type::String) w.field(k, scrub(x->s));
        else w.field_null(k);
    }
    const JsonValue* ff = v.get("first_failure");
    w.raw("first_failure", ff && ff->is_object() ? json_text(scrubbed(*ff)) : std::string("null"));
    w.field("text", scrub_text(txt));
    w.end_object();
    return w.str();
}

// gale-roundtrip.service's ActiveState, or "" with the why.
std::string unit_state(const RoundtripConfig& c, std::string* why) {
    const RunResult r =
        run_program({c.systemctl, "show", "-p", "ActiveState", "--value", kRoundtripUnit}, c.systemctl_ms);
    if (!r.started) {
        *why = "systemctl can't be run" + (r.err.empty() ? std::string() : ": " + scrub(r.err));
        return "";
    }
    if (r.timed_out) {
        *why = "systemd did not answer within " + std::to_string(c.systemctl_ms / 1000) + " s";
        return "";
    }
    if (r.exit_code != 0) {
        std::string e = r.err.substr(0, r.err.find('\n'));
        *why = "systemctl show exited " + std::to_string(r.exit_code) + (e.empty() ? std::string() : ": " + scrub(e));
        return "";
    }
    std::string s = r.out;
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    bool good = !s.empty() && s.size() <= 32;
    for (char ch : s) good = good && ((ch >= 'a' && ch <= 'z') || ch == '-');
    if (!good) {
        *why = "systemctl show gave no state";
        return "";
    }
    return s;
}

std::string status_reply(const RoundtripConfig& c) {
    JsonWriter w;
    w.begin_object().field("ok", true).field("dir", scrub(c.dir));
    std::string uwhy;
    const std::string unit = unit_state(c, &uwhy);
    if (unit.empty()) w.field_null("unit").field("unit_why", uwhy);
    else w.field("unit", unit);
    for (const char* name : {"preflight", "last"}) {
        std::string why;
        const std::string s = summary(c.dir, name, &why);
        if (s.empty()) w.field_null(name).field(std::string(name) + "_why", scrub(why));
        else w.raw(name, s);
    }
    w.end_object();
    return w.str();
}

// dummy_load.ok from the station's steps, as `steps` reads them from the
// controller. False with the why when the steps can't be read.
bool dummy_load_ok(Core& core, bool* ok, std::string* why) {
    std::map<std::string, std::string> q{{"cmd", "steps"}};
    JsonValue v;
    const auto r = handle_steps(core, "steps", q);
    if (!r || !parse_json(*r, v) || !v.is_object()) {
        *why = "the steps gave no reply";
        return false;
    }
    const JsonValue* okv = v.get("ok");
    if (!okv || okv->type != JsonValue::Type::Bool || !okv->b) {
        const JsonValue* e = v.get("error");
        *why = e && e->type == JsonValue::Type::String && !e->s.empty() ? e->s : "the steps were refused";
        return false;
    }
    const JsonValue* st = v.get("steps");
    const JsonValue* dl = st && st->is_object() ? st->get("dummy_load") : nullptr;
    const JsonValue* dok = dl && dl->is_object() ? dl->get("ok") : nullptr;
    *ok = dok && dok->type == JsonValue::Type::Bool && dok->b;
    return true;
}

std::string dir_of(const std::string& path) {
    const size_t s = path.find_last_of('/');
    if (s == std::string::npos) return ".";
    return s == 0 ? std::string("/") : path.substr(0, s);
}

// Creates the trigger: a new file beside it, renamed onto it. Never through a
// symbolic link at the trigger path. "" when done, else the refusal.
std::string write_trigger(const std::string& trigger) {
    static std::atomic<unsigned> seq{0};
    const std::string dir = dir_of(trigger);
    struct stat st {};
    if (::stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return kRoundtripNoUnit;
    if (::lstat(trigger.c_str(), &st) == 0 && !S_ISREG(st.st_mode))
        return "the round-trip trigger " + scrub(trigger) + " is not a plain file: nothing is written";
    const std::string tmp = dir + "/.start." + std::to_string(::getpid()) + "." + std::to_string(seq++) + ".tmp";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) return std::string("the round-trip trigger can't be written: ") + std::strerror(errno);
    ::close(fd);
    if (::rename(tmp.c_str(), trigger.c_str()) != 0) {
        const int e = errno;
        ::unlink(tmp.c_str());
        return std::string("the round-trip trigger can't be written: ") + std::strerror(e);
    }
    return "";
}

std::string start_reply(Core& core, std::map<std::string, std::string>& req, bool training,
                        const RoundtripConfig& c) {
    if (req["confirm"] != "Y") return err(kRoundtripNoConfirm);
    if (training) return err(kRoundtripTraining);
    if (core.emcon()) return err(kRoundtripEmcon);
    bool dl = false;
    std::string why;
    if (!dummy_load_ok(core, &dl, &why)) return err("the dummy load's confirmation can't be read: " + scrub(why));
    if (!dl) return err(kRoundtripNotConfirmed);
    const std::string unit = unit_state(c, &why);
    if (unit.empty()) return err("the round-trip unit's state can't be read: " + why);
    if (unit == "activating" || unit == "active") return err(kRoundtripRunning);
    const std::string refused = write_trigger(c.trigger);
    if (!refused.empty()) return err(refused);
    core.note("round-trip test started by the operator (" + std::string(kRoundtripUnit) + ", trigger written)");
    JsonWriter w;
    w.begin_object().field("ok", true).field("unit", "activating").end_object();
    return w.str();
}

}  // namespace

void set_roundtrip_config(const RoundtripConfig& c) {
    std::lock_guard<std::mutex> g(g_mu);
    g_cfg = c;
}

RoundtripConfig roundtrip_config() {
    std::lock_guard<std::mutex> g(g_mu);
    return g_cfg;
}

bool is_roundtrip_call(const std::string& cmd) { return cmd == "roundtrip_status" || cmd == "roundtrip_start"; }

std::optional<std::string> handle_roundtrip(Core& core, const std::string& cmd,
                                            std::map<std::string, std::string>& req, bool training) {
    if (!is_roundtrip_call(cmd)) return std::nullopt;
    const RoundtripConfig c = roundtrip_config();
    if (cmd == "roundtrip_status") return status_reply(c);
    return start_reply(core, req, training, c);
}

}  // namespace pna
