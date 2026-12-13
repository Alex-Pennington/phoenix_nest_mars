// The ALE side on its own: this test links pna_ale and nothing of pna_core
// (CMakeLists.txt), so it proves the ALE side builds and serves with no
// message core. A host with no messages (AleHost's defaults) answers ALE API
// calls through AleApi, in process and over the local port. The controller is
// a fake; every value here is made up.
#include "../src/ale_api.h"
#include "../src/ale_host.h"
#include "../src/gale_key.h"
#include "../src/json.h"
#include "../src/net.h"
#include "../src/settings.h"
#include "../src/sha1.h"
#include "../src/web_server.h"
#include "check.h"

#include <unistd.h>

#include <filesystem>
#include <fstream>

using namespace pna;

namespace {

class FakeController : public GaleKeyLink {
public:
    GaleKeyReply call(const std::string& request) override { return reply(request); }
    GaleKeyReply call_within(const std::string& request, int) override { return reply(request); }
    std::string where() const override { return "fake"; }

private:
    GaleKeyReply reply(const std::string& request) {
        JsonValue q;
        parse_json(request, q);
        const JsonValue* cmd = q.get("cmd");
        GaleKeyReply r;
        r.reached = true;
        const std::string body = cmd && cmd->s == "status"
                                     ? R"({"ok":true,"radios":[],"waiting":[],"linked":[],)"
                                       R"("ale":{"radio":"r1","running":true,"service":"svc","why":"","last":[]}})"
                                     : R"({"ok":false,"reason":"unknown request"})";
        r.answered = parse_json(body, r.body);
        const JsonValue* ok = r.body.get("ok");
        r.ok = ok && ok->type == JsonValue::Type::Bool && ok->b;
        return r;
    }
};

// A station with a controller and no message core: AleHost's defaults answer the rest.
class Terminal : public AleHost {
public:
    explicit Terminal(std::shared_ptr<GaleKey> gk) : gk_(std::move(gk)) {}
    GaleKey* gale_key() const override { return gk_.get(); }
    const std::string& station() const override { return call_; }
    void note(const std::string& text) override { notes.push_back(text); }
    std::vector<std::string> notes;

private:
    std::shared_ptr<GaleKey> gk_;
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
        // A server frame is unmasked: FIN and text, then a length (under 126 here), then the text.
        for (int i = 0; i < 50 && (buf.size() < 2 || buf.size() < 2 + (static_cast<unsigned char>(buf[1]) & 0x7f)); ++i)
            if (wait_readable(fd, 100) == 1 && read_some(fd, buf) <= 0) break;
        CHECK(buf.size() >= 2 && static_cast<unsigned char>(buf[0]) == 0x81 && static_cast<unsigned char>(buf[1]) < 126);
        struct { std::string payload; } f;
        if (buf.size() >= 2) f.payload = buf.substr(2, static_cast<unsigned char>(buf[1]));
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
    settings::Start st;
    st.db_dir = dir.string();
    st.gale_dir = dir.string();
    settings::init(st);

    auto gk = std::make_shared<GaleKey>(std::make_shared<FakeController>(), (dir / "outbox").string());
    Terminal host(gk);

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
