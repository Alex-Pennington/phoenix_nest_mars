// The station's steps through the station controller (docs/api.md, "Steps";
// Network management): steps, step_prepare, step_confirm, step_cancel. A step
// reaches the controller only from an operator's act: prepare, then confirm
// with Y and the typed answer, on the connection that prepared it. The token
// never leaves the core; a wrong answer spends it; nothing is sent by itself;
// training sends nothing. Against a fake controller only. Every label, call
// and value here is made up.
#include "../src/api_key.h"
#include "../src/api_steps.h"
#include "../src/gale_key.h"
#include "../src/net.h"
#include "../src/web_server.h"
#include "radio_calls_fixture.h"

#include <atomic>
#include <fstream>
#include <chrono>
#include <thread>

using namespace rc;

namespace {

const std::string kToken = "TOKEN-never-shown-0123";
// The clear's own token (it holds kToken, so a check for kToken finds it too).
const std::string kClearToken = kToken + "-CLEAR";

// The controller's local socket, as GaleKey reaches it.
class FakeController : public pna::GaleKeyLink {
public:
    std::map<std::string, std::string> replies;  // by cmd; the default for each is below
    bool answer = true;
    std::atomic<int> hold_step_ms{0};  // a `step` answered only after this long (a key running)
    pna::GaleKeyReply call(const std::string& request) override { return reply(request, 5000); }
    pna::GaleKeyReply call_within(const std::string& request, int timeout_ms) override {
        return reply(request, timeout_ms);
    }
    std::string where() const override { return "fake"; }
    std::vector<std::string> got() {
        std::lock_guard<std::mutex> g(mu);
        return got_;
    }
    std::vector<int> timeouts() {
        std::lock_guard<std::mutex> g(mu);
        return timeouts_;
    }
    int count(const std::string& cmd) {
        int n = 0;
        for (auto& r : got())
            if (contains(r, "\"cmd\":\"" + cmd + "\"")) ++n;
        return n;
    }
    // The last request and its timeout; "" and -1 when none came.
    std::string last_got() {
        auto g = got();
        return g.empty() ? std::string() : g.back();
    }
    int last_timeout() {
        auto t = timeouts();
        return t.empty() ? -1 : t.back();
    }
    int step_calls() { return count("steps") + count("step_prepare") + count("step") + count("step_cancel"); }
    void clear() {
        std::lock_guard<std::mutex> g(mu);
        got_.clear();
        timeouts_.clear();
    }

private:
    std::mutex mu;
    std::vector<std::string> got_;
    std::vector<int> timeouts_;
    pna::GaleKeyReply reply(const std::string& request, int timeout_ms) {
        pna::JsonValue q;
        pna::parse_json(request, q);
        const std::string cmd = str(q, "cmd");
        {
            std::lock_guard<std::mutex> g(mu);
            got_.push_back(request);
            timeouts_.push_back(timeout_ms);
        }
        pna::GaleKeyReply r;
        r.reached = true;
        if (cmd == "step" && hold_step_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(hold_step_ms.load()));
        if (!answer) {
            r.reason = "the controller didn't answer within " + std::to_string(timeout_ms) + " ms";
            return r;
        }
        std::string body;
        if (replies.count(cmd)) body = replies[cmd];
        else if (cmd == "status") body = R"({"ok":true})";
        else if (cmd == "step_cancel") body = R"({"ok":true,"released":true})";
        else if (cmd == "step_prepare") body = prepare_reply(str(q, "step"), str(q, "service"), str(q, "channel"), 120, item_of(q));
        else body = R"({"ok":false,"reason":"unknown cmd"})";
        r.answered = pna::parse_json(body, r.body);
        auto ok = r.body.get("ok");
        r.ok = ok && ok->type == pna::JsonValue::Type::Bool && ok->b;
        auto ex = r.body.get("exit");
        if (ex && ex->type == pna::JsonValue::Type::Number) r.exit = static_cast<int>(ex->n);
        r.reason = str(r.body, "reason");
        return r;
    }

public:
    // The controller's prepare reply (station-controller.md, "Local requests: the steps").
    // The bench item's fields of a prepare, as the controller echoes them in
    // its summary: ",\"item_shape\":...", or "" for none.
    static std::string item_of(const pna::JsonValue& q) {
        std::string out;
        for (auto& [k, v] : q.obj)
            if (k.rfind("item_", 0) == 0) out += ",\"" + k + "\":" + pna::json_text(v);
        return out;
    }
    static std::string prepare_reply(const std::string& step, const std::string& service, std::string channel,
                                     int expires_s = 120, const std::string& item = "") {
        if (channel.empty()) channel = "PRAC-SEND";
        const bool keys = step == "bench" || step == "first_on_air";
        const std::string phrase = step == "dummy_load"         ? "DUMMY LOAD"
                                   : step == "dummy_load_clear" ? "CLEAR"
                                   : step == "ptt_line"         ? "IT KEYED"
                                   : step == "bench"            ? "y"
                                   : step == "ale_answer"       ? "ALE ANSWER"
                                                                : "ON AIR";
        const std::string what = contains(item, "\"item_shape\":\"sweep\"")
                                     ? "a 300-3000 Hz sweep, 20 s"
                                     : contains(item, "\"item_shape\":\"stairs\"")
                                           ? "a 1000 Hz tone in 2 dB steps from -30 to -6 dBFS"
                                           : "a 1000 Hz tone for 5 s";
        const std::string question = step == "bench" ? "This keys the radio into the dummy load: " + what + " on " +
                                                           channel + " (" + service + "), PTT rts."
                                     : step == "dummy_load_clear" ? "Clear the DUMMY LOAD confirmation? Type CLEAR"
                                     : step == "ale_answer"
                                         ? "Answer ALE calls to this station's own address, under automatic control, until "
                                           "the run ends or it is turned off."
                                         : "The step's question.";
        const std::string token = step == "dummy_load_clear" ? kClearToken : kToken;
        std::string confirm = R"({"kind":")" + std::string(keys ? (step == "bench" ? "bench" : "first") : "step") +
                              R"(","step":")" + step + R"(","question":")" + question + R"(","phrase":")" + phrase + "\"";
        if (keys)
            confirm += R"(,"service":")" + service + R"(","channel":")" + channel +
                       R"(","ptt":"rts","tone_hz":1000,"tone_s":5,"dial_hz":1111000)" + item;
        // ale_answer is for one service; a ptt or tone the controller gives is not shown.
        if (step == "ale_answer") confirm += R"(,"service":")" + service + R"(","ptt":"rts","tone_hz":1000)";
        confirm += "}";
        return R"({"ok":true,"exit":0,"step":")" + step + R"(","token":")" + token + R"(","expires_s":)" +
               std::to_string(expires_s) + R"(,"question":")" + question + R"(","phrase":")" + phrase +
               R"(","confirm":)" + confirm + "}";
    }
};

std::string err_of(const pna::JsonValue& v) { return str(v, "error"); }

// A WebSocket client on the core's web port (as gale-web is).
struct Ws {
    int fd = -1;
    std::string buf;
};
Ws ws_open(uint16_t port) {
    Ws w;
    w.fd = pna::tcp_connect("127.0.0.1", port, 2000);
    pna::send_all(w.fd, "GET /ws HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) +
                            "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
                            "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nOrigin: http://127.0.0.1:" +
                            std::to_string(port) + "\r\n\r\n");
    auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (w.buf.find("\r\n\r\n") == std::string::npos && std::chrono::steady_clock::now() < until)
        if (pna::wait_readable(w.fd, 200) == 1 && pna::read_some(w.fd, w.buf) <= 0) break;
    size_t e = w.buf.find("\r\n\r\n");
    if (e != std::string::npos) w.buf.erase(0, e + 4);
    return w;
}
void ws_send(Ws& w, const std::string& text) { pna::send_all(w.fd, pna::web::make_client_frame(1, text)); }
// One text frame's payload, or "" when none came within timeout_ms (replies here are short).
std::string ws_read(Ws& w, int timeout_ms) {
    auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        if (w.buf.size() >= 2) {
            uint64_t len = static_cast<unsigned char>(w.buf[1]) & 0x7f;
            size_t at = 2;
            bool have = len < 127;
            if (len == 126) {
                have = w.buf.size() >= 4;
                if (have) len = (static_cast<unsigned char>(w.buf[2]) << 8) | static_cast<unsigned char>(w.buf[3]);
                at = 4;
            }
            if (have && w.buf.size() >= at + len) {
                std::string p = w.buf.substr(at, len);
                w.buf.erase(0, at + len);
                return p;
            }
        }
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now());
        if (left.count() <= 0) return "";
        if (pna::wait_readable(w.fd, static_cast<int>(left.count())) != 1 || pna::read_some(w.fd, w.buf) <= 0)
            return "";
    }
}

