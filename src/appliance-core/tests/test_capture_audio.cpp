// capture_audio (docs/api.md): a recording's sound in pieces, by the opaque id
// captures_list gives, read only. The recordings here are made-up tones.
#include "../src/filemsg.h"
#include "../src/sha256.h"
#include "../src/station_view.h"
#include "radio_calls_fixture.h"

#include <cmath>

using namespace rc;

static std::string le16(int v) {
    std::string s(2, '\0');
    s[0] = static_cast<char>(v & 0xff);
    s[1] = static_cast<char>((v >> 8) & 0xff);
    return s;
}
static std::string le32(uint32_t v) { return le16(static_cast<int>(v & 0xffff)) + le16(static_cast<int>(v >> 16)); }

// A WAV with `frames` sample frames; header data length as given (-1: the true one).
static std::string wav(int rate, int channels, int bits, uint32_t frames, std::string* samples_out = nullptr,
                       long long data_len = -1) {
    std::string d;
    for (uint32_t i = 0; i < frames * static_cast<uint32_t>(channels); ++i)
        d += le16(static_cast<int>(std::lround(std::sin(i * 0.05) * 9000)) & 0xffff);
    if (bits != 16) d = std::string(frames * channels, 'x');
    if (samples_out) *samples_out = d;
    uint32_t dl = data_len < 0 ? static_cast<uint32_t>(d.size()) : static_cast<uint32_t>(data_len);
    std::string h = "RIFF" + le32(36 + static_cast<uint32_t>(d.size())) + "WAVE" + "fmt " + le32(16) + le16(1) +
                    le16(channels) + le32(static_cast<uint32_t>(rate)) +
                    le32(static_cast<uint32_t>(rate * channels * bits / 8)) + le16(channels * bits / 8) + le16(bits);
    // A chunk before data that a reader must step over.
    h += "LIST" + le32(4) + "INFO";
    return h + "data" + le32(dl) + d;
}

static std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

static std::string listing(const fs::path& d) {
    std::string s;
    std::vector<std::string> n;
    for (auto& e : fs::directory_iterator(d)) n.push_back(e.path().filename().string() + ":" +
                                                          std::to_string(fs::file_size(e.path())));
    std::sort(n.begin(), n.end());
    for (auto& x : n) s += x + "\n";
    return s;
}

