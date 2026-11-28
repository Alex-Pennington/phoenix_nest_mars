// receivers_status (docs/api.md): each receiver as the layer that drives it
// reports it. rsp2 from the scanner's status, ft897 from the station
// controller's. The core decides nothing; no frequency comes out.
#include "../src/gale_key.h"
#include "../src/link_monitor.h"
#include "radio_calls_fixture.h"

using namespace rc;

// The station controller's socket, as GaleKey reaches it: `status` only here.
class FakeController : public pna::GaleKeyLink {
public:
    std::string status = R"({"ok":true,"radios":[]})";
    bool answer = true;
    std::vector<std::string> got;
    pna::GaleKeyReply call(const std::string& request) override {
        got.push_back(request);
        pna::GaleKeyReply r;
        r.reached = true;
        if (!answer) {
            r.reason = "connect: no such file";
            return r;
        }
        r.answered = true;
        pna::parse_json(status, r.body);
        auto ok = r.body.get("ok");
        r.ok = ok && ok->type == pna::JsonValue::Type::Bool && ok->b;
        return r;
    }
    std::string where() const override { return "fake"; }
};

static const pna::JsonValue& row(const pna::JsonValue& v, const std::string& rc) {
    static pna::JsonValue none;
    for (auto& r : sub(v, "receivers").arr)
        if (str(r, "receiver") == rc) return r;
    return none;
}

// No number that looks like a dial (kHz with a decimal, or Hz) in the reply.
static bool no_dial(const std::string& r) {
    return !contains(r, "14109") && !contains(r, "7102") && !contains(r, "khz") && !contains(r, "Hz");
}

int main() {
    Scratch s("pna_receivers_status");
    auto core = make_core(s.dir);

    // Neither source set: both rows say why, the call still answers.
    std::string r = api(*core, R"({"cmd":"receivers_status"})");
    pna::JsonValue v = parsed(r);
    CHECK(okv(v) && sub(v, "receivers").arr.size() == 2);
    CHECK(has(row(v, "rsp2"), "available") && !bl(row(v, "rsp2"), "available"));
    CHECK(contains(str(row(v, "rsp2"), "why"), "link-socket"));
    CHECK(!bl(row(v, "ft897"), "available") && contains(str(row(v, "ft897"), "why"), "controller-socket"));

    // The scanner: scanning, then held. Its status holds dials; none comes out.
    std::string scan_status =
        R"({"ok":true,"state":"scan","plan":"day","windows":3,"window":2,"channels_khz":[14109.0,7102.5],"hold":null})";
    FakeSocket sc((s.dir / "scan.sock").string(), [&](const std::string& line) -> std::string {
        return line == "status" ? scan_status : R"({"ok":false,"error":"unknown command"})";
    });
    auto lm = std::make_shared<pna::LinkMonitor>((s.dir / "scan.sock").string(), 60000);
    lm->poll_once();
    core->set_link_monitor(lm);

    // The controller: the FT-897D on the scheduled net, the RSP2 not yet its.
    auto ctl = std::make_shared<FakeController>();
    ctl->status =
        R"({"ok":true,"radios":[{"radio":"ft897d","transmit":true,"radioChannel":"NETB","service":"mars","since":"2099-12-31T01:00:00Z","source":"schedule","radioKeyed":false,"claim":null},{"radio":"rsp2","transmit":false,"radioChannel":null,"service":null,"radioKeyed":false,"claim":null,"driver":"ale-scan","why":"driven by ale-scan"}],"waiting":[]})";
    auto gk = std::make_shared<pna::GaleKey>(ctl, (s.dir / "outbox").string());
    core->set_gale_key(gk);
    gk->refresh_radio();

    r = api(*core, R"({"cmd":"receivers_status"})");
    v = parsed(r);
    CHECK(okv(v) && no_dial(r));
    const pna::JsonValue& a = row(v, "rsp2");
    CHECK(bl(a, "available") && str(a, "state") == "scanning" && str(a, "label") == "day:2");
    CHECK(contains(str(a, "why"), "plan day") && contains(str(a, "why"), "window 2"));
    const pna::JsonValue& b = row(v, "ft897");
    CHECK(bl(b, "available") && str(b, "radio") == "ft897d" && str(b, "state") == "net");
    CHECK(str(b, "label") == "NETB" && str(b, "service") == "mars" && str(b, "since") == "2099-12-31T01:00:00Z");
    CHECK(!str(b, "why").empty());

    // Held on a window, and the controller parked.
    scan_status = R"({"ok":true,"state":"held","plan":"day","window":3,"hold":{"window":3,"left_s":42.4,"record_khz":14109.0}})";
    lm->poll_once();
    ctl->status =
        R"({"ok":true,"radios":[{"radio":"ft897d","transmit":true,"radioChannel":"PARK1","service":"mars","since":"2099-12-31T02:00:00Z","source":"park"}]})";
    gk->refresh_radio();
    r = api(*core, R"({"cmd":"receivers_status"})");
    v = parsed(r);
    CHECK(no_dial(r));
    CHECK(str(row(v, "rsp2"), "state") == "held" && contains(str(row(v, "rsp2"), "why"), "window 3, 42 s left"));
    CHECK(str(row(v, "ft897"), "state") == "parked" && str(row(v, "ft897"), "label") == "PARK1");

    // A claim, and a source word the core doesn't know: passed on as it is.
    ctl->status = R"({"ok":true,"radios":[{"radio":"ft897d","transmit":true,"radioChannel":"P2","service":"amateur","source":"claim"}]})";
    gk->refresh_radio();
    CHECK(str(row(parsed(api(*core, R"({"cmd":"receivers_status"})")), "ft897"), "state") == "claimed");
    ctl->status = R"({"ok":true,"radios":[{"radio":"ft897d","transmit":true,"radioChannel":"P2","service":"amateur","source":"follow"}]})";
    gk->refresh_radio();
    v = parsed(api(*core, R"({"cmd":"receivers_status"})"));
    CHECK(str(row(v, "ft897"), "state") == "follow" && str(row(v, "ft897"), "service") == "amateur");
    // A label that names a dial is never passed on.
    ctl->status = R"({"ok":true,"radios":[{"radio":"ft897d","transmit":true,"radioChannel":"14109 kHz","source":"claim"}]})";
    gk->refresh_radio();
    CHECK(no_dial(api(*core, R"({"cmd":"receivers_status"})")));

    // The controller stops answering; the scanner stops answering.
    ctl->answer = false;
    gk->refresh_radio();
    v = parsed(api(*core, R"({"cmd":"receivers_status"})"));
    CHECK(has(row(v, "ft897"), "available") && !bl(row(v, "ft897"), "available"));
    CHECK(contains(str(row(v, "ft897"), "why"), "hasn't reported"));
    for (auto& l : ctl->got) CHECK(l == R"({"cmd":"status"})");  // status only: nothing asked of the radio

    {
        // Gone: the socket closes and the last status goes stale.
        auto lm2 = std::make_shared<pna::LinkMonitor>((s.dir / "gone.sock").string(), 60000);
        lm2->poll_once();
        core->set_link_monitor(lm2);
        v = parsed(api(*core, R"({"cmd":"receivers_status"})"));
        CHECK(!bl(row(v, "rsp2"), "available") && contains(str(row(v, "rsp2"), "why"), "answer"));
    }
    // The scanner got status requests only.
    for (auto& l : sc.lines()) CHECK(l == "status");

    core->set_gale_key(nullptr);
    core.reset();
    return check::report("test_receivers_status");
}
