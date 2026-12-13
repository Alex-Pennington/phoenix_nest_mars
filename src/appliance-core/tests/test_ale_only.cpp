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
#include "check.h"

#include <unistd.h>

#include <filesystem>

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
    return check::report("test_ale_only");
}