int main() {
    Scratch s("pna_capture_audio");
    auto core = make_core(s.dir);
    fs::path cap = s.dir / "captures", fb = s.dir / "fallback";
    // Names as the engine makes them carry a dial; these carry a made-up tag.
    std::string samples;
    write(cap / "20991231T000001Z_tagA.wav", wav(8000, 1, 16, 8000 * 5 / 2, &samples));  // 2.5 s
    write(cap / "20991231T000001Z_tagA.json", R"({"seconds":2.5,"trigger":"data","label":"NETA"})");
    write(cap / "20991231T000002Z_open.wav", wav(8000, 1, 16, 800));  // no sidecar yet
    write(cap / "20991231T000003Z_bits8.wav", wav(8000, 1, 8, 800));
    write(cap / "20991231T000003Z_bits8.json", R"({"seconds":0.1})");
    std::string big_samples;
    write(cap / "20991231T000004Z_wide.wav", wav(48000, 2, 16, 48000 * 6, &big_samples));
    write(cap / "20991231T000004Z_wide.json", R"({"seconds":6})");
    // A header written before its length was known (0): the file's samples count.
    write(cap / "20991231T000005Z_zero.wav", wav(8000, 1, 16, 400, nullptr, 0));
    write(cap / "20991231T000005Z_zero.json", R"({"seconds":0.05})");
    write(fb / "20991231T000006Z_fb.wav", wav(8000, 1, 16, 160));
    write(fb / "20991231T000006Z_fb.json", R"({"seconds":0.02})");
    // A voice decode is not a recording: no id, not playable.
    write(cap / "20991231T000001Z_tagA.m1.melpe2400.wav", wav(8000, 1, 16, 80));

    pna::sv::Paths p;
    p.gale_dir = (s.dir / "gale").string();
    p.captures = cap.string();
    p.captures_fallback = fb.string();
    pna::sv::set_paths(p);
    const std::string before_cap = listing(cap), before_fb = listing(fb);
    const std::string before_a = pna::sha256_hex(slurp(cap / "20991231T000001Z_tagA.wav"));

    // captures_list gives each row its id: c + 16 hex, the same on every read,
    // nothing of the name in it.
    pna::JsonValue v = parsed(api(*core, R"({"cmd":"captures_list","limit":50})"));
    CHECK(okv(v));
    std::map<std::string, std::string> id;
    for (auto& r : sub(v, "captures").arr) {
        std::string i = str(r, "id"), n = str(r, "name");
        CHECK(i.size() == 17 && i[0] == 'c' && i.find_first_not_of("0123456789abcdef", 1) == std::string::npos);
        CHECK(!contains(i, "2099") && !contains(i, "tag"));
        id[n] = i;
    }
    CHECK(id.size() == 6 && id.count("20991231T000006Z_fb"));
    CHECK(parsed(api(*core, R"({"cmd":"captures_list","limit":50})")).get("captures")->arr[0].get("id")->s ==
          sub(v, "captures").arr[0].get("id")->s);
    const std::string a = id["20991231T000001Z_tagA"];

    // Played whole in pieces of 1 s: the samples come back exactly, in order.
    std::string got;
    double from = 0;
    bool done = false;
    int pieces = 0;
    while (!done && pieces < 10) {
        std::string r = api(*core, R"({"cmd":"capture_audio","id":")" + a + R"(","from_s":)" + std::to_string(from) +
                                       R"(,"max_s":1})");
        v = parsed(r);
        CHECK(okv(v) && str(v, "id") == a && nm(v, "rate") == 8000 && nm(v, "channels") == 1);
        CHECK(nm(v, "total_s") == 2.5);
        CHECK(!contains(r, "20991231T") && !contains(r, "RIFF") && !contains(r, "captures"));
        bool ok = false;
        std::string pcm = pna::filemsg::base64_decode_or_empty(str(v, "pcm"), &ok);
        CHECK(ok);
        CHECK(std::fabs(nm(v, "seconds") - pcm.size() / 2.0 / 8000) < 1e-9);
        got += pcm;
        from = nm(v, "from_s") + nm(v, "seconds");
        done = bl(v, "done");
        ++pieces;
    }
    CHECK(pieces == 3 && done && got == samples);

    // Default max_s 30: the whole 2.5 s at once. From the end on: nothing, done.
    v = parsed(api(*core, R"({"cmd":"capture_audio","id":")" + a + R"("})"));
    CHECK(okv(v) && nm(v, "seconds") == 2.5 && bl(v, "done") && nm(v, "from_s") == 0);
    v = parsed(api(*core, R"({"cmd":"capture_audio","id":")" + a + R"(","from_s":"2.5"})"));
    CHECK(okv(v) && nm(v, "seconds") == 0 && bl(v, "done") && str(v, "pcm").empty());
    v = parsed(api(*core, R"({"cmd":"capture_audio","id":")" + a + R"(","from_s":"99"})"));
    CHECK(okv(v) && nm(v, "seconds") == 0 && bl(v, "done"));

    // A wide recording: no reply carries more than 720 KiB of samples, so it
    // stays under the web port's 1 MiB frame; the pieces still join up.
    const std::string wide = id["20991231T000004Z_wide"];
    std::string wgot;
    from = 0;
    done = false;
    pieces = 0;
    while (!done && pieces < 20) {
        std::string r = api(*core, R"({"cmd":"capture_audio","id":")" + wide + R"(","from_s":)" + std::to_string(from) +
                                       R"(,"max_s":30})");
        CHECK(r.size() < 1024 * 1024);
        v = parsed(r);
        CHECK(okv(v) && nm(v, "rate") == 48000 && nm(v, "channels") == 2);
        bool ok = false;
        std::string pcm = pna::filemsg::base64_decode_or_empty(str(v, "pcm"), &ok);
        CHECK(ok && pcm.size() <= 720 * 1024 && pcm.size() % 4 == 0);
        wgot += pcm;
        from = nm(v, "from_s") + nm(v, "seconds");
        done = bl(v, "done");
        ++pieces;
    }
    CHECK(done && pieces == 2 && wgot == big_samples);

    // max_s is held to 60.
    v = parsed(api(*core, R"({"cmd":"capture_audio","id":")" + wide + R"(","max_s":"600"})"));
    CHECK(okv(v) && nm(v, "seconds") <= 60);

    // A zero data length in the header: the file's samples are played.
    v = parsed(api(*core, R"({"cmd":"capture_audio","id":")" + id["20991231T000005Z_zero"] + R"("})"));
    CHECK(okv(v) && nm(v, "seconds") == 0.05 && bl(v, "done"));
    // The fallback folder's recordings play too.
    v = parsed(api(*core, R"({"cmd":"capture_audio","id":")" + id["20991231T000006Z_fb"] + R"("})"));
    CHECK(okv(v) && nm(v, "seconds") == 0.02);

    // Refusals, in words.
    v = parsed(api(*core, R"({"cmd":"capture_audio","id":")" + id["20991231T000002Z_open"] + R"("})"));
    CHECK(!okv(v) && contains(str(v, "error"), "still being written"));
    v = parsed(api(*core, R"({"cmd":"capture_audio","id":")" + id["20991231T000003Z_bits8"] + R"("})"));
    CHECK(!okv(v) && contains(str(v, "error"), "not playable"));
    for (const char* bad : {R"({"cmd":"capture_audio"})", R"({"cmd":"capture_audio","id":"c0000000000000000"})",
                            R"({"cmd":"capture_audio","id":"20991231T000001Z_tagA"})",
                            R"({"cmd":"capture_audio","id":"../../etc/passwd"})"}) {
        v = parsed(api(*core, bad));
        CHECK(!okv(v) && contains(str(v, "error"), "id"));
    }
    for (const char* f : {R"("from_s":"-1")", R"("from_s":"x")", R"("max_s":"0")", R"("max_s":"-3")"}) {
        v = parsed(api(*core, R"({"cmd":"capture_audio","id":")" + a + "\"," + f + "}"));
        CHECK(!okv(v) && (contains(str(v, "error"), "from_s") || contains(str(v, "error"), "max_s")));
    }
    // The voice decode has no id of its own and is never played by its name's hash.
    v = parsed(api(*core, R"({"cmd":"capture_audio","id":")" +
                              ("c" + pna::sha256_hex("20991231T000001Z_tagA.m1.melpe2400").substr(0, 16)) + R"("})"));
    CHECK(!okv(v));

    // Nothing was moved, written, renamed or deleted.
    CHECK(listing(cap) == before_cap && listing(fb) == before_fb);
    CHECK(pna::sha256_hex(slurp(cap / "20991231T000001Z_tagA.wav")) == before_a);

    core.reset();
    return check::report("test_capture_audio");
}
