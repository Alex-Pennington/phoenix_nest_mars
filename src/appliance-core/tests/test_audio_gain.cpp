// The core forwards mixer operations to its configured controller.
#include "../src/link_monitor.h"
#include "radio_calls_fixture.h"

using namespace rc;

int main() {
    Scratch s("pna_audio_gain");
    auto core = make_core(s.dir);
    auto socket = (s.dir / "controller.sock").string();
    FakeSocket controller(socket, [](const std::string& line) -> std::string {
        auto request = parsed(line);
        if (str(request, "cmd") != "audio_gain")
            return R"({"ok":false,"reason":"unknown request"})";
        if (str(request, "direction") == "playback")
            return R"({"ok":false,"reason":"busy: keyed"})";
        return R"({"ok":true,"levels":[43,44]})";
    });
    core->set_link_monitor(std::make_shared<pna::LinkMonitor>(socket, 60000, true));

    auto sample = [&](const char* request) {
        const std::string reply = api(*core, request);
        std::printf("audio gain fixture %s\naudio gain fixture %s\n", request, reply.c_str());
        return parsed(reply);
    };
    auto value = sample(R"({"cmd":"audio_gain_get","direction":"capture"})");
    const auto* levels = value.get("levels");
    CHECK(okv(value) && levels && levels->arr.size() == 2);
    value = sample(R"({"cmd":"audio_gain_set","direction":"capture","percent":44})");
    CHECK(okv(value));
    value = parsed(api(*core, R"({"cmd":"audio_gain_set","direction":"playback","percent":44})"));
    CHECK(!okv(value) && contains(str(value, "error"), "busy: keyed"));
    auto sent = controller.lines();
    CHECK(sent.size() == 3 && contains(sent[1], "\"percent\":44"));
    for (auto request : {R"({"cmd":"audio_gain_set","direction":"wrong","percent":44})",
                         R"({"cmd":"audio_gain_set","direction":"capture","percent":44.5})",
                         R"({"cmd":"audio_gain_set","direction":"capture","percent":101})",
                         R"({"cmd":"audio_gain_set","direction":"capture"})",
                         R"({"cmd":"audio_gain_get","direction":"capture","percent":44})"}) {
        CHECK(!okv(parsed(api(*core, request))));
    }
    CHECK(controller.lines().size() == sent.size());
    return check::report("test_audio_gain");
}
