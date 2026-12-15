// The ALE side on its own: this test links pna_ale and nothing of pna_core
// (CMakeLists.txt), so it proves the ALE side builds and serves with no
// message core. A host with no messages (AleHost's defaults) answers ALE API
// calls through AleApi, in process and over the local port. The controller is
// a fake; every value here is made up.
#include "../src/ale_api.h"
#include "../src/ale_host.h"
#include "../src/channels.h"
#include "../src/config.h"
#include "../src/gale_key.h"
#include "../src/json.h"
#include "../src/net.h"
#include "../src/settings.h"
#include "../src/sha1.h"
#include "../src/station_view.h"
#include "../src/web_server.h"
#include "check.h"

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iterator>

using namespace pna;

namespace {

class FakeController : public GaleKeyLink {
public:
    GaleKeyReply call(const std::string& request) override { return reply(request); }
    GaleKeyReply call_within(const std::string& request, int) override { return reply(request); }
    std::vector<std::string> requests;
    std::string where() const override { return "fake"; }

private:
    GaleKeyReply reply(const std::string& request) {
        requests.push_back(request);
        JsonValue q;
        parse_json(request, q);
        const JsonValue* cmd = q.get("cmd");
        GaleKeyReply r;
        r.reached = true;
        std::string body = R"({"ok":false,"reason":"unknown request"})";
        if (cmd && cmd->s == "status")
            body = R"({"ok":true,"radios":[],"waiting":[],"linked":[],"send_channel":{"amateur":"CH1"},)"
                   R"("ale":{"radio":"r1","running":true,"service":"svc","why":"","last":[]}})";
        else if (cmd && cmd->s == "claim")
            body = R"({"ok":true,"claim":"C-1","granted":true})";
        r.answered = parse_json(body, r.body);
        const JsonValue* ok = r.body.get("ok");
        r.ok = ok && ok->type == JsonValue::Type::Bool && ok->b;
        return r;
    }
};

// A station with a controller and no message core: AleHost's defaults answer the rest.
class Terminal : public AleHost {
public:
    Terminal(std::shared_ptr<GaleKey> gk, std::shared_ptr<const Services> svc, std::string plan_file)
        : gk_(std::move(gk)), svc_(std::move(svc)), plan_(std::move(plan_file)) {}
    const Services* services() const override { return svc_.get(); }
    ChannelPlan* channel_plan() override { return &plan_; }
    GaleKey* gale_key() const override { return gk_.get(); }
    const std::string& station() const override { return call_; }
    void note(const std::string& text) override { notes.push_back(text); }
    std::vector<std::string> notes;

private:
    std::shared_ptr<GaleKey> gk_;
    std::shared_ptr<const Services> svc_;
    ChannelPlan plan_;
    std::string call_ = "TERM-1";
};

JsonValue parsed(const std::string& text) {
    JsonValue v;
    CHECK(parse_json(text, v));
    return v;
}

bool ok_of(const JsonValue& v) {
    const JsonValue* o = v.get("ok");
    return o && o->type == JsonValue::Type::Bool && o->b;
}

void call_checks(AleHost& host, FakeController& controller, double& now) {
    auto prepare = [&](const std::string& options) {
        return parsed(AleApi::handle(host, R"({"cmd":"ale_call_prepare","service":"amateur","to":"STAB1")" +
                                           options + "}"));
    };
    auto& requests = controller.requests;
    requests.clear();
    for (const std::string& amd : std::vector<std::string>{"", std::string(91, 'A'), "a", "\x60", "\n"}) {
        auto v = prepare(R"(,"amd":")" + json_escape(amd) + R"(")");
        CHECK(!ok_of(v) && v.get("error") && v.get("error")->s.find("amd") != std::string::npos);
    }
    for (const char* option : {R"(,"follow_on":"voice")", R"(,"lqa_poll":true)", R"(,"lqa_poll":"Y")"}) {
        auto v = prepare(std::string(R"(,"amd":"A")") + option);
        CHECK(!ok_of(v) && v.get("error") && v.get("error")->s.find("amd") != std::string::npos);
    }
    CHECK(requests.empty());
    CHECK(ok_of(prepare(R"(,"amd":" ")")));
    CHECK(ok_of(prepare(R"(,"amd":")" + std::string(90, '_') + R"(")")));

    for (bool with_amd : {true, false}) {
        requests.clear();
        auto v = prepare(with_amd ? R"(,"amd":"TEST 1_","lqa_poll":false)" : "");
        const auto* dialog = v.get("confirm");
        CHECK(ok_of(v) && dialog && v.get("prepare_id"));
        if (!dialog || !v.get("prepare_id")) continue;
        if (with_amd) {
            CHECK(dialog->get("amd") && dialog->get("amd")->s == "TEST 1_");
            CHECK(dialog->get("text") && dialog->get("text")->s.find("TEST 1_") != std::string::npos);
        } else {
            CHECK(!dialog->get("amd"));
        }
        now += 1;
        const std::string confirm = R"({"cmd":"ale_call_confirm","prepare_id":")" + v.get("prepare_id")->s +
                                    R"(","confirm":")";
        CHECK(!ok_of(parsed(AleApi::handle(host, confirm + R"(N"})"))));
        CHECK(requests.size() == 1 && requests.front() == R"({"cmd":"status"})");
        CHECK(ok_of(parsed(AleApi::handle(host, confirm + (with_amd ? R"(y"})" : R"(Y"})")))));
        const std::string claim = R"({"cmd":"claim","owner":"core","service":"amateur","kind":"operator",)"
                                  R"("to":"STAB1","channel":"CH1","confirmed":true)";
        CHECK(requests.size() == 2 && requests.back() == claim + (with_amd ? R"(,"amd":"TEST 1_"})" : "}"));
    }
}

// Collective calls (#63; MIL-STD-188-141B Appendix A, docs/api.md "ALE calls"). Every accepted form is prepared,
// confirmed and claimed with `to` as given and its `call`; an option that does not apply to the call is refused at the
// prepare, and the controller is asked nothing.
void collective_checks(AleHost& host, FakeController& controller, double& now) {
    auto& requests = controller.requests;
    auto prepare = [&](const std::string& to, const std::string& options) {
        return parsed(AleApi::handle(host, R"({"cmd":"ale_call_prepare","service":"amateur","to":")" + to + R"(")" +
                                               options + "}"));
    };
    auto error_has = [](const JsonValue& v, const char* what) {
        const JsonValue* e = v.get("error");
        return !ok_of(v) && e && e->s.find(what) != std::string::npos;
    };
    struct Form {
        const char* to;
        const char* call;
    };
    for (const Form& f : {Form{"BOB,EDGAR,SAMUEL", "group"}, {"K1,ABCDEFGHIJKLMNO", "group"}, {"@?@", "allcall"},
                          {"@A@", "allcall"}, {"@A@,@B@", "allcall"}, {"@@?", "anycall"}, {"@@A", "anycall"},
                          {"@AB", "anycall"}, {"@@A,@B7", "anycall"}}) {
        for (bool with_amd : {false, true}) {
            requests.clear();
            auto v = prepare(f.to, with_amd ? R"(,"amd":"QST")" : "");
            const JsonValue* dialog = v.get("confirm");
            CHECK(ok_of(v) && dialog && v.get("prepare_id"));
            if (!dialog || !v.get("prepare_id")) continue;
            CHECK(dialog->get("to") && dialog->get("to")->s == f.to);
            CHECK(dialog->get("call") && dialog->get("call")->s == f.call);
            CHECK(with_amd == (dialog->get("amd") != nullptr));
            now += 1;
            auto y = parsed(AleApi::handle(host, R"({"cmd":"ale_call_confirm","prepare_id":")" + v.get("prepare_id")->s +
                                                     R"(","confirm":"Y"})"));
            CHECK(ok_of(y) && y.get("call") && y.get("call")->s == f.call && y.get("to") && y.get("to")->s == f.to);
            const std::string claim = std::string(R"({"cmd":"claim","owner":"core","service":"amateur","kind":"operator",)"
                                                  R"("to":")") + f.to + R"(","channel":"CH1","confirmed":true)" +
                                      (with_amd ? R"(,"amd":"QST")" : "") + R"(,"call":")" + f.call + R"("})";
            CHECK(requests.size() == 2 && requests.back() == claim);
            if (requests.size() == 2 && requests.back() != claim) std::printf("claim: %s\n", requests.back().c_str());
        }
    }
    // The options that do not apply to a collective call: refused before the controller is asked anything.
    struct Refused {
        const char* to;
        const char* options;
        const char* why;
    };
    requests.clear();
    for (const Refused& r :
         {Refused{"BOB,EDGAR", R"(,"follow_on":"voice")", "A.5.8.1.4.3"},  // AQC-ALE has no group call
          {"@?@", R"(,"follow_on":"data")", "A.5.5.4.4"},                  // an AllCall makes no link
          {"@A@", R"(,"follow_on":"voice")", "A.5.5.4.4"},
          {"@@?", R"(,"follow_on":"data")", "follow_on"},                  // the follow-on is with one station
          {"@AB", R"(,"follow_on":"voice")", "follow_on"},
          {"@?@", R"(,"lqa_poll":"Y")", "requests none"},                  // an AllCall requests no response
          {"@A@,@B@", R"(,"lqa_poll":true)", "requests none"},
          {"BOB,EDGAR", R"(,"lqa_poll":"Y")", "A.5.5.4.1"},               // answered in slots by several
          {"@@?", R"(,"lqa_poll":"Y")", "A.5.5.4.1"},
          {"BOB,EDGAR", R"(,"lqa_select":"Y")", "lqa_select"},            // no one station to rank channels by
          {"@?@", R"(,"lqa_select":true)", "lqa_select"},
          {"@@A", R"(,"lqa_select":"Y")", "lqa_select"},
          {"@@A", R"(,"follow_on":"other")", "voice or data"}}) {          // a bad option is still refused as before
        auto v = prepare(r.to, r.options);
        CHECK(error_has(v, r.why) && (error_has(v, "nothing sent") || error_has(v, "voice or data")));
        if (!error_has(v, r.why)) std::printf("%s %s: %s\n", r.to, r.options, v.get("error") ? v.get("error")->s.c_str() : "ok");
    }
    // amd and lqa_poll is refused for a collective call as for an individual one.
    CHECK(error_has(prepare("@@?", R"(,"amd":"QST","lqa_poll":"Y")"), "amd cannot be combined with lqa_poll"));
    CHECK(requests.empty());
    // A malformed collective address: refused with the rule, nothing asked.
    for (const char* to : {"@@@", "?@?", "BOB,BOB", "BOB,@A@", "@?@,@A@", "A,B,C,D,E,F", "BOB,"}) {
        CHECK(error_has(prepare(to, ""), "individual ALE address"));
    }
    CHECK(requests.empty());
}

// Reads from fd until `done(buf)` or about 5 s.
template <class F>
std::string read_until(int fd, F done) {
    std::string buf;
    for (int i = 0; i < 50 && !done(buf); ++i)
        if (wait_readable(fd, 100) == 1 && read_some(fd, buf) <= 0) break;
    return buf;
}

// The web port with no message core: files from a directory, and /ws answered
// by an AleApi-backed handler. A real handshake and a real frame over TCP.
void web_checks(AleHost& host, const std::filesystem::path& dir) {
    namespace fs = std::filesystem;
    const fs::path root = dir / "web";
    fs::create_directories(root);
    std::ofstream(root / "index.html") << "<html>screen</html>";
    const uint16_t port = static_cast<uint16_t>(40000 + getpid() % 20000);
    WebServer web(port, root.string(), [&host](const std::string& line) { return AleApi::handle(host, line); });
    CHECK(web.start());
    CHECK(web.root_ok());
    const std::string hostline = "Host: 127.0.0.1:" + std::to_string(port) + "\r\n";

    int fd = tcp_connect("127.0.0.1", port, 2000);
    CHECK(fd >= 0);
    if (fd >= 0) {
        CHECK(send_all(fd, "GET / HTTP/1.1\r\n" + hostline + "Connection: close\r\n\r\n"));
        const std::string r = read_until(fd, [](const std::string& b) { return b.find("</html>") != std::string::npos; });
        CHECK(r.rfind("HTTP/1.1 200", 0) == 0 && r.find("<html>screen</html>") != std::string::npos);
        close_fd(fd);
    }

    fd = tcp_connect("127.0.0.1", port, 2000);
    CHECK(fd >= 0);
    if (fd >= 0) {
        CHECK(send_all(fd, "GET /ws HTTP/1.1\r\n" + hostline +
                               "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                               "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n"));
        std::string buf = read_until(fd, [](const std::string& b) { return b.find("\r\n\r\n") != std::string::npos; });
        CHECK(buf.rfind("HTTP/1.1 101", 0) == 0);
        CHECK(buf.find("s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") != std::string::npos);  // RFC 6455 section 1.3
        buf.erase(0, buf.find("\r\n\r\n") + 4);
        CHECK(send_all(fd, web::make_client_frame(1, R"({"cmd":"setup_status","rid":7})")));
        // A server frame is unmasked: FIN and text, then a length (one byte, or 126 and two), then the text.
        auto frame_len = [&buf]() -> size_t {
            if (buf.size() < 2) return 0;
            const unsigned char l = static_cast<unsigned char>(buf[1]);
            if (l < 126) return 2 + l;
            if (buf.size() < 4) return 0;
            return 4 + ((static_cast<size_t>(static_cast<unsigned char>(buf[2])) << 8) | static_cast<unsigned char>(buf[3]));
        };
        for (int i = 0; i < 50 && (frame_len() == 0 || buf.size() < frame_len()); ++i)
            if (wait_readable(fd, 100) == 1 && read_some(fd, buf) <= 0) break;
        CHECK(buf.size() >= 2 && static_cast<unsigned char>(buf[0]) == 0x81 && frame_len() != 0 && buf.size() >= frame_len());
        struct { std::string payload; } f;
        if (frame_len() != 0 && buf.size() >= frame_len()) {
            const size_t head = static_cast<unsigned char>(buf[1]) < 126 ? 2 : 4;
            f.payload = buf.substr(head, frame_len() - head);
        }
        JsonValue v = parsed(f.payload);
        CHECK(ok_of(v) && v.get("call") && v.get("call")->s == "TERM-1");
        CHECK(v.get("rid") && v.get("rid")->type == JsonValue::Type::Number && v.get("rid")->n == 7);
        close_fd(fd);
    }
    web.stop();
}

// The vectors of FIPS 180-4 and RFC 4648, and the handshake example of RFC 6455.
void sha1_checks() {
    CHECK(sha1_hex("abc") == "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK(sha1_hex("") == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    CHECK(sha1_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    CHECK(sha1_hex(std::string(1000000, 'a')) == "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
    CHECK(web::ws_accept("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
    for (const char* x : {"", "f", "fo", "foo", "foob", "fooba", "foobar"}) {
        std::string back;
        CHECK(base64_decode(base64_encode(x), &back) && back == x);
    }
    CHECK(base64_encode("foobar") == "Zm9vYmFy" && base64_encode("fo") == "Zm8=" && base64_encode("f") == "Zg==");
    std::string out;
    CHECK(!base64_decode("Zm9", &out) && !base64_decode("Zm9!", &out) && !base64_decode("Z=9v", &out));
}

}  // namespace

int main() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::path(PNA_BUILD_DIR) / "ale-only-work" / std::to_string(getpid());
    fs::create_directories(dir / "outbox");
    // The station file, read as appliance-core reads it: read_config, then the settings table.
    const fs::path conf = dir / "station.conf";
    std::ofstream(conf) << "station = TERM-1\ndb-dir = " << dir.string() << "\ngale-dir = " << dir.string()
                        << "\napi-port = 4100\nown-address = " << (dir / "own.txt").string() << "\n";
    std::ofstream(dir / "own.txt") << "# this station's own addresses\nalpha1\nBRAVO2  # second\n";
    std::vector<std::string> args;
    std::string why;
    CHECK(read_config(conf.string(), &args, &why));
    settings::Start st;
    st.config = settings::args_map(args);
    st.db_dir = st.config["db-dir"];
    st.gale_dir = st.config["gale-dir"];
    settings::init(st);
    sv::set_paths(sv::paths_from_settings());  // the radio side reads the same station file
    CHECK(settings::value("station") == "TERM-1");
    CHECK(!read_config((dir / "none.conf").string(), &args, &why));

    double now = 100;
    auto controller = std::make_shared<FakeController>();
    auto gk = std::make_shared<GaleKey>(controller, (dir / "outbox").string());
    std::map<std::string, std::string> tables;
    for (const char* name : {"amateur", "mars"}) {
        std::ifstream in(std::string(PNA_SOURCE_DIR) + "/tests/fixtures/services/" + name + ".json");
        tables[name] = std::string(std::istreambuf_iterator<char>(in), {});
    }
    std::shared_ptr<const Services> svc(Services::from_texts({{"amateur", tables["amateur"]}, {"mars", tables["mars"]}}, nullptr));
    CHECK(svc != nullptr);
    // ALE has no procedure registry, so even an unknown format id is allowed.
    auto amateur = tables.at("amateur");
    const std::string messages = R"("messages": {)";
    amateur.replace(amateur.find(messages), messages.size(), R"("messages": {"formats": ["UNKNOWN"],)");
    CHECK(Services::from_texts({{"amateur", amateur}}, nullptr)->valid("amateur"));
    Terminal host(gk, svc, (dir / "plan.channels").string());

    gk->set_clock([&now] { return now; });
    call_checks(host, *controller, now);
    collective_checks(host, *controller, now);

    // The envelope: every reply ends with store_mode real; expect_store=training is refused.
    {
        auto ends_real = [](const std::string& r) {
            const std::string tail = R"("store_mode":"real"})";
            return r.size() > tail.size() && r.compare(r.size() - tail.size(), tail.size(), tail) == 0;
        };
        CHECK(ends_real(AleApi::handle(host, R"({"cmd":"status"})")));
        CHECK(ends_real(AleApi::handle(host, R"({"cmd":"ale_calls"})")));
        CHECK(ends_real(AleApi::handle(host, R"({"cmd":"nonesuch"})")));
        CHECK(ends_real(AleApi::handle(host, "not json")));
        CHECK(ends_real(AleApi::handle(host, R"({"cmd":"status","expect_store":"real"})")));
        const std::string mm = AleApi::handle(host, R"({"cmd":"status","expect_store":"training"})");
        JsonValue m = parsed(mm);
        CHECK(!ok_of(m) && ends_real(mm) && m.get("store_mismatch") && m.get("store_mismatch")->b &&
              m.get("expected") && m.get("expected")->s == "training" && m.get("store_mode")->s == "real");
        CHECK(!ok_of(parsed(AleApi::handle(host, R"({"cmd":"status","expect_store":"x"})"))));
        // The stamp is taken off before the call: a call that refuses unknown fields never sees it.
        CHECK(ok_of(parsed(AleApi::handle(host, R"({"cmd":"emcon","expect_store":"real"})"))));
    }

    // In process.
    JsonValue v = parsed(AleApi::handle(host, R"({"cmd":"setup_status"})"));
    CHECK(ok_of(v) && v.get("call") && v.get("call")->s == "TERM-1");
    v = parsed(AleApi::handle(host, R"({"cmd":"ale_calls"})"));
    CHECK(ok_of(v));
    const JsonValue* ale = v.get("ale");
    CHECK(ale && ale->get("radio") && ale->get("radio")->s == "r1");
    v = parsed(AleApi::handle(host, R"({"cmd":"key_status"})"));
    CHECK(ok_of(v));
    // No message store: a y dialog for a message is refused, with the reason.
    v = parsed(AleApi::handle(host, R"({"cmd":"key_prepare","msg_id":"X-1"})"));
    CHECK(!ok_of(v) && v.get("error") && v.get("error")->s.find("no messages") != std::string::npos);
    v = parsed(AleApi::handle(host, R"({"cmd":"settings_list"})"));
    CHECK(ok_of(v));
    // The channel plan, the table of record's absence, the identity file, the radio side and the tuner.
    v = parsed(AleApi::handle(host, R"({"cmd":"channel_put","name":"CH1","service":"amateur","use":"TEST"})"));
    CHECK(ok_of(v));
    for (const char* cmd : {"channels_list", "channels_get_full"}) {
        v = parsed(AleApi::handle(host, std::string(R"({"cmd":")") + cmd + R"("})"));
        const JsonValue* ch = v.get("channels");
        CHECK(ok_of(v) && ch && ch->is_array() && ch->arr.size() == 1 && ch->arr[0].get("name")->s == "CH1");
    }
    // A box with no controller: the plan is read again from its own file, and succeeds.
    Terminal bare(nullptr, svc, (dir / "plan.channels").string());
    v = parsed(AleApi::handle(bare, R"({"cmd":"channels_reload"})"));
    CHECK(ok_of(v));
    v = parsed(AleApi::handle(bare, R"({"cmd":"channels_list"})"));
    CHECK(ok_of(v) && v.get("channels") && v.get("channels")->arr.size() == 1);
    // With one the controller is asked; this fake knows no channel table, and says so.
    v = parsed(AleApi::handle(host, R"({"cmd":"channels_reload"})"));
    CHECK(!ok_of(v) && v.get("error"));
    // No service tables: the identity is the station file's call and the own-address file.
    Terminal untabled(nullptr, nullptr, (dir / "plan.channels").string());
    v = parsed(AleApi::handle(host, R"({"cmd":"identity_get"})"));
    CHECK(ok_of(v) && v.get("identities") && v.get("identities")->is_array());
    v = parsed(AleApi::handle(untabled, R"({"cmd":"identity_get"})"));
    CHECK(ok_of(v) && v.get("station") && v.get("station")->s == "TERM-1");
    const JsonValue* addrs = v.get("addresses");
    CHECK(addrs && addrs->is_array() && addrs->arr.size() == 2 && addrs->arr[0].s == "ALPHA1" &&
          addrs->arr[1].s == "BRAVO2");
    v = parsed(AleApi::handle(host, R"({"cmd":"tuner_status"})"));
    CHECK(ok_of(v) && v.get("fitted") && v.get("fitted")->type == JsonValue::Type::Bool && !v.get("fitted")->b);
    v = parsed(AleApi::handle(host, R"({"cmd":"tuner_antenna","port":"1"})"));
    CHECK(!ok_of(v));  // no tuner: refused
    v = parsed(AleApi::handle(host, R"({"cmd":"scanner_status"})"));
    CHECK(v.is_object());
    v = parsed(AleApi::handle(host, R"({"cmd":"station_health"})"));
    CHECK(ok_of(v));
    // The station-wide calls, answered from AleHost's defaults: no messages, never a failure.
    v = parsed(AleApi::handle(host, R"({"cmd":"status"})"));
    CHECK(ok_of(v) && v.get("station")->s == "TERM-1" && v.get("queued") && v.get("queued")->n == 0 &&
          v.get("received")->n == 0 && v.get("usage") && !v.get("cap") && v.get("link") && v.get("keying") && v.get("radio_channel") &&
          v.get("emcon") && !v.get("emcon")->b);
    v = parsed(AleApi::handle(host, R"({"cmd":"emcon","on":"Y"})"));
    CHECK(ok_of(v) && v.get("emcon")->b && host.emcon());
    v = parsed(AleApi::handle(host, R"({"cmd":"status"})"));
    CHECK(v.get("emcon")->b);
    v = parsed(AleApi::handle(host, R"({"cmd":"emcon","on":"N"})"));
    CHECK(ok_of(v) && !v.get("emcon")->b);
    v = parsed(AleApi::handle(host, R"({"cmd":"rx_raw"})"));
    CHECK(ok_of(v) && v.get("text") && v.get("text")->s.empty());
    v = parsed(AleApi::handle(host, R"({"cmd":"station_log"})"));
    CHECK(ok_of(v) && v.get("entries") && v.get("entries")->arr.empty());
    v = parsed(AleApi::handle(host, R"({"cmd":"voice_audio","id":"X-1","from_sample":"0","max_samples":"10"})"));
    CHECK(!ok_of(v) && v.get("error"));
    v = parsed(AleApi::handle(host, R"({"cmd":"setup_station","call":"X"})"));
    CHECK(!ok_of(v) && v.get("error")->s.find("TERM-1") != std::string::npos);
    v = parsed(AleApi::handle(host, R"({"cmd":"guide_list"})"));
    CHECK(ok_of(v) && v.get("pages") && !v.get("pages")->arr.empty());
    v = parsed(AleApi::handle(host, R"({"cmd":"help_ask","question":"q","screen":"{}"})"));
    CHECK(!ok_of(v));  // no help-unit set here: refused, not failed
    v = parsed(AleApi::handle(host, R"({"cmd":"keying_settings"})"));
    CHECK(ok_of(v));
    v = parsed(AleApi::handle(host, R"({"cmd":"send","to":"X"})"));
    CHECK(!ok_of(v));  // a messaging call: this side does not have it

    // Over the local port.
    const uint16_t port = static_cast<uint16_t>(20000 + getpid() % 20000);
    AleApi api(host, port);
    CHECK(api.start());
    int fd = tcp_connect("127.0.0.1", port, 2000);
    CHECK(fd >= 0);
    if (fd >= 0) {
        CHECK(send_all(fd, "{\"cmd\":\"ale_calls\"}\n"));
        std::string buf;
        for (int i = 0; i < 50 && buf.find('\n') == std::string::npos; ++i)
            if (wait_readable(fd, 100) == 1 && read_some(fd, buf) <= 0) break;
        CHECK(buf.find('\n') != std::string::npos);
        v = parsed(buf.substr(0, buf.find('\n')));
        CHECK(ok_of(v) && v.get("ale") && v.get("ale")->get("radio")->s == "r1");
        close_fd(fd);
    }
    api.stop();

    sha1_checks();
    web_checks(host, dir);
    return check::report("test_ale_only");
}