struct Clock {
    std::atomic<double> t{1000.0};
    void add(double s) { t = t.load() + s; }
};

}  // namespace

int main() {
    pna::KeyConnection main_conn;  // the kiosk's connection, as the API server makes one per connection
    Scratch s("pna_steps");
    auto core = make_core(s.dir, "STA-A");
    core->start();

    // ---- No station controller set up: ok false with why; nothing taken.
    {
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"steps"})"));
        CHECK(!okv(v) && contains(str(v, "why"), "controller-socket"));
        v = parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load"})"));
        CHECK(!okv(v) && contains(err_of(v), "controller-socket"));
    }

    auto ctl = std::make_shared<FakeController>();
    auto gk = std::make_shared<pna::GaleKey>(ctl, (s.dir / "outbox").string());
    Clock clock;
    gk->set_clock([&clock] { return clock.t.load(); });
    core->set_gale_key(gk);

    // ---- Nothing is sent by itself: status, key_status and time send no step.
    {
        api(*core, R"({"cmd":"status"})");
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(ctl->step_calls() == 0);
    }

    // ---- steps: the controller's reply as is, less any call or frequency.
    {
        ctl->replies["steps"] =
            R"({"ok":true,"ptt":"rts","dummy_load":{"ok":true,"why":"","written":"2099-12-31T15:00:00Z","age_s":600,)"
            R"("left_s":3000,"attested":"agent"},"bench":{"ok":true,"why":"","at":"2099-12-31T15:02:00Z","age_s":480,)"
            R"("ptt":"rts","service":"amateur","channel":"PRAC-SEND","result":"keyed","keyed_s":5.4,"unkey":"sent",)"
            R"("dial_hz":1111000,"frequency":"1.111 MHz"},"ptt_line":{"ok":false,"why":"the bench key on 1.111 MHz is old",)"
            R"("written":null,"ptt":null,"attested":null},"first_on_air":{"ok":false,"why":"STA-A has no PTT_CONFIRMED",)"
            R"("written":null,"attested":null,"id_call":"STA-A"},"next":"ptt_line",)"
            R"("held":{"step":"bench","claim":"C-1a2b","service":"amateur","channel":"PRAC-SEND","state":"prepared","left_s":95}})";
        std::string r = api(*core, R"({"cmd":"steps"})");
        pna::JsonValue v = parsed(r);
        const pna::JsonValue& st = sub(v, "steps");
        CHECK(okv(v) && okv(st) && str(st, "next") == "ptt_line" && str(st, "ptt") == "rts");
        CHECK(str(sub(st, "bench"), "result") == "keyed" && nm(sub(st, "bench"), "keyed_s") == 5.4);
        CHECK(contains(r, "\"keyed_s\":5.4,") || contains(r, "\"keyed_s\":5.4}"));
        CHECK(str(sub(st, "held"), "claim") == "C-1a2b" && nm(sub(st, "held"), "left_s") == 95);
        CHECK(str(sub(st, "dummy_load"), "attested") == "agent" && nm(sub(st, "dummy_load"), "left_s") == 3000);
        // No dial, no frequency, no call.
        CHECK(!contains(r, "dial_hz") && !contains(r, "1111000") && !contains(r, "MHz") && !contains(r, "frequency\""));
        CHECK(!contains(r, "STA-A") && !contains(r, "id_call"));
        CHECK(has(sub(st, "ptt_line"), "why") && has(sub(st, "first_on_air"), "why"));
        CHECK(ctl->count("steps") == 1 && ctl->last_timeout() == pna::kStepsReadMs);
        CHECK(ctl->step_calls() == 1);  // a read sends nothing else
        ctl->replies.erase("steps");
    }

    // ---- Times are never frequencies: gale-key's ISO 8601 times, with
    // milliseconds, without a fraction, with an offset, pass unchanged; a
    // frequency in text is still replaced; "N Hz tone" still passes.
    {
        const std::string ms1 = "2026-11-29T16:52:07.123Z", ms2 = "2026-11-29T16:53:41.007Z",
                          ms3 = "2026-11-29T16:55:00.5Z", plain = "2026-11-29T16:52:07Z",
                          offset = "2026-11-29T11:52:07.123-05:00", minutes = "2026-11-29T16:52+00:00";
        ctl->replies["steps"] =
            R"({"ok":true,"ptt":"rts","dummy_load":{"ok":true,"why":"","written":")" + plain + R"(","age_s":1,"left_s":3599,"attested":"agent"},)"
            R"("bench":{"ok":true,"why":"","at":")" + ms1 + R"(","age_s":1,"ptt":"rts","service":"amateur","channel":"PRAC-SEND","result":"keyed","keyed_s":5.4,"unkey":"sent"},)"
            R"("ptt_line":{"ok":true,"why":"","written":")" + ms2 + R"(","ptt":"rts","attested":"agent"},)"
            R"("first_on_air":{"ok":true,"why":"since )" + offset + R"(","written":")" + ms3 + R"(","attested":"agent"},)"
            R"("t_minutes":")" + minutes + R"(","f1":"on 7.0715 MHz","f2":"on 7071.5 kHz","f3":"on 7071500 Hz",)"
            R"("f4":"the 1000 Hz tone ran whole","f5":"bench key at )" + ms1 + R"( on 7.0715 MHz","next":null,"held":null})";
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"steps"})"));
        const pna::JsonValue& st = sub(v, "steps");
        CHECK(okv(v) && str(sub(st, "bench"), "at") == ms1);
        CHECK(str(sub(st, "ptt_line"), "written") == ms2);
        CHECK(str(sub(st, "first_on_air"), "written") == ms3);
        CHECK(str(sub(st, "dummy_load"), "written") == plain);
        CHECK(str(sub(st, "first_on_air"), "why") == "since " + offset);
        CHECK(str(st, "t_minutes") == minutes);
        const std::string hidden = "(gale-key's text named a frequency; not shown)";
        CHECK(str(st, "f1") == hidden && str(st, "f2") == hidden && str(st, "f3") == hidden);
        CHECK(str(st, "f5") == hidden);  // a time beside a frequency hides nothing of the frequency
        CHECK(str(st, "f4") == "the 1000 Hz tone ran whole");
        ctl->replies.erase("steps");
    }

    // ---- steps refused (a radio that keys itself, no gale-key): the
    // controller's reason in error, channels_reload's shape, nothing nested.
    {
        ctl->replies["steps"] = R"({"ok":false,"exit":2,"reason":"the radio is a radio head: it keys itself, and no gale-key keys it"})";
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"steps"})"));
        CHECK(!okv(v) && err_of(v) == "the station controller: the radio is a radio head: it keys itself, and no gale-key keys it");
        CHECK(!has(v, "steps"));
        // steps silent: isn't answering, with its why.
        ctl->answer = false;
        v = parsed(api(*core, R"({"cmd":"steps"})"));
        CHECK(!okv(v) && err_of(v).rfind("the station controller isn't answering: ", 0) == 0 &&
              contains(err_of(v), "didn't answer") && !has(v, "steps"));
        ctl->answer = true;
        ctl->replies.erase("steps");
    }

    // ---- No step without a prepare; the core checks before it sends.
    ctl->clear();
    {
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":"SP-0000000000000000","answer":"y","confirm":"Y"})"));
        CHECK(!okv(v) && contains(err_of(v), "no such"));
        v = parsed(api(*core, R"({"cmd":"step_confirm","answer":"y","confirm":"Y"})"));
        CHECK(!okv(v) && contains(err_of(v), "prepare_id"));
        v = parsed(api(*core, R"({"cmd":"step_prepare","step":"tune"})"));
        CHECK(!okv(v) && err_of(v) == "step is dummy_load, dummy_load_clear, bench, ptt_line, first_on_air or ale_answer");
        // Near the clear's name is still not a step.
        for (const char* q : {R"({"cmd":"step_prepare","step":"dummy_load_clearx"})",
                              R"({"cmd":"step_prepare","step":"DUMMY_LOAD_CLEAR"})",
                              R"({"cmd":"step_prepare","step":"clear"})", R"({"cmd":"step_prepare","step":"dummy_load_"})",
                              R"({"cmd":"step_prepare"})"}) {
            v = parsed(api(*core, q));
            CHECK(!okv(v) && err_of(v) == "step is dummy_load, dummy_load_clear, bench, ptt_line, first_on_air or ale_answer");
        }
        v = parsed(api(*core, R"({"cmd":"step_prepare","step":"bench"})"));
        CHECK(!okv(v) && contains(err_of(v), "(service)"));
        v = parsed(api(*core, R"({"cmd":"step_prepare","step":"first_on_air"})"));
        CHECK(!okv(v) && contains(err_of(v), "(service)"));
        // ale_answer is for one service: refused without one, nothing sent.
        v = parsed(api(*core, R"({"cmd":"step_prepare","step":"ale_answer"})"));
        CHECK(!okv(v) && err_of(v) == "give the service the ALE answer is for (service)");
        v = parsed(api(*core, R"({"cmd":"step_prepare","step":"ale_answer","service":""})"));
        CHECK(!okv(v) && contains(err_of(v), "(service)"));
        // Near its name is still not a step.
        for (const char* q : {R"({"cmd":"step_prepare","step":"ale","service":"amateur"})",
                              R"({"cmd":"step_prepare","step":"ALE_ANSWER","service":"amateur"})",
                              R"({"cmd":"step_prepare","step":"ale_answerx","service":"amateur"})"}) {
            v = parsed(api(*core, q));
            CHECK(!okv(v) && err_of(v) == "step is dummy_load, dummy_load_clear, bench, ptt_line, first_on_air or ale_answer");
        }
        CHECK(ctl->step_calls() == 0);
    }

    // ---- A prepare: the token stays in the core; the summary for the screen.
    std::string pid;
    {
        std::string r = api(*core, R"({"cmd":"step_prepare","step":"bench","service":"amateur"})");
        pna::JsonValue v = parsed(r);
        pid = str(v, "prepare_id");
        CHECK(okv(v) && pid.rfind("SP-", 0) == 0 && nm(v, "expires_s") == 120);
        const pna::JsonValue& c = sub(v, "confirm");
        CHECK(str(c, "kind") == "step" && str(c, "step") == "bench" && str(c, "phrase") == "y");
        CHECK(str(c, "service") == "amateur" && str(c, "channel") == "PRAC-SEND" && str(c, "ptt") == "rts");
        CHECK(nm(c, "tone_hz") == 1000 && nm(c, "tone_s") == 5);
        CHECK(contains(str(c, "question"), "1000 Hz tone") && contains(str(c, "question"), "PRAC-SEND"));
        CHECK(!contains(r, kToken) && !contains(r, "token") && !contains(r, "dial_hz") && !contains(r, "1111000"));
        auto g = ctl->got();
        CHECK(g.size() == 1 && g[0] == R"({"cmd":"step_prepare","step":"bench","service":"amateur"})");
        CHECK(ctl->last_timeout() == pna::kStepPrepareMs);
    }

    // ---- The gate: Y, not too soon, the same connection, the right answer.
    ctl->clear();
    {
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"y"})"));
        CHECK(!okv(v) && contains(err_of(v), "confirm=Y") && contains(err_of(v), "still held"));
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"y","confirm":"Y"})"));
        CHECK(!okv(v) && contains(err_of(v), "too soon"));
        clock.add(1);
        // key_confirm never takes a step's dialog, and key_cancel never drops one.
        v = parsed(api(*core, R"({"cmd":"key_confirm","prepare_id":")" + pid + R"(","confirm":"Y"})"));
        CHECK(!okv(v) && contains(err_of(v), "step_confirm"));
        v = parsed(api(*core, R"({"cmd":"key_cancel","prepare_id":")" + pid + R"("})"));
        CHECK(okv(v) && !bl(v, "dropped"));
        // Another connection: refused, and still held here.
        std::string other;
        std::thread t([&] {
            pna::KeyConnection c2;
            other = api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"y","confirm":"Y"})");
        });
        t.join();
        CHECK(!okv(parsed(other)) && contains(err_of(parsed(other)), "another connection"));
        std::thread t2([&] {
            pna::KeyConnection c2;
            other = api(*core, R"({"cmd":"step_cancel","prepare_id":")" + pid + R"("})");
        });
        t2.join();
        CHECK(!okv(parsed(other)) && contains(err_of(parsed(other)), "another connection"));
        CHECK(ctl->step_calls() == 0);
        CHECK(gk->held_step(pid) == "bench");
        // EMCON: a step that keys is refused, still held, nothing sent.
        CHECK(okv(parsed(api(*core, R"({"cmd":"emcon","on":"Y"})"))));
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"y","confirm":"Y"})"));
        CHECK(!okv(v) && contains(err_of(v), "EMCON") && gk->held_step(pid) == "bench");
        v = parsed(api(*core, R"({"cmd":"step_prepare","step":"first_on_air","service":"amateur"})"));
        CHECK(!okv(v) && contains(err_of(v), "EMCON"));
        CHECK(okv(parsed(api(*core, R"({"cmd":"emcon","on":"N"})"))));
        CHECK(ctl->step_calls() == 0);
        // A wrong answer: refused, the token spent, the claim released, nothing keyed.
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"Y","confirm":"Y"})"));
        CHECK(!okv(v) && contains(err_of(v), "is not y") && contains(err_of(v), "spent"));
        CHECK(ctl->count("step") == 0 && ctl->count("step_cancel") == 1);
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"y","confirm":"Y"})"));
        CHECK(!okv(v) && contains(err_of(v), "no such"));
        CHECK(ctl->count("step") == 0);
    }

    // ---- The act: the token and the typed answer go down; the key's result comes up.
    ctl->clear();
    {
        pid = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"bench","service":"amateur","channel":"PRAC-TWO"})")),
                  "prepare_id");
        CHECK(!pid.empty());
        CHECK(ctl->last_got() == R"({"cmd":"step_prepare","step":"bench","service":"amateur","channel":"PRAC-TWO"})");
        clock.add(1);
        ctl->replies["step"] = R"({"ok":true,"exit":0,"reason":"","keyed":true,"keyed_s":5.4,"id_sent":false,)"
                               R"("unkey":"sent","sha256":"ab","dial_hz":1111000})";
        std::string r = api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"y","confirm":"Y"})");
        pna::JsonValue v = parsed(r);
        CHECK(okv(v) && str(v, "step") == "bench" && bl(v, "keyed") && nm(v, "keyed_s") == 5.4 &&
              str(v, "unkey") == "sent" && nm(v, "exit") == 0);
        CHECK(!contains(r, kToken) && !contains(r, "dial_hz") && !has(v, "marker"));
        CHECK(ctl->last_got() ==
              R"({"cmd":"step","step":"bench","token":")" + kToken + R"(","phrase":"y"})");
        CHECK(ctl->last_timeout() == pna::kStepKeyMs);
        // Spent: the same prepare_id never goes down twice.
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"y","confirm":"Y"})"));
        CHECK(!okv(v) && ctl->count("step") == 1);
        ctl->replies.erase("step");
    }

    // ---- The bench item: a sweep or a level staircase in place of the tone,
    // as flat item_* fields. Checked in the core, each default filled in, all
    // sent with the prepare; the summary echoes it, and the question names it.
    ctl->clear();
    {
        // A sweep, every field its default.
        std::string r = api(*core, R"({"cmd":"step_prepare","step":"bench","service":"amateur","item_shape":"sweep"})");
        pna::JsonValue v = parsed(r);
        CHECK(okv(v));
        CHECK(ctl->last_got() == R"({"cmd":"step_prepare","step":"bench","service":"amateur","item_shape":"sweep",)"
                                 R"("item_f0_hz":300,"item_f1_hz":3000,"item_s":20,"item_level_dbfs":-10})");
        const pna::JsonValue& c = sub(v, "confirm");
        CHECK(str(c, "item_shape") == "sweep" && nm(c, "item_f0_hz") == 300 && nm(c, "item_f1_hz") == 3000 &&
              nm(c, "item_s") == 20 && nm(c, "item_level_dbfs") == -10);
        CHECK(contains(str(c, "question"), "a 300-3000 Hz sweep, 20 s") && contains(str(c, "question"), "PRAC-SEND"));
        CHECK(!contains(r, kToken) && !contains(r, "dial_hz") && !contains(r, "1111000"));
        // The key goes down as any bench key: the token binds the item at the controller.
        pid = str(v, "prepare_id");
        clock.add(1);
        ctl->replies["step"] = R"({"ok":true,"exit":0,"reason":"","keyed":true,"keyed_s":20.4,"unkey":"sent"})";
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"y","confirm":"Y"})"));
        CHECK(okv(v) && nm(v, "keyed_s") == 20.4);
        CHECK(ctl->last_got() == R"({"cmd":"step","step":"bench","token":")" + kToken + R"(","phrase":"y"})");
        ctl->replies.erase("step");

        // A staircase, fields as numbers or as quoted numbers; the rest default.
        ctl->clear();
        r = api(*core, R"({"cmd":"step_prepare","step":"bench","service":"amateur","item_shape":"stairs",)"
                       R"("item_from_dbfs":-20,"item_step_db":"1.5","item_stair_s":0.5})");
        v = parsed(r);
        CHECK(okv(v));
        CHECK(ctl->last_got() == R"({"cmd":"step_prepare","step":"bench","service":"amateur","item_shape":"stairs",)"
                                 R"("item_tone_hz":1000,"item_from_dbfs":-20,"item_to_dbfs":-6,"item_step_db":1.5,"item_stair_s":0.5})");
        const pna::JsonValue& c2 = sub(v, "confirm");
        CHECK(str(c2, "item_shape") == "stairs" && nm(c2, "item_tone_hz") == 1000 && nm(c2, "item_step_db") == 1.5 &&
              nm(c2, "item_stair_s") == 0.5 && nm(c2, "item_from_dbfs") == -20 && nm(c2, "item_to_dbfs") == -6);
        CHECK(contains(str(c2, "question"), "a 1000 Hz tone in 2 dB steps from -30 to -6 dBFS"));
        CHECK(okv(parsed(api(*core, R"({"cmd":"step_cancel","prepare_id":")" + str(v, "prepare_id") + R"("})"))));

        // item_shape tone, and no item at all: byte for byte today's prepare and summary.
        ctl->clear();
        const std::string plain = api(*core, R"({"cmd":"step_prepare","step":"bench","service":"amateur"})");
        const std::string plain_got = ctl->last_got();
        const std::string tone =
            api(*core, R"({"cmd":"step_prepare","step":"bench","service":"amateur","item_shape":"tone"})");
        CHECK(ctl->last_got() == plain_got && plain_got == R"({"cmd":"step_prepare","step":"bench","service":"amateur"})");
        CHECK(sub(parsed(tone), "confirm").obj.size() == sub(parsed(plain), "confirm").obj.size());
        CHECK(!contains(plain, "item_") && !contains(tone, "item_"));
        CHECK(okv(parsed(api(*core, R"({"cmd":"step_cancel","prepare_id":")" + str(parsed(tone), "prepare_id") + R"("})"))));

        // Refused in the core, nothing sent.
        ctl->clear();
        const std::string head = R"({"cmd":"step_prepare","step":"bench","service":"amateur",)";
        const std::vector<std::pair<std::string, std::string>> refusals = {
            {R"({"cmd":"step_prepare","step":"first_on_air","service":"amateur","item_shape":"sweep"})", "bench step only"},
            {R"({"cmd":"step_prepare","step":"dummy_load","item_shape":"sweep"})", "bench step only"},
            {head + R"("item_f0_hz":400})", "give item_shape"},
            {head + R"("item_shape":"chirp"})", "tone, sweep or stairs"},
            {head + R"("item_shape":"sweep","item_tone_hz":1000})", "no field item_tone_hz"},
            {head + R"("item_shape":"tone","item_s":3})", "no field item_s"},
            {head + R"("item_shape":"sweep","item_f0_hz":"low"})", "item_f0_hz is a number"},
            {head + R"("item_shape":"sweep","item_f0_hz":299})", "item_f0_hz is 300 to 3000"},
            {head + R"("item_shape":"sweep","item_f1_hz":3001})", "item_f1_hz is 300 to 3000"},
            {head + R"("item_shape":"sweep","item_f0_hz":2000,"item_f1_hz":2000})", "below item_f1_hz"},
            {head + R"("item_shape":"sweep","item_level_dbfs":-5})", "never above -6"},
            {head + R"("item_shape":"sweep","item_level_dbfs":-31})", "item_level_dbfs is -30 to -6"},
            {head + R"("item_shape":"sweep","item_s":0})", "item_s is more than 0"},
            {head + R"("item_shape":"stairs","item_tone_hz":3500})", "item_tone_hz is 300 to 3000"},
            {head + R"("item_shape":"stairs","item_to_dbfs":-5.9})", "item_to_dbfs is -30 to -6"},
            {head + R"("item_shape":"stairs","item_from_dbfs":-10,"item_to_dbfs":-20})", "at most item_to_dbfs"},
            {head + R"("item_shape":"stairs","item_step_db":0})", "item_step_db is more than 0"},
            {head + R"("item_shape":"stairs","item_stair_s":-1})", "item_stair_s is more than 0"},
            // The service's longest key (the fixture's amateur table: 30 s).
            {head + R"("item_shape":"sweep","item_s":30.5})", "over amateur's longest key (30 s)"},
            {head + R"("item_shape":"stairs","item_stair_s":3})", "keys for 39 s, over amateur's longest key"},
        };
        for (auto& [q, want] : refusals) {
            v = parsed(api(*core, q));
            const bool fine = !okv(v) && contains(err_of(v), want) && contains(err_of(v), "nothing sent");
            if (!fine) std::printf("item refusal: %s -> %s\n", q.c_str(), err_of(v).c_str());
            CHECK(fine);
        }
        CHECK(ctl->step_calls() == 0);
        // A table whose longest key is over the step's own 160 s: the step's cap holds.
        {
            std::ifstream f(test_services_source_dir() + "/amateur.json");
            std::string t((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            const std::string was = "\"max_key_s\": 30,";
            const size_t at = t.find(was);
            CHECK(at != std::string::npos);
            if (at != std::string::npos) t.replace(at, was.size(), "\"max_key_s\": 600,");
            std::vector<std::string> refused;
            core->set_services(pna::Services::from_texts({{"amateur", t}}, &refused));
            CHECK(refused.empty());
            v = parsed(api(*core, head + R"("item_shape":"sweep","item_s":161})"));
            CHECK(!okv(v) && contains(err_of(v), "keys for 161 s, over the step's 160 s") &&
                  contains(err_of(v), "nothing sent"));
            v = parsed(api(*core, head + R"("item_shape":"sweep","item_s":160})"));
            CHECK(okv(v) && ctl->count("step_prepare") == 1);
            CHECK(okv(parsed(api(*core, R"({"cmd":"step_cancel","prepare_id":")" + str(v, "prepare_id") + R"("})"))));
            core->set_services(test_services());
            ctl->clear();
        }
        // At the service's longest key exactly: sent.
        v = parsed(api(*core, head + R"("item_shape":"sweep","item_s":30})"));
        CHECK(okv(v) && ctl->count("step_prepare") == 1);
        CHECK(okv(parsed(api(*core, R"({"cmd":"step_cancel","prepare_id":")" + str(v, "prepare_id") + R"("})"))));

        // A summary that does not echo the item asked for is not held; the claim is released.
        ctl->clear();
        ctl->replies["step_prepare"] = FakeController::prepare_reply("bench", "amateur", "", 120,
                                                                     R"(,"item_shape":"sweep","item_f0_hz":100,)"
                                                                     R"("item_f1_hz":3000,"item_s":20,"item_level_dbfs":-10)");
        v = parsed(api(*core, head + R"("item_shape":"sweep"})"));
        CHECK(!okv(v) && contains(err_of(v), "another item") && contains(err_of(v), "not held"));
        CHECK(ctl->count("step_cancel") == 1);
        ctl->replies["step_prepare"] = FakeController::prepare_reply("bench", "amateur", "");
        v = parsed(api(*core, head + R"("item_shape":"stairs"})"));
        CHECK(!okv(v) && contains(err_of(v), "another item") && ctl->count("step_cancel") == 2);
        ctl->replies.erase("step_prepare");

        // The question: "N-M Hz sweep" passes as "N Hz tone" does; any other frequency hides it whole.
        for (auto& [q, shows] : std::vector<std::pair<std::string, bool>>{
                 {"Key a 300-3000 Hz sweep, 20 s, at -10 dBFS.", true},
                 {"Key a 300-30000 Hz sweep.", false},
                 {"Key a 300-3000 Hz sweep on 7.0715 MHz.", false},
                 {"Key a 300-3000 Hz chirp.", false},
                 {"Key a 1000 Hz tone in 2 dB steps from -30 to -6 dBFS, 1 s each.", true},
                 // gale-key's own bench item questions, exactly as it words them.
                 {"This keys the radio into the dummy load: a 300-3000 Hz sweep for 20 s at -10 dBFS on CH 3 "
                  "(amateur), PTT rts.",
                  true},
                 {"This keys the radio into the dummy load: a 1000 Hz tone in 2 dB steps from -30 to -6 dBFS, 1 s a "
                  "step on CH 3 (amateur), PTT rts.",
                  true}}) {
            ctl->replies["step_prepare"] =
                R"({"ok":true,"token":")" + kToken + R"(","question":")" + q +
                R"(","phrase":"y","confirm":{"step":"bench","service":"amateur","channel":"PRAC-SEND"}})";
            v = parsed(api(*core, R"({"cmd":"step_prepare","step":"bench","service":"amateur"})"));
            const std::string got = str(sub(v, "confirm"), "question");
            const bool fine = okv(v) && (shows ? got == q : got == "(gale-key's text named a frequency; not shown)");
            if (!fine) std::printf("question: %s -> %s\n", q.c_str(), got.c_str());
            CHECK(fine);
            if (okv(v)) api(*core, R"({"cmd":"step_cancel","prepare_id":")" + str(v, "prepare_id") + R"("})");
        }
        ctl->replies.erase("step_prepare");

        // steps: the item's audio keys are shown; every other *_hz key is still hidden.
        ctl->replies["steps"] =
            R"({"ok":true,"bench":{"ok":true,"item_shape":"sweep","item_f0_hz":300,"item_f1_hz":3000,)"
            R"("item_tone_hz":1000,"dial_hz":1111000,"item_x_hz":5,"tone_hz":1000},"next":null,"held":null})";
        r = api(*core, R"({"cmd":"steps"})");
        const pna::JsonValue all = parsed(r);
        const pna::JsonValue& b = sub(sub(all, "steps"), "bench");
        CHECK(nm(b, "item_f0_hz") == 300 && nm(b, "item_f1_hz") == 3000 && nm(b, "item_tone_hz") == 1000 &&
              nm(b, "tone_hz") == 1000 && str(b, "item_shape") == "sweep");
        CHECK(!contains(r, "dial_hz") && !contains(r, "item_x_hz"));
        ctl->replies.erase("steps");
    }

    // ---- ale_answer: relayed with its service; the controller's question and
    // typed answer passed on unchanged; no channel, ptt or tone; keys nothing;
    // refused under EMCON, still held.
    ctl->clear();
    {
        std::string r = api(*core, R"({"cmd":"step_prepare","step":"ale_answer","service":"amateur","channel":"PRAC-TWO"})");
        pna::JsonValue v = parsed(r);
        const std::string apid = str(v, "prepare_id");
        CHECK(okv(v) && apid.rfind("SP-", 0) == 0);
        CHECK(ctl->last_got() == R"({"cmd":"step_prepare","step":"ale_answer","service":"amateur"})");
        const pna::JsonValue& c = sub(v, "confirm");
        CHECK(str(c, "kind") == "step" && str(c, "step") == "ale_answer" && str(c, "phrase") == "ALE ANSWER");
        CHECK(str(c, "question") ==
              "Answer ALE calls to this station's own address, under automatic control, until the run ends or it is "
              "turned off.");
        CHECK(str(c, "service") == "amateur" && !has(c, "channel") && !has(c, "ptt") && !has(c, "tone_hz") &&
              !has(c, "tone_s"));
        CHECK(!contains(r, kToken) && !contains(r, "token"));
        CHECK(gk->held_step(apid) == "ale_answer");
        clock.add(1);
        CHECK(okv(parsed(api(*core, R"({"cmd":"emcon","on":"Y"})"))));
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + apid + R"(","answer":"ALE ANSWER","confirm":"Y"})"));
        CHECK(!okv(v) && contains(err_of(v), "EMCON") && gk->held_step(apid) == "ale_answer");
        v = parsed(api(*core, R"({"cmd":"step_prepare","step":"ale_answer","service":"amateur"})"));
        CHECK(!okv(v) && contains(err_of(v), "EMCON"));
        CHECK(okv(parsed(api(*core, R"({"cmd":"emcon","on":"N"})"))));
        CHECK(ctl->count("step") == 0);
        const std::string before = ctl->replies.count("step") ? ctl->replies["step"] : std::string();
        ctl->replies["step"] = R"({"ok":true,"exit":0,"step":"ale_answer"})";
        r = api(*core, R"({"cmd":"step_confirm","prepare_id":")" + apid + R"(","answer":"ALE ANSWER","confirm":"Y"})");
        v = parsed(r);
        CHECK(okv(v) && str(v, "step") == "ale_answer" && !has(v, "keyed") && !contains(r, kToken));
        CHECK(ctl->last_got() == R"({"cmd":"step","step":"ale_answer","token":")" + kToken + R"(","phrase":"ALE ANSWER"})");
        CHECK(ctl->last_timeout() == pna::kStepActMs && ctl->count("step_cancel") == 0);
        // A summary naming another service is not held, and nothing is claimed to release.
        ctl->replies["step_prepare"] = FakeController::prepare_reply("ale_answer", "mars", "");
        v = parsed(api(*core, R"({"cmd":"step_prepare","step":"ale_answer","service":"amateur"})"));
        CHECK(!okv(v) && contains(err_of(v), "another service than amateur"));
        ctl->replies.erase("step_prepare");
        if (before.empty()) ctl->replies.erase("step");
        else ctl->replies["step"] = before;
    }

    // ---- first_on_air: its marker, or null with marker_why; a cut key passed on.
    ctl->clear();
    {
        pid = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"first_on_air","service":"amateur"})")), "prepare_id");
        clock.add(1);
        ctl->replies["step"] = R"({"ok":true,"exit":0,"reason":"","keyed":true,"keyed_s":5.1,"unkey":"sent",)"
                               R"("marker":null,"marker_why":"the approver did not answer"})";
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"ON AIR","confirm":"Y"})"));
        CHECK(okv(v) && has(v, "marker") && sub(v, "marker").type == pna::JsonValue::Type::Null &&
              str(v, "marker_why") == "the approver did not answer");
        pid = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"bench","service":"amateur"})")), "prepare_id");
        clock.add(1);
        ctl->replies["step"] = R"({"ok":false,"exit":4,"reason":"EMCON came on: the key was cut","keyed":true,"keyed_s":2.0,"unkey":"sent"})";
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"y","confirm":"Y"})"));
        CHECK(!okv(v) && err_of(v) == "the station controller: EMCON came on: the key was cut" &&
              str(v, "reason") == "EMCON came on: the key was cut" && nm(v, "exit") == 4 && bl(v, "keyed") &&
              str(v, "unkey") == "sent" && !has(v, "controller"));
        ctl->replies.erase("step");
        // step_confirm silent, for a step that keys: isn't answering, result unknown.
        pid = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"bench","service":"amateur"})")), "prepare_id");
        clock.add(1);
        ctl->answer = false;
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"y","confirm":"Y"})"));
        CHECK(!okv(v) && err_of(v).rfind("the station controller isn't answering: ", 0) == 0 &&
              contains(err_of(v), "result is unknown"));
        ctl->answer = true;
        CHECK(okv(parsed(api(*core, R"({"cmd":"step_cancel","prepare_id":")" + pid + R"("})"))));
    }

    // ---- The steps that key nothing: the marker; the act's own timeout.
    ctl->clear();
    {
        std::string r = api(*core, R"({"cmd":"step_prepare","step":"dummy_load","service":"amateur","channel":"PRAC-TWO"})");
        pid = str(parsed(r), "prepare_id");
        CHECK(okv(parsed(r)) && str(sub(parsed(r), "confirm"), "phrase") == "DUMMY LOAD");
        CHECK(!has(sub(parsed(r), "confirm"), "service"));
        CHECK(ctl->last_got() == R"({"cmd":"step_prepare","step":"dummy_load"})");  // no service for it
        clock.add(1);
        ctl->replies["step"] = R"({"ok":true,"marker":{"name":"DUMMY_LOAD_CONFIRMED","written":"2099-12-31T15:00:00Z"}})";
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"DUMMY LOAD","confirm":"Y"})"));
        CHECK(okv(v) && str(sub(v, "marker"), "name") == "DUMMY_LOAD_CONFIRMED");
        CHECK(ctl->last_timeout() == pna::kStepActMs);
        // step_confirm refused by the controller, for a step that keys nothing.
        pid = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load"})")), "prepare_id");
        clock.add(1);
        ctl->replies["step"] = R"({"ok":false,"exit":2,"reason":"the approver did not answer: nothing is written"})";
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"DUMMY LOAD","confirm":"Y"})"));
        CHECK(!okv(v) && err_of(v) == "the station controller: the approver did not answer: nothing is written" &&
              nm(v, "exit") == 2 && !has(v, "marker"));
        // ... and silent.
        pid = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load"})")), "prepare_id");
        clock.add(1);
        ctl->answer = false;
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"DUMMY LOAD","confirm":"Y"})"));
        CHECK(!okv(v) && err_of(v).rfind("the station controller isn't answering: ", 0) == 0 &&
              !contains(err_of(v), "result is unknown"));
        ctl->answer = true;
        // A wrong answer of a step that keys nothing: spent, nothing sent at all.
        ctl->clear();
        pid = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"ptt_line"})")), "prepare_id");
        clock.add(1);
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"it keyed","confirm":"Y"})"));
        CHECK(!okv(v) && contains(err_of(v), "is not IT KEYED"));
        CHECK(ctl->count("step") == 0 && ctl->count("step_cancel") == 0 && gk->held_step(pid).empty());
        ctl->replies.erase("step");
    }

    // ---- dummy_load_clear: the operator's clear of the dummy-load confirmation
    // (greybeard-ale ROADMAP 4.1 rule 8). It keys nothing, has no service, and
    // its question, typed answer and token are its own, from the controller.
    ctl->clear();
    {
        // Prepared through the controller, no service sent; the question is the controller's.
        std::string r = api(*core, R"({"cmd":"step_prepare","step":"dummy_load_clear","service":"amateur","channel":"PRAC-TWO"})");
        pna::JsonValue v = parsed(r);
        pid = str(v, "prepare_id");
        const pna::JsonValue& c = sub(v, "confirm");
        CHECK(okv(v) && pid.rfind("SP-", 0) == 0 && str(c, "kind") == "step" && str(c, "step") == "dummy_load_clear");
        CHECK(str(c, "phrase") == "CLEAR" && str(c, "question") == "Clear the DUMMY LOAD confirmation? Type CLEAR");
        CHECK(!has(c, "service") && !has(c, "channel") && !contains(r, kToken) && !contains(r, "token"));
        CHECK(ctl->last_got() == R"({"cmd":"step_prepare","step":"dummy_load_clear"})");
        CHECK(ctl->last_timeout() == pna::kStepPrepareMs && gk->held_step(pid) == "dummy_load_clear");
        // EMCON does not stop it: it keys nothing.
        CHECK(okv(parsed(api(*core, R"({"cmd":"emcon","on":"Y"})"))));
        clock.add(1);
        ctl->replies["step"] = R"({"ok":true,"step":"dummy_load_clear"})";
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"CLEAR","confirm":"Y"})"));
        CHECK(okv(v) && str(v, "step") == "dummy_load_clear" && !has(v, "marker") && !has(v, "keyed"));
        CHECK(ctl->last_got() ==
              R"({"cmd":"step","step":"dummy_load_clear","token":")" + kClearToken + R"(","phrase":"CLEAR"})");
        CHECK(ctl->last_timeout() == pna::kStepActMs);
        CHECK(okv(parsed(api(*core, R"({"cmd":"emcon","on":"N"})"))));
        // Spent: the same prepare_id never goes down twice.
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"CLEAR","confirm":"Y"})"));
        CHECK(!okv(v) && ctl->count("step") == 1);

        // Bound to the connection that prepared it: another connection can neither confirm nor cancel it.
        pid = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load_clear"})")), "prepare_id");
        clock.add(1);
        std::string other, other_cancel;
        std::thread t([&] {
            pna::KeyConnection c2;
            other = api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"CLEAR","confirm":"Y"})");
            other_cancel = api(*core, R"({"cmd":"step_cancel","prepare_id":")" + pid + R"("})");
        });
        t.join();
        CHECK(!okv(parsed(other)) && contains(err_of(parsed(other)), "another connection"));
        CHECK(!okv(parsed(other_cancel)) && contains(err_of(parsed(other_cancel)), "another connection"));
        CHECK(ctl->count("step") == 1 && gk->held_step(pid) == "dummy_load_clear");
        // Cancelled here: dropped, step_cancel sent.
        v = parsed(api(*core, R"({"cmd":"step_cancel","prepare_id":")" + pid + R"("})"));
        CHECK(okv(v) && bl(v, "dropped") && gk->held_step(pid).empty() && ctl->last_got() == R"({"cmd":"step_cancel"})");
        // A clear prepared on a connection that then closes is dropped with it.
        std::string held_there;
        std::thread t3([&] {
            pna::KeyConnection c3;
            held_there = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load_clear"})")), "prepare_id");
        });
        t3.join();
        CHECK(!held_there.empty() && gk->held_step(held_there).empty());

        // Its token is its own: a dummy_load prepare and a clear prepare are both held, neither drops
        // the other, and neither's typed answer confirms the other.
        ctl->clear();
        const std::string load = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load"})")), "prepare_id");
        const std::string clr = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load_clear"})")), "prepare_id");
        CHECK(!load.empty() && !clr.empty() && load != clr);
        CHECK(gk->held_step(load) == "dummy_load" && gk->held_step(clr) == "dummy_load_clear");
        clock.add(1);
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + clr + R"(","answer":"DUMMY LOAD","confirm":"Y"})"));
        CHECK(!okv(v) && contains(err_of(v), "is not CLEAR") && contains(err_of(v), "spent"));
        CHECK(ctl->count("step") == 0 && gk->held_step(clr).empty() && gk->held_step(load) == "dummy_load");
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + load + R"(","answer":"CLEAR","confirm":"Y"})"));
        CHECK(!okv(v) && contains(err_of(v), "is not DUMMY LOAD") && ctl->count("step") == 0 && gk->held_step(load).empty());
        CHECK(ctl->count("step_cancel") == 0);  // a step that keys nothing has no claim to release
        // Each confirms with its own token, and the other stays held meanwhile.
        const std::string load2 = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load"})")), "prepare_id");
        const std::string clr2 = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load_clear"})")), "prepare_id");
        clock.add(1);
        ctl->replies["step"] = R"({"ok":true,"marker":{"name":"DUMMY_LOAD_CONFIRMED","written":"2099-12-31T15:00:00Z"}})";
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + load2 + R"(","answer":"DUMMY LOAD","confirm":"Y"})"));
        CHECK(okv(v) && str(v, "step") == "dummy_load");
        CHECK(ctl->last_got() == R"({"cmd":"step","step":"dummy_load","token":")" + kToken + R"(","phrase":"DUMMY LOAD"})");
        CHECK(gk->held_step(clr2) == "dummy_load_clear");
        ctl->replies["step"] = R"({"ok":true,"step":"dummy_load_clear"})";
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + clr2 + R"(","answer":"CLEAR","confirm":"Y"})"));
        CHECK(okv(v) && str(v, "step") == "dummy_load_clear");
        CHECK(ctl->last_got() ==
              R"({"cmd":"step","step":"dummy_load_clear","token":")" + kClearToken + R"(","phrase":"CLEAR"})");
        // A new clear prepare drops the clear held before it, and only that.
        const std::string load3 = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load"})")), "prepare_id");
        const std::string c1 = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load_clear"})")), "prepare_id");
        const std::string c2 = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load_clear"})")), "prepare_id");
        CHECK(gk->held_step(c1).empty() && gk->held_step(c2) == "dummy_load_clear" && gk->held_step(load3) == "dummy_load");
        CHECK(okv(parsed(api(*core, R"({"cmd":"step_cancel","prepare_id":")" + c2 + R"("})"))));
        CHECK(okv(parsed(api(*core, R"({"cmd":"step_cancel","prepare_id":")" + load3 + R"("})"))));

        // The controller's refusals, lifted: of the prepare (nothing held, no claim to release) ...
        ctl->clear();
        ctl->replies["step_prepare"] = R"({"ok":false,"exit":2,"reason":"the dummy load is not confirmed: nothing to clear"})";
        v = parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load_clear"})"));
        CHECK(!okv(v) && err_of(v) == "the station controller: the dummy load is not confirmed: nothing to clear" &&
              str(v, "reason") == "the dummy load is not confirmed: nothing to clear" && nm(v, "exit") == 2 &&
              !has(v, "prepare_id") && ctl->count("step_cancel") == 0);
        // ... a summary for another step is not held ...
        ctl->replies["step_prepare"] = FakeController::prepare_reply("dummy_load", "", "");
        v = parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load_clear"})"));
        CHECK(!okv(v) && contains(err_of(v), "another step than dummy_load_clear") && !has(v, "prepare_id"));
        ctl->replies["step_prepare"] = FakeController::prepare_reply("dummy_load_clear", "", "");
        v = parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load"})"));
        CHECK(!okv(v) && contains(err_of(v), "another step than dummy_load") && !has(v, "prepare_id"));
        ctl->replies.erase("step_prepare");
        // ... and of the act.
        pid = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load_clear"})")), "prepare_id");
        clock.add(1);
        ctl->replies["step"] = R"({"ok":false,"exit":2,"reason":"the approver did not answer: nothing is removed"})";
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"CLEAR","confirm":"Y"})"));
        CHECK(!okv(v) && err_of(v) == "the station controller: the approver did not answer: nothing is removed" &&
              str(v, "reason") == "the approver did not answer: nothing is removed" && nm(v, "exit") == 2 &&
              str(v, "step") == "dummy_load_clear" && !has(v, "keyed"));
        ctl->replies.erase("step");
        // Silent: isn't answering; it keys nothing, so no "result is unknown".
        pid = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load_clear"})")), "prepare_id");
        clock.add(1);
        ctl->answer = false;
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"CLEAR","confirm":"Y"})"));
        CHECK(!okv(v) && err_of(v).rfind("the station controller isn't answering: ", 0) == 0 &&
              !contains(err_of(v), "result is unknown"));
        // An unanswered prepare of it sends no step_cancel: it holds no claim.
        const int cancels = ctl->count("step_cancel");
        v = parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load_clear"})"));
        CHECK(!okv(v) && contains(err_of(v), "not prepared") && ctl->count("step_cancel") == cancels);
        ctl->answer = true;

        // steps lists it when the controller reports it, as it gives it.
        ctl->replies["steps"] =
            R"({"ok":true,"ptt":"rts","dummy_load":{"ok":true,"why":"","written":"2099-12-31T15:00:00Z","age_s":600,)"
            R"("left_s":null,"attested":"root"},"dummy_load_clear":{"ok":true,"why":"","applies":true},)"
            R"("bench":{"ok":false,"why":"not yet"},"ptt_line":{"ok":false,"why":"not yet"},)"
            R"("first_on_air":{"ok":false,"why":"not yet"},"next":"bench","held":null})";
        v = parsed(api(*core, R"({"cmd":"steps"})"));
        const pna::JsonValue& st = sub(v, "steps");
        CHECK(okv(v) && has(st, "dummy_load_clear") && okv(sub(st, "dummy_load_clear")) &&
              bl(sub(st, "dummy_load_clear"), "applies") && str(sub(st, "dummy_load"), "attested") == "root");
        // No expiry from the controller: left_s null, passed on as null (the core computes none).
        CHECK(has(sub(st, "dummy_load"), "left_s") &&
              sub(sub(st, "dummy_load"), "left_s").type == pna::JsonValue::Type::Null);
        ctl->replies.erase("steps");
    }

    // ---- Expiry: gale-key's 120 s at most, and never past the controller's own.
    ctl->clear();
    {
        pid = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load"})")), "prepare_id");
        clock.add(120.5);
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"DUMMY LOAD","confirm":"Y"})"));
        CHECK(!okv(v) && (contains(err_of(v), "expired") || contains(err_of(v), "no such")));
        ctl->replies["step_prepare"] = FakeController::prepare_reply("dummy_load", "", "", 30);
        v = parsed(api(*core, R"({"cmd":"step_prepare","step":"dummy_load"})"));
        pid = str(v, "prepare_id");
        CHECK(okv(v) && nm(v, "expires_s") <= 30);
        clock.add(30.5);
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"DUMMY LOAD","confirm":"Y"})"));
        CHECK(!okv(v) && (contains(err_of(v), "expired") || contains(err_of(v), "no such")));
        ctl->replies.erase("step_prepare");
        CHECK(ctl->count("step") == 0);
    }

    // ---- A cancel drops the token and sends step_cancel.
    ctl->clear();
    {
        pid = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"bench","service":"amateur"})")), "prepare_id");
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"step_cancel","prepare_id":")" + pid + R"("})"));
        CHECK(okv(v) && bl(v, "dropped") && bl(v, "released") && str(v, "prepare_id") == pid);
        CHECK(ctl->last_got() == R"({"cmd":"step_cancel"})" && ctl->last_timeout() == pna::kStepCancelMs);
        clock.add(1);
        v = parsed(api(*core, R"({"cmd":"step_confirm","prepare_id":")" + pid + R"(","answer":"y","confirm":"Y"})"));
        CHECK(!okv(v) && ctl->count("step") == 0);
        // The controller's refusal of a cancel is passed on; the core's token is gone all the same.
        pid = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"bench","service":"amateur"})")), "prepare_id");
        ctl->replies["step_cancel"] = R"({"ok":false,"exit":2,"reason":"the step's key is under way: it is released when the key ends"})";
        v = parsed(api(*core, R"({"cmd":"step_cancel","prepare_id":")" + pid + R"("})"));
        CHECK(!okv(v) && bl(v, "dropped") && str(v, "reason") == "the step's key is under way: it is released when the key ends" &&
              err_of(v) == "the station controller: the step's key is under way: it is released when the key ends");
        CHECK(gk->held_step(pid).empty());
        ctl->replies.erase("step_cancel");
        // step_cancel silent: isn't answering; the core's token is dropped all the same.
        pid = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"bench","service":"amateur"})")), "prepare_id");
        ctl->answer = false;
        v = parsed(api(*core, R"({"cmd":"step_cancel","prepare_id":")" + pid + R"("})"));
        CHECK(!okv(v) && bl(v, "dropped") && err_of(v).rfind("the station controller isn't answering: ", 0) == 0);
        CHECK(gk->held_step(pid).empty());
        ctl->answer = true;
        // A keying step held under another prepare_id: a stale cancel sends nothing.
        pid = str(parsed(api(*core, R"({"cmd":"step_prepare","step":"bench","service":"amateur"})")), "prepare_id");
        const int before = ctl->count("step_cancel");
        v = parsed(api(*core, R"({"cmd":"step_cancel","prepare_id":"SP-ffffffffffffffff"})"));
        CHECK(okv(v) && !bl(v, "dropped") && ctl->count("step_cancel") == before);
        CHECK(okv(parsed(api(*core, R"({"cmd":"step_cancel","prepare_id":")" + pid + R"("})"))));
    }

    // ---- The controller's refusals, passed on as it gives them; nothing held.
    ctl->clear();
    {
        ctl->replies["step_prepare"] = R"({"ok":false,"exit":2,"reason":"a step is under way"})";
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"step_prepare","step":"bench","service":"amateur"})"));
        CHECK(!okv(v) && err_of(v) == "the station controller: a step is under way" &&
              str(v, "reason") == "a step is under way" && nm(v, "exit") == 2 && !has(v, "prepare_id"));
        CHECK(ctl->count("step_cancel") == 0);  // its claim is not ours to release
        // A summary for another service or channel is not held, and the claim is released.
        ctl->replies["step_prepare"] = FakeController::prepare_reply("bench", "mars", "PRAC-TWO");
        v = parsed(api(*core, R"({"cmd":"step_prepare","step":"bench","service":"amateur","channel":"PRAC-TWO"})"));
        CHECK(!okv(v) && contains(err_of(v), "another service") && ctl->count("step_cancel") == 1);
        ctl->replies["step_prepare"] = FakeController::prepare_reply("bench", "amateur", "PRAC-THREE");
        v = parsed(api(*core, R"({"cmd":"step_prepare","step":"bench","service":"amateur","channel":"PRAC-TWO"})"));
        CHECK(!okv(v) && contains(err_of(v), "another channel") && ctl->count("step_cancel") == 2);
        ctl->replies.erase("step_prepare");
        // An unanswered prepare of a step that keys: its claim is released.
        ctl->answer = false;
        v = parsed(api(*core, R"({"cmd":"step_prepare","step":"bench","service":"amateur"})"));
        CHECK(!okv(v) && err_of(v).rfind("the station controller isn't answering: ", 0) == 0 &&
              contains(err_of(v), "not prepared") && ctl->count("step_cancel") == 3);
        pna::JsonValue st = parsed(api(*core, R"({"cmd":"steps"})"));
        CHECK(!okv(st) && contains(str(st, "why"), "isn't answering"));
        ctl->answer = true;
        CHECK(ctl->count("step") == 0);
    }

    // ---- A controller socket with nothing on it: ok false with the why.
    {
        auto gone = std::make_shared<pna::GaleKey>(
            std::make_shared<pna::GaleKeySocket>((s.dir / "no-controller.sock").string(), 500),
            (s.dir / "outbox").string());
        core->set_gale_key(gone);
        pna::JsonValue v = parsed(api(*core, R"({"cmd":"steps"})"));
        CHECK(!okv(v) && contains(str(v, "why"), "isn't running"));
        core->set_gale_key(gk);
    }

    // ---- While a bench key runs (step_confirm waiting on the controller),
    // the same kiosk socket's steps poll answers within its timeout; the
    // step's reply comes when the key ends, matched by rid, and it is still
    // that socket's step (its token bound to that socket).
    {
        std::unique_ptr<pna::WebServer> web;
        uint16_t port = 0;
        for (int i = 0; i < 50 && !web; ++i) {
            const uint16_t p = static_cast<uint16_t>(20000 + (::getpid() * 13 + i * 137) % 30000);
            auto x = std::make_unique<pna::WebServer>(p, (s.dir / "no-web-root").string(),
                                                      [&core](const std::string& l) { return pna::ApiServer::handle(*core, l); });
            if (x->start()) {
                web = std::move(x);
                port = p;
            }
        }
        CHECK(web != nullptr);
        if (web) {
            Ws w = ws_open(port), other = ws_open(port);
            ws_send(w, R"({"cmd":"step_prepare","step":"bench","service":"amateur","rid":1})");
            pna::JsonValue v = parsed(ws_read(w, 3000));
            const std::string sp = str(v, "prepare_id");
            CHECK(okv(v) && nm(v, "rid") == 1 && !sp.empty());
            clock.add(1);
            // Another socket still can't take this socket's step.
            ws_send(other, R"({"cmd":"step_confirm","prepare_id":")" + sp + R"(","answer":"y","confirm":"Y","rid":9})");
            v = parsed(ws_read(other, 3000));
            CHECK(!okv(v) && contains(err_of(v), "another connection") && gk->held_step(sp) == "bench");
            ctl->hold_step_ms = 3000;
            ctl->replies["steps"] = R"({"ok":true,"ptt":"rts","next":"ptt_line","held":null})";
            ctl->replies["step"] = R"({"ok":true,"exit":0,"reason":"","keyed":true,"keyed_s":5.0,"unkey":"sent"})";
            const auto t0 = std::chrono::steady_clock::now();
            ws_send(w, R"({"cmd":"step_confirm","prepare_id":")" + sp + R"(","answer":"y","confirm":"Y","rid":2})");
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            ws_send(w, R"({"cmd":"steps","rid":3})");
            ws_send(w, R"({"cmd":"status","rid":4})");
            pna::JsonValue a = parsed(ws_read(w, 2000));
            pna::JsonValue b = parsed(ws_read(w, 2000));
            const double polled = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            CHECK(nm(a, "rid") == 3 && okv(a) && has(a, "steps"));
            CHECK(nm(b, "rid") == 4 && okv(b));
            CHECK(polled < 2.5);  // answered while the key ran, not after it
            pna::JsonValue c = parsed(ws_read(w, 6000));
            const double keyed = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            CHECK(nm(c, "rid") == 2 && okv(c) && bl(c, "keyed") && keyed >= 2.9);
            ctl->hold_step_ms = 0;
            ctl->replies.erase("step");
            ctl->replies.erase("steps");
            // dummy_load_clear on the WebSocket, by rid: bound to the socket that prepared it.
            ws_send(w, R"({"cmd":"step_prepare","step":"dummy_load_clear","rid":11})");
            v = parsed(ws_read(w, 3000));
            const std::string cp = str(v, "prepare_id");
            CHECK(okv(v) && nm(v, "rid") == 11 && !cp.empty() && str(sub(v, "confirm"), "phrase") == "CLEAR");
            clock.add(1);
            ws_send(other, R"({"cmd":"step_confirm","prepare_id":")" + cp + R"(","answer":"CLEAR","confirm":"Y","rid":12})");
            v = parsed(ws_read(other, 3000));
            CHECK(!okv(v) && nm(v, "rid") == 12 && contains(err_of(v), "another connection") &&
                  gk->held_step(cp) == "dummy_load_clear");
            ctl->replies["step"] = R"({"ok":true,"step":"dummy_load_clear"})";
            ws_send(w, R"({"cmd":"step_confirm","prepare_id":")" + cp + R"(","answer":"CLEAR","confirm":"Y","rid":13})");
            v = parsed(ws_read(w, 3000));
            CHECK(okv(v) && nm(v, "rid") == 13 && str(v, "step") == "dummy_load_clear");
            CHECK(ctl->last_got() ==
                  R"({"cmd":"step","step":"dummy_load_clear","token":")" + kClearToken + R"(","phrase":"CLEAR"})");
            ctl->replies.erase("step");
            // A frame without rid is still answered in order, inline.
            CHECK(!pna::web::waits_on_controller(R"({"cmd":"step_confirm","prepare_id":"SP-0"})"));
            CHECK(pna::web::waits_on_controller(R"({"cmd":"step_confirm","prepare_id":"SP-0","rid":5})"));
            CHECK(!pna::web::waits_on_controller(R"({"cmd":"steps","rid":5})"));
            ::close(w.fd);
            ::close(other.fd);
            web->stop();
        }
    }

    // ---- Training: every step call refused, nothing sent.
    ctl->clear();
    {
        CHECK(okv(parsed(api(*core, R"({"cmd":"training","on":"Y"})"))));
        for (const char* q : {R"({"cmd":"steps"})", R"({"cmd":"step_prepare","step":"dummy_load"})",
                              R"({"cmd":"step_confirm","prepare_id":"SP-0","answer":"y","confirm":"Y"})",
                              R"({"cmd":"step_cancel","prepare_id":"SP-0"})"}) {
            pna::JsonValue v = parsed(api(*core, q));
            CHECK(!okv(v) && err_of(v) == pna::kStepsTraining && bl(v, "training"));
        }
        CHECK(okv(parsed(api(*core, R"({"cmd":"training","on":"N"})"))));
        CHECK(ctl->step_calls() == 0);
    }

    // ---- Nothing by itself, at the end too: no step went down unasked.
    ctl->clear();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(ctl->step_calls() == 0);

    core->stop();
    return check::report("test_steps");
}
