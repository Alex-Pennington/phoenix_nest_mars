// The FLAC reader (src/flac.h) against two encoders: libsndfile's libFLAC
// (what gale-rx records through) and ffmpeg's own, as tests/fixtures/flac/make.py
// made them. Every sample is checked, read whole, in pieces and from a seek,
// with and without the SEEKTABLE. The sound is made up (signal() below).
#include "../src/flac.h"
#include "check.h"

#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

#ifndef PNA_SOURCE_DIR
#error "PNA_SOURCE_DIR is set by CMakeLists.txt for every test"
#endif

// make.py's signal(): interleaved int16.
static std::vector<int16_t> signal(int frames, int channels) {
    int64_t x = 1;
    std::vector<int16_t> out;
    auto clamp = [](int64_t v) { return static_cast<int16_t>(std::max<int64_t>(-32768, std::min<int64_t>(32767, v))); };
    for (int i = 0; i < frames; ++i) {
        x = (x * 1103515245 + 12345) & 0x7FFFFFFF;
        const int64_t noise = (x >> 16) % 201 - 100;
        const int seg = (i / 2048) % 4;
        const int64_t tri = (static_cast<int64_t>(i) * 37) % 4000 - 2000;
        int64_t left;
        if (seg == 0) left = tri * 7 + noise;
        else if (seg == 1) left = 0;
        else if (seg == 2) left = (tri * 5 + noise) * 2;
        else left = ((x >> 8) & 0xFFFF) - 32768;
        const int16_t l = clamp(left);
        out.push_back(l);
        if (channels == 2) out.push_back(clamp((static_cast<int64_t>(l) >> 1) + noise * 3));
    }
    return out;
}

static std::string pcm_of(const std::vector<int16_t>& s, size_t from_frame, size_t frames, int ch) {
    std::string o;
    for (size_t i = from_frame * static_cast<size_t>(ch); i < std::min(s.size(), (from_frame + frames) * static_cast<size_t>(ch)); ++i) {
        o.push_back(static_cast<char>(s[i] & 0xff));
        o.push_back(static_cast<char>((s[i] >> 8) & 0xff));
    }
    return o;
}

static std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

struct Fixture {
    const char* name;
    int rate, channels, frames;
};

