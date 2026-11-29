// Where the greybeard modem's reader takes decodes from (Data link): the
// scanner's capture folders only, from the folder set captures_list reads
// (sv::decode_folders over sv::listing_folders): --captures, and each
// service's data.captures and the captures/ in its data.fallback. A radio
// recordings folder's captures/ is never read: the recorder is not in the
// receive path; live receive comes over SIS. Folder names here are made up
// (rxA, rxB, rxT); the payloads are made-up text.
#include "../src/core.h"
#include "../src/greybeard_modem.h"
#include "../src/json.h"
#include "../src/sha256.h"
#include "../src/station_view.h"
#include "check.h"
#include "services_fixture.h"

#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <set>
#include <thread>

using namespace pna;
namespace fs = std::filesystem;

namespace {

void write(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << s;
}

std::string listing(const std::string& bin, const std::string& data) {
    return "{\"files\":[{\"file\":\"" + bin + "\",\"bytes\":" + std::to_string(data.size()) + ",\"sha256\":\"" +
           sha256_hex(data) + "\"}]}";
}

// A burst: its payload, then its listing beside it.
void burst(const fs::path& dir, const std::string& base, const std::string& data) {
    write(dir / (base + ".m110a.0.bin"), data);
    write(dir / (base + ".modems.json"), listing(base + ".m110a.0.bin", data));
}

// A radio's burst as a receive recorder publishes it: the recording below the
// folder, its listing (naming the recording) and payload in captures/.
void radio_burst(const fs::path& folder, const std::string& base, const std::string& data) {
    write(folder / "rec" / (base + ".flac"), "fLaC");
    write(folder / "captures" / (base + ".m110a.0.bin"), data);
    write(folder / "captures" / (base + ".modems.json"),
          "{\"recording\":\"rec/" + base + ".flac\",\"files\":[{\"file\":\"" + base + ".m110a.0.bin\",\"bytes\":" +
              std::to_string(data.size()) + ",\"sha256\":\"" + sha256_hex(data) + "\"}]}");
}

// Written long before the core started.
void make_old(const fs::path& dir, const std::string& base) {
    const auto t = fs::file_time_type::clock::now() - std::chrono::hours(48);
    fs::last_write_time(dir / (base + ".modems.json"), t);
}

bool wait_for(const std::function<bool()>& cond, int ms) {
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (cond()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return cond();
}

struct Rx {
    std::mutex mu;
    std::multiset<std::string> got;
    ModemDriver::Callbacks cb() {
        ModemDriver::Callbacks c;
        c.on_rx = [this](const std::string& b) {
            std::lock_guard<std::mutex> g(mu);
            got.insert(b);
        };
        c.on_event = [](const std::string&) {};
        c.on_tx_done = [](bool, const std::string&) {};
        return c;
    }
    size_t count(const std::string& s) {
        std::lock_guard<std::mutex> g(mu);
        return got.count(s);
    }
    size_t size() {
        std::lock_guard<std::mutex> g(mu);
        return got.size();
    }
};

std::vector<std::string> lines_of(const std::string& file) {
    std::vector<std::string> out;
    std::ifstream f(file);
    for (std::string l; std::getline(f, l);)
        if (!l.empty()) out.push_back(l);
    return out;
}

std::string abs_norm(const fs::path& p) { return fs::absolute(p).lexically_normal().string(); }

// The reader's folders as main.cpp gives them: the shared scanner folder set.
std::vector<ListingDir> station_dirs() {
    std::vector<ListingDir> out;
    for (auto& f : sv::decode_folders(test_services().get(), sv::paths())) out.push_back({f.dir, f.pair});
    return out;
}

GreybeardConfig config(const fs::path& dir, const std::string& tag, const fs::path& home) {
    GreybeardConfig c;
    c.mode = "600S";
    c.captures_dir = home.string();
    c.work_dir = (dir / (tag + "-work")).string();
    c.outbox_dir = (dir / (tag + "-outbox")).string();
    c.state_file = (dir / (tag + "-seen.txt")).string();
    c.poll_ms = 50;
    c.settle_ms = 400;
    c.listing_dirs = station_dirs;
    c.dirs_refresh_ms = 0;
    return c;
}

}  // namespace

int main() {
    fs::path dir = fs::temp_directory_path() / ("pna_ac_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);

    // The fixture tables: mars's data.captures is <terminal>/captures and its
    // fallback's captures/ GALE/fallback/captures; amateur's <terminal>/amateur/captures
    // and GALE/amateur/fallback/captures.
    const fs::path home = dir / "home-captures";  // --captures
    const fs::path gale = dir / "gale", term = dir / "term";
    const fs::path mars_cap = term / "captures", mars_fb = gale / "fallback" / "captures";
    const fs::path ama_cap = term / "amateur" / "captures", ama_fb = gale / "amateur" / "fallback" / "captures";
    const fs::path rxA = dir / "store" / "rxA", rxB = dir / "store" / "rxB", rxT = term / "rxT";
    for (auto& d : {home, mars_cap, mars_fb, ama_cap, ama_fb}) fs::create_directories(d);
    // Radio recordings folders: two given, one found under terminal-dir.
    radio_burst(rxA, "20991231T000000Z_net-1", "OLD-RADIO-A");
    radio_burst(rxB, "20991231T000000Z_net-2", "OLD-RADIO-B");
    radio_burst(rxT, "20991231T000000Z_net-3", "OLD-RADIO-T");

    sv::Paths p;
    p.gale_dir = gale.string();
    p.terminal_dir = term.string();
    p.captures = home.string();
    p.radio_recordings = {rxA.string(), rxB.string()};
    sv::set_paths(p.resolved());

    // captures_list's set holds the radios' folders; the decode set is its
    // scanner folders only, in its order.
    {
        auto all = sv::listing_folders(test_services().get(), sv::paths());
        std::set<std::string> radios;
        for (auto& f : all)
            if (f.radio) radios.insert(f.dir);
        CHECK(radios == std::set<std::string>({(rxA / "captures").string(), (rxB / "captures").string(),
                                               (rxT / "captures").string()}));
        auto dec = sv::decode_folders(test_services().get(), sv::paths());
        std::vector<std::string> got;
        for (auto& f : dec) {
            got.push_back(f.dir);
            CHECK(!f.radio);
        }
        // Services go by name (amateur, then mars), each store folder before its fallback.
        CHECK(got == std::vector<std::string>({home.string(), ama_cap.string(), ama_fb.string(), mars_cap.string(),
                                               mars_fb.string()}));
        // A service's fallback pairs with its store folder.
        if (dec.size() == 5) {
            CHECK(dec[2].pair == ama_cap.string());
            CHECK(dec[4].pair == mars_cap.string());
        }
        size_t scanner = 0;
        for (auto& f : all) scanner += f.radio ? 0 : 1;
        CHECK(scanner == dec.size());
    }

    // First start: listings already in the scanner's folders are old traffic.
    burst(ama_cap, "20991231T000000Z_net-1", "OLD-AMATEUR");
    {
        Rx rx;
        GreybeardConfig c = config(dir, "one", home);
        {
            GreybeardModem m(c);
            m.start(rx.cb());
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            CHECK(rx.size() == 0);

            // Each service's capture folder is read.
            burst(mars_cap, "20991231T000100Z_net-1", "FROM-MARS");
            burst(ama_cap, "20991231T000101Z_net-2", "FROM-AMATEUR");
            CHECK(wait_for([&] { return rx.count("FROM-MARS") == 1 && rx.count("FROM-AMATEUR") == 1; }, 3000));

            // A radio recordings folder's captures/ is never read, wherever the folder came from.
            radio_burst(rxA, "20991231T000110Z_net-1", "RADIO-A");
            radio_burst(rxB, "20991231T000111Z_net-2", "RADIO-B");
            radio_burst(rxT, "20991231T000112Z_net-3", "RADIO-T");

            // The same file name in two services' folders: both read, keyed apart.
            burst(mars_cap, "20991231T000200Z_net-1", "SAME-NAME-MARS");
            burst(ama_cap, "20991231T000200Z_net-1", "SAME-NAME-AMATEUR");
            CHECK(wait_for([&] { return rx.count("SAME-NAME-MARS") == 1 && rx.count("SAME-NAME-AMATEUR") == 1; },
                           3000));

            // Written to a service's fallback, then moved into its store folder: read once.
            burst(mars_fb, "20991231T000300Z_net-1", "VIA-FALLBACK");
            CHECK(wait_for([&] { return rx.count("VIA-FALLBACK") == 1; }, 3000));
            for (auto ext : {".m110a.0.bin", ".modems.json"})
                fs::rename(mars_fb / (std::string("20991231T000300Z_net-1") + ext),
                           mars_cap / (std::string("20991231T000300Z_net-1") + ext));
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            CHECK(rx.count("VIA-FALLBACK") == 1);
            CHECK(rx.size() == 5);
            for (auto s : {"OLD-AMATEUR", "RADIO-A", "RADIO-B", "RADIO-T", "OLD-RADIO-A", "OLD-RADIO-B", "OLD-RADIO-T"})
                CHECK(rx.count(s) == 0);
            m.stop();
        }
        const auto st = lines_of(c.state_file);
        std::set<std::string> s(st.begin(), st.end());
        const std::string same = "20991231T000200Z_net-1.modems.json";
        CHECK(s.count(abs_norm(mars_cap) + "/" + same) == 1);
        CHECK(s.count(abs_norm(ama_cap) + "/" + same) == 1);
        CHECK(s.count(same) == 0);  // never by name alone outside --captures
        for (auto& l : st) CHECK(l.find("rxA") == std::string::npos && l.find("rxB") == std::string::npos &&
                                 l.find("rxT") == std::string::npos);

        // A restart reads what came while it was down, and nothing again.
        burst(ama_cap, "20991231T000400Z_net-2", "WHILE-DOWN");
        Rx rx2;
        GreybeardModem m2(c);
        m2.start(rx2.cb());
        CHECK(wait_for([&] { return rx2.count("WHILE-DOWN") == 1; }, 3000));
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        CHECK(rx2.size() == 1);
        m2.stop();
    }

    // An old state file (names only, from before the service folders were
    // read): its entries still hold for --captures, and a service folder it
    // does not know is taken in: listings from before this start are old,
    // later ones read.
    {
        const fs::path home2 = dir / "home2", term2 = dir / "term2";
        const fs::path cap2 = term2 / "amateur" / "captures";
        fs::create_directories(home2);
        burst(home2, "20991231T001000Z_net-1", "LEGACY");
        GreybeardConfig c = config(dir, "two", home2);
        write(c.state_file, "20991231T001000Z_net-1.modems.json\n");
        burst(home2, "20991231T001001Z_net-1", "HOME-NEW");  // not in the state file: read, as before
        for (int i = 0; i < 300; ++i) {
            char b[64];
            std::snprintf(b, sizeof b, "20991230T%06dZ_net-3", i);
            burst(cap2, b, "BACKLOG");
            make_old(cap2, b);
        }
        sv::Paths q = sv::paths();
        q.captures = home2.string();
        q.terminal_dir = term2.string();
        q.radio_recordings.clear();
        sv::set_paths(q);
        Rx rx;
        GreybeardModem m(c);
        m.start(rx.cb());
        CHECK(wait_for([&] { return rx.count("HOME-NEW") == 1; }, 3000));
        burst(cap2, "20991231T001100Z_net-3", "NEW-AMATEUR");
        CHECK(wait_for([&] { return rx.count("NEW-AMATEUR") == 1; }, 3000));
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        CHECK(rx.count("LEGACY") == 0);
        CHECK(rx.count("BACKLOG") == 0);
        CHECK(rx.size() == 2);
        m.stop();
    }

    // One burst in two scanner folders makes one received row; the same
    // burst in a radio's folder makes none.
    {
        const fs::path home3 = dir / "home3", term3 = dir / "term3", rxD = dir / "store" / "rxD";
        const fs::path m3 = term3 / "captures", a3 = term3 / "amateur" / "captures";
        fs::create_directories(home3);
        fs::create_directories(m3);
        fs::create_directories(a3);
        sv::Paths q = sv::paths();
        q.captures = home3.string();
        q.terminal_dir = term3.string();
        q.radio_recordings = {rxD.string()};
        sv::set_paths(q);
        GreybeardConfig c = config(dir, "three", home3);
        Core core(CoreConfig{"STA-A", (dir / "three.db").string(), 3, 1, true}, std::make_unique<GreybeardModem>(c));
        core.set_services(test_services());
        core.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        auto rows = [&](const std::string& prefix, const std::string& text) {
            int n = 0;
            for (auto& x : core.list(100))
                if (x.direction == "in" && x.id.rfind(prefix, 0) == 0 && x.body.find(text) != std::string::npos) ++n;
            return n;
        };
        const std::string radio_only =
            "VZCZC\r\nRR STA-A DE STA-C #0020 3280250\r\nBT\r\nUNCLAS\r\nRECORDER ONLY\r\nBT\r\nNNNN\r\n";
        radio_burst(rxD, "20991231T001900Z_net-1", radio_only);
        const std::string text = "VZCZC\r\nRR STA-A DE STA-C #0021 3280300\r\nBT\r\nUNCLAS\r\nTWICE HEARD\r\nBT\r\nNNNN\r\n";
        burst(m3, "20991231T002000Z_net-1", text);
        burst(a3, "20991231T002000Z_net-1", text);
        auto both_read = [&] {
            int n = 0;
            for (auto& l : lines_of(c.state_file))
                if (l.find("20991231T002000Z_net-1.modems.json") != std::string::npos) ++n;
            return n == 2;
        };
        CHECK(wait_for(both_read, 3000));
        CHECK(wait_for([&] { return rows("PLAIN-", "TWICE HEARD") >= 1; }, 3000));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(rows("PLAIN-", "TWICE HEARD") == 1);
        CHECK(rows("DEC-", "TWICE HEARD") == 1);
        CHECK(rows("PLAIN-", "RECORDER ONLY") == 0 && rows("DEC-", "RECORDER ONLY") == 0);
        for (auto& x : core.list(100))
            if (x.id.rfind("PLAIN-", 0) == 0) CHECK(x.state == "received" && x.src == "STA-C");
        core.stop();
    }

    fs::remove_all(dir);
    return check::report("test_all_captures");
}
