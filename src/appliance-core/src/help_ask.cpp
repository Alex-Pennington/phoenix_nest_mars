// GUIDE's Ask: see help_ask.h.
#include "help_ask.h"

#include "json.h"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <regex>
#include <sys/socket.h>
#include <unistd.h>

namespace pna {
namespace help {

namespace {

constexpr size_t kMaxText = 1000;       // bytes of any one screen string
constexpr size_t kMaxQuestion = 2000;   // bytes of the question
constexpr size_t kMaxLines = 200;
constexpr size_t kMaxElements = 400;
constexpr size_t kMaxReply = 1 << 20;   // bytes of the runner's reply

// At most `max` bytes, cut on a character's edge.
std::string cut(std::string s, size_t max) {
    if (s.size() <= max) return s;
    s.resize(max);
    while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) s.pop_back();
    if (!s.empty() && static_cast<unsigned char>(s.back()) >= 0xC0) s.pop_back();
    return s;
}

bool str_of(const JsonValue* v, std::string* out) {
    if (!v || v->type != JsonValue::Type::String) return false;
    *out = v->s;
    return true;
}

void strings(JsonWriter& w, const char* key, const std::vector<std::string>& v) {
    w.begin_array(key);
    for (auto& s : v) w.field("", s);
    w.end_array();
}

long long now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace

std::string utc_iso(int64_t t) {
    std::time_t tt = static_cast<std::time_t>(t);
    std::tm tm{};
    gmtime_r(&tt, &tm);
    char b[32];
    std::strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &tm);
    return b;
}

std::string scrub(const std::string& s, size_t max) {
    static const std::regex freq(R"(\d+([.,]\d+)?\s*[kKMG]?[Hh][Zz]\b)");
    std::string t;
    for (unsigned char c : s) t += (c < 0x20 || c == 0x7f) ? ' ' : static_cast<char>(c);
    t = std::regex_replace(t, freq, "[x]");
    std::string out, run;
    auto flush = [&] {
        if (run.empty()) return;
        bool digit = false, letter = false;
        size_t digits = 0;
        for (unsigned char c : run) {
            if (std::isdigit(c)) digit = true, ++digits;
            if (std::isalpha(c)) letter = true;
        }
        out += (digit && (letter || digits >= 4)) ? "[x]" : run;
        run.clear();
    };
    for (unsigned char c : t) {
        if (std::isalnum(c) || c == '.' || c == '_') run += static_cast<char>(c);
        else flush(), out += static_cast<char>(c);
    }
    flush();
    return cut(out, max);
}

std::string model_name(const std::string& s, size_t max) {
    static const std::regex freq(R"(\d+([.,]\d+)?\s*[kKMG]?[Hh][Zz]\b)");
    std::string t;
    for (unsigned char c : s) t += (c < 0x20 || c == 0x7f) ? ' ' : static_cast<char>(c);
    return cut(std::regex_replace(t, freq, "[x]"), max);
}

bool build_question(const std::string& unit, int64_t now, const std::string& question, const std::string& screen_json,
                    const Facts& f, std::string* out, std::string* why, const std::string& thread, int choice) {
    auto fail = [&](const char* m) {
        if (why) *why = m;
        return false;
    };
    if (question.empty()) return fail("the question is empty");
    if (!thread.empty()) {
        if (thread.size() > 64) return fail("thread is at most 64 characters");
        for (unsigned char c : thread)
            if (!std::isalnum(c) && c != '_' && c != '-') return fail("thread is letters, digits, _ and -");
    }
    if (choice != 0 && (choice < 1 || choice > 9)) return fail("choice is 1 to 9");
    if (choice != 0 && thread.empty()) return fail("choice needs a thread");
    JsonValue sv;
    if (!parse_json(screen_json, sv) || !sv.is_object()) return fail("screen is not a JSON object");
    std::string id;
    if (!str_of(sv.get("id"), &id) || id.empty()) return fail("screen.id is a name");
    const JsonValue* lines = sv.get("lines");
    const JsonValue* elems = sv.get("elements");
    if (!lines || !lines->is_array()) return fail("screen.lines is a list");
    if (!elems || !elems->is_array()) return fail("screen.elements is a list");
    if (lines->arr.size() > kMaxLines || elems->arr.size() > kMaxElements) return fail("the screen is too large");
    std::vector<std::string> ls;
    for (auto& l : lines->arr) {
        std::string s;
        if (!str_of(&l, &s)) return fail("screen.lines holds strings");
        ls.push_back(cut(s, kMaxText));
    }
    std::vector<std::pair<std::string, std::string>> es;
    for (auto& e : elems->arr) {
        std::string tid, text;
        if (!e.is_object() || !str_of(e.get("testid"), &tid) || tid.empty() || !str_of(e.get("text"), &text))
            return fail("screen.elements holds {testid, text}");
        es.emplace_back(cut(tid, kMaxText), cut(text, kMaxText));
    }

    JsonWriter w;
    w.begin_object()
        .field("version", "1")
        .field("unit", unit)
        .field("asked_at", utc_iso(now))
        .field("question", cut(question, kMaxQuestion));
    if (!thread.empty()) w.field("thread", thread);
    if (choice != 0) w.field("choice", choice);
    w.begin_object("screen").field("id", cut(id, kMaxText));
    strings(w, "lines", ls);
    w.begin_array("elements");
    for (auto& e : es) w.begin_object().field("testid", e.first).field("text", e.second).end_object();
    w.end_array().end_object();
    w.begin_object("station")
        .field("build", f.build)
        .field("version", f.version)
        .field("profile", f.profile)
        .field("language", f.language);
    strings(w, "services", f.services);
    w.field("emcon", f.emcon);
    strings(w, "radios", f.radios);
    strings(w, "receivers", f.receivers);
    strings(w, "errors", f.errors);
    w.end_object().end_object();
    *out = w.str();
    return true;
}

bool parse_runner(const std::string& addr, std::string* host, int* port) {
    size_t c = addr.rfind(':');
    if (c == std::string::npos || c == 0 || c + 1 >= addr.size()) return false;
    for (size_t i = c + 1; i < addr.size(); ++i)
        if (!std::isdigit(static_cast<unsigned char>(addr[i]))) return false;
    int p = 0;
    try {
        p = std::stoi(addr.substr(c + 1));
    } catch (...) {
        return false;
    }
    if (p < 1 || p > 65535) return false;
    *host = addr.substr(0, c);
    *port = p;
    return true;
}

bool post_json(const std::string& host, int port, const std::string& path, const std::string& body, int timeout_ms,
               int* status, std::string* reply, std::string* why) {
    auto fail = [&](const std::string& m) {
        if (why) *why = m;
        return false;
    };
    const long long end = now_ms() + timeout_ms;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<uint16_t>(port));
    if (inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1) return fail("the runner's host is an IPv4 address");
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return fail("no socket");
    struct Close {
        int fd;
        ~Close() { ::close(fd); }
    } closer{fd};
    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
    auto wait = [&](short ev) {
        long long left = end - now_ms();
        if (left <= 0) return false;
        pollfd p{fd, ev, 0};
        int r;
        do r = ::poll(&p, 1, static_cast<int>(left));
        while (r < 0 && errno == EINTR);
        return r > 0;
    };
    if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        if (errno != EINPROGRESS) return fail("not connected");
        if (!wait(POLLOUT)) return fail("no connection in time");
        int err = 0;
        socklen_t len = sizeof err;
        ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
        if (err) return fail("not connected");
    }
    const std::string req = "POST " + path + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
                            "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) +
                            "\r\nConnection: close\r\n\r\n" + body;
    for (size_t sent = 0; sent < req.size();) {
        if (!wait(POLLOUT)) return fail("not sent in time");
        ssize_t n = ::send(fd, req.data() + sent, req.size() - sent, MSG_NOSIGNAL);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
        if (n <= 0) return fail("not sent");
        sent += static_cast<size_t>(n);
    }
    std::string raw;
    for (;;) {
        if (!wait(POLLIN)) return fail("no answer in time");
        char buf[4096];
        ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
        if (n <= 0) break;
        raw.append(buf, static_cast<size_t>(n));
        if (raw.size() > kMaxReply) return fail("the answer is too large");
    }
    if (raw.compare(0, 5, "HTTP/") != 0) return fail("not an HTTP answer");
    size_t sp = raw.find(' ');
    size_t hdr = raw.find("\r\n\r\n");
    if (sp == std::string::npos || hdr == std::string::npos) return fail("not a whole HTTP answer");
    try {
        *status = std::stoi(raw.substr(sp + 1, 3));
    } catch (...) {
        return fail("not an HTTP status");
    }
    *reply = raw.substr(hdr + 4);
    return true;
}

std::string answer_reply(bool got, int http_status, const std::string& body) {
    auto bare = [](const char* status) {
        JsonWriter w;
        w.begin_object().field("ok", true).field("status", status);
        w.begin_array("lines").end_array().end_object();
        return w.str();
    };
    if (!got) return bare("not-reachable");
    if (http_status >= 400 && http_status < 500) return bare("refused");
    JsonValue v;
    const JsonValue* st = nullptr;
    const JsonValue* ls = nullptr;
    if (http_status != 200 || !parse_json(body, v) || !v.is_object() || !(st = v.get("status")) ||
        st->type != JsonValue::Type::String ||
        (st->s != "answered" && st->s != "not-reachable" && st->s != "refused") || !(ls = v.get("lines")) ||
        !ls->is_array())
        return bare("not-reachable");
    JsonWriter w;
    w.begin_object().field("ok", true);
    for (auto& kv : v.obj)
        if (kv.first != "ok" && kv.first != "error") w.raw(kv.first, json_text(kv.second));
    w.end_object();
    return w.str();
}

}  // namespace help
}  // namespace pna