int main() {
    const fs::path dir = fs::path(PNA_SOURCE_DIR) / "tests" / "fixtures" / "flac";
    const Fixture all[] = {
        {"sndfile-mono-8k.flac", 8000, 1, 12000},       {"sndfile-stereo-48k.flac", 48000, 2, 10000},
        {"ffmpeg-l0-mono-8k.flac", 8000, 1, 12000},     {"ffmpeg-l12-stereo-8k.flac", 8000, 2, 12000},
        {"ffmpeg-ms-stereo-8k.flac", 8000, 2, 12000},   {"ffmpeg-ls-stereo-8k.flac", 8000, 2, 12000},
        {"ffmpeg-rs-stereo-8k.flac", 8000, 2, 12000},
    };
    for (const Fixture& fx : all) {
        const std::vector<int16_t> want = signal(fx.frames, fx.channels);
        for (int pass = 0; pass < 2; ++pass) {  // with the SEEKTABLE, then searching
            pna::flac::Reader r;
            std::string why;
            CHECK(r.open((dir / fx.name).string(), &why));
            if (pass) r.ignore_seektable();
            CHECK(r.info().rate == fx.rate && r.info().channels == fx.channels && r.info().bits == 16);
            CHECK(r.info().frames == static_cast<uint64_t>(fx.frames));
            // Whole.
            std::string got;
            CHECK(r.read(0, 1u << 30, &got, &why));
            CHECK(got == pcm_of(want, 0, fx.frames, fx.channels));
            // In pieces of an odd size, each from its own seek.
            std::string pieces;
            for (uint64_t at = 0; at < static_cast<uint64_t>(fx.frames); at += 1777) {
                std::string p;
                CHECK(r.read(at, 1777, &p, &why));
                pieces += p;
            }
            CHECK(pieces == got);
            // Seeks to frame edges and inside frames.
            for (uint64_t at : {1ull, 1151ull, 1152ull, 2047ull, 2048ull, 4095ull, 4096ull, 6000ull, 9999ull,
                                static_cast<unsigned long long>(fx.frames - 1)}) {
                std::string p;
                CHECK(r.read(at, 300, &p, &why));
                CHECK(p == pcm_of(want, static_cast<size_t>(at), 300, fx.channels));
            }
            // At and past the end: nothing, and no error.
            std::string p;
            CHECK(r.read(static_cast<uint64_t>(fx.frames), 100, &p, &why) && p.empty());
        }
    }

    // Damaged files, in a scratch folder.
    const char* tmp = std::getenv("TMPDIR");
    const fs::path s = fs::path(tmp ? tmp : ".") / ("pna_flac_" + std::to_string(::getpid()));
    fs::create_directories(s);
    const std::string good = slurp(dir / "ffmpeg-l0-mono-8k.flac");
    const std::vector<int16_t> want = signal(12000, 1);
    {
        // 24-bit is refused when opened, with why.
        std::string b = good;
        // STREAMINFO's bits-per-sample field: byte 8+12 and 8+13 (after "fLaC" and the block header).
        const size_t at = 4 + 4 + 12;
        uint64_t x = 0;
        for (int i = 0; i < 2; ++i) x = x << 8 | static_cast<unsigned char>(b[at + static_cast<size_t>(i)]);
        x = (x & ~(static_cast<uint64_t>(31) << 4)) | (static_cast<uint64_t>(23) << 4);
        b[at] = static_cast<char>(x >> 8);
        b[at + 1] = static_cast<char>(x & 0xff);
        std::ofstream(s / "b24.flac", std::ios::binary) << b;
        pna::flac::Reader r;
        std::string why;
        CHECK(!r.open((s / "b24.flac").string(), &why) && why.rfind("not playable", 0) == 0);
    }
    {
        // Not FLAC at all.
        std::ofstream(s / "wav.flac", std::ios::binary) << "RIFF....WAVE";
        pna::flac::Reader r;
        std::string why;
        CHECK(!r.open((s / "wav.flac").string(), &why) && why == "not playable: not a FLAC file");
        CHECK(!r.open((s / "none.flac").string(), &why));
    }
    {
        // Cut short: what is whole plays, then it ends; nothing past the cut.
        std::ofstream(s / "cut.flac", std::ios::binary) << good.substr(0, good.size() * 3 / 4);  // past the 8 KiB padding and the first frames
        pna::flac::Reader r;
        std::string why, got;
        CHECK(r.open((s / "cut.flac").string(), &why));
        r.ignore_seektable();
        CHECK(r.read(0, 1u << 30, &got, &why));
        CHECK(!got.empty() && got.size() < want.size() * 2 && got == pcm_of(want, 0, got.size() / 2, 1));
    }
    {
        // A byte changed inside a frame: its CRC fails and it is not played as sound.
        std::string b = good;
        b[b.size() * 3 / 4] = static_cast<char>(b[b.size() * 3 / 4] ^ 0x10);
        std::ofstream(s / "bad.flac", std::ios::binary) << b;
        pna::flac::Reader r;
        std::string why, got;
        CHECK(r.open((s / "bad.flac").string(), &why));
        CHECK(r.read(0, 1u << 30, &got, &why));
        CHECK(got.size() < want.size() * 2 && got == pcm_of(want, 0, got.size() / 2, 1));
    }
    {
        // The first frame itself damaged: nothing plays, and the reply says why.
        std::string b = good;
        const size_t first = b.find(std::string("\xff\xf8", 2), 42);
        CHECK(first != std::string::npos);
        b[first + 40] = static_cast<char>(b[first + 40] ^ 0x01);
        std::ofstream(s / "bad1.flac", std::ios::binary) << b;
        pna::flac::Reader r;
        std::string why, got;
        CHECK(r.open((s / "bad1.flac").string(), &why));
        r.ignore_seektable();
        CHECK(!r.read(0, 1000, &got, &why) && why.rfind("not playable", 0) == 0);
    }
    std::error_code ec;
    fs::remove_all(s, ec);
    return check::report("test_flac");
}
