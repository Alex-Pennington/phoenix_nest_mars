// audio_status and audio_set (docs/api.md, "Audio"; greybeard-ale issues #122, #123): the core passes the
// read and the one set to the station controller and gives its reply back. It holds nothing of its own.
#include "../src/gale_key.h"
#include "../src/link_monitor.h"
#include "radio_calls_fixture.h"

using namespace rc;

class FakeController : public pna::GaleKeyLink {
public:
    std::vector<std::string> got;
    bool answer = true;
    std::string reply;
    pna::GaleKeyReply call(const std::string& request) override {
        got.push_back(request);
        pna::GaleKeyReply r;
        r.reached = true;
        if (!answer) {
            r.reason = "connect: no such file";
            return r;
        }
        r.answered = true;
        if (request.find("\"cmd\":\"audio_set\"") != std::string::npos) pna::parse_json(reply, r.body);
        else if (request.find("\"cmd\":\"audio\"") != std::string::npos) pna::parse_json(reply, r.body);
        else pna::parse_json(R"({"ok":true,"radios":[]})", r.body);
        auto ok = r.body.get("ok");
        r.ok = ok && ok->type == pna::JsonValue::Type::Bool && ok->b;
        return r;
    }
    std::string where() const override { return "fake"; }
};

int main() {
    Scratch s("pna_audio_levels");
    auto core = make_core(s.dir);

    // No controller: both refused, nothing sent.
    pna::JsonValue v = parsed(api(*core, R"({"cmd":"audio_status"})"));
    CHECK(!okv(v) && contains(str(v, "error"), "controller-socket"));
    v = parsed(api(*core, R"({"cmd":"audio_set","radio":"ft897d","direction":"capture","percent":"40"})"));
    CHECK(!okv(v) && contains(str(v, "error"), "controller-socket"));

    auto ctl = std::make_shared<FakeController>();
    auto gk = std::make_shared<pna::GaleKey>(ctl, (s.dir / "outbox").string());
    core->set_gale_key(gk);
    const size_t before = ctl->got.size();

    ctl->reply =
        R"({"ok":true,"radios":[{"radio":"ft897d","kind":"card","where":"local","card":"CODEC","source":"audio-card","stream":null,"ok":true,"why":"","differs":false,"capture":{"control":"Mic","percent":47,"muted":false,"balanced":true,"controls":["Mic"],"held":null},"playback":{"control":"Speaker","percent":49,"muted":false,"balanced":true,"controls":["Speaker"],"held":30}},{"radio":"rsp2","kind":"none","where":null,"card":null,"source":null,"stream":null,"ok":true,"why":"driven by ale-scan","differs":false,"capture":null,"playback":null}]})";
    v = parsed(api(*core, R"({"cmd":"audio_status"})"));
    CHECK(okv(v) && sub(v, "radios").arr.size() == 2);
    const auto& r0 = sub(v, "radios").arr[0];
    CHECK(str(r0, "card") == "CODEC" && nm(sub(r0, "capture"), "percent") == 47 && nm(sub(r0, "playback"), "held") == 30);

    // A set goes down as the controller's own request, once, with a whole percent.
    ctl->reply = R"({"ok":true,"radio":"ft897d","direction":"capture","control":"Mic","percent":20,"card":"CODEC"})";
    v = parsed(api(*core, R"({"cmd":"audio_set","radio":"ft897d","direction":"capture","percent":20})"));
    CHECK(okv(v) && nm(v, "percent") == 20 && str(v, "control") == "Mic");
    CHECK(ctl->got.back() == R"({"cmd":"audio_set","radio":"ft897d","direction":"capture","percent":20})");

    // The controller's refusal comes back as it gave it.
    ctl->reply = R"({"ok":false,"reason":"the radio is keyed: its audio levels are not changed during a transmission"})";
    v = parsed(api(*core, R"({"cmd":"audio_set","radio":"ft897d","direction":"playback","percent":5})"));
    CHECK(!okv(v) && contains(str(v, "error"), "keyed"));

    // A bad request is refused here, never sent.
    const size_t sent = ctl->got.size();
    for (const char* bad : {R"({"cmd":"audio_set","direction":"capture","percent":"5"})",
                            R"({"cmd":"audio_set","radio":"ft897d","direction":"up","percent":"5"})",
                            R"({"cmd":"audio_set","radio":"ft897d","direction":"capture","percent":"101"})",
                            R"({"cmd":"audio_set","radio":"ft897d","direction":"capture","percent":"-1"})",
                            R"({"cmd":"audio_set","radio":"ft897d","direction":"capture","percent":"4.5"})",
                            R"({"cmd":"audio_set","radio":"ft897d","direction":"capture"})",
                            R"({"cmd":"audio_set","radio":"ft\"897d","direction":"capture","percent":"5"})"}) {
        v = parsed(api(*core, bad));
        CHECK(!okv(v));
    }
    CHECK(ctl->got.size() == sent);

    // A controller that does not answer.
    ctl->answer = false;
    v = parsed(api(*core, R"({"cmd":"audio_status"})"));
    CHECK(!okv(v) && contains(str(v, "error"), "did not answer"));
    (void)before;

    core->set_gale_key(nullptr);
    core.reset();
    return check::report("test_audio_levels");
}
