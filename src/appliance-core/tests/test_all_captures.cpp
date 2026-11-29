// Every captures folder the station has (Data link): the greybeard modem's
// reader takes listings from each radio's captures/ as well as --captures,
// from the same folder set captures_list reads (sv::listing_folders). Folder
// names here are made up (rxA, rxB, rxC); the payloads are made-up text.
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

// The reader's folders as main.cpp gives them: the shared folder set.
std::vector<ListingDir> station_dirs() {
    std::vector<ListingDir> out;
    for (auto& f : sv::listing_folders(nullptr, sv::paths())) out.push_back({f.dir, f.pair});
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

    const fs::path home = dir / "home-captures";  // --captures: empty, as on a box whose radios write elsewhere
    const fs::path store = dir / "store";
    const fs::path rxA = store / "rxA", rxB = store / "rxB", rxC = store / "rxC";
    fs::create_directories(home);
    fs::create_directories(rxA / "captures");
    fs::create_directories(rxB / "captures");

    sv::Paths p;
    p.gale_dir = (dir / "gale").string();
    p.terminal_dir = (dir / "no-terminal").string();
    p.captures = home.string();
    p.radio_recordings = {rxA.string(), rxB.string()};
    sv::set_paths(p.resolved());

    // The folder set is captures_list's: --captures, then each radio's captures/.
    {
        auto f = sv::listing_folders(nullptr, sv::paths());
        CHECK(f.size() == 3);
        CHECK(f.size() == 3 && f[0].dir == home.string() && !f[0].radio);
        CHECK(f.size() == 3 && f[1].dir == (rxA / "captures").string() && f[1].radio && f[1].pair == rxA.string());
        CHECK(f.size() == 3 && f[2].dir == (rxB / "captures").string() && f[2].radio && f[2].pair == rxB.string());
    }

    // First start: listings already in a radio's folder are old traffic.
    burst(rxA / "captures", "20991231T000000Z_net-1", "OLD-A");
    {
        Rx rx;
        GreybeardConfig c = config(dir, "one", home);
        {
            GreybeardModem m(c);
            m.start(rx.cb());
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            CHECK(rx.size() == 0);

            // Two radio folders, each with a listing: both read.
            burst(rxA / "captures", "20991231T000100Z_net-1", "FROM-A");
            burst(rxB / "captures", "20991231T000101Z_net-2", "FROM-B");
            CHECK(wait_for([&] { return rx.count("FROM-A") == 1 && rx.count("FROM-B") == 1; }, 3000));

            // The same file name in two folders: both read, keyed apart.
            burst(rxA / "captures", "20991231T000200Z_net-1", "SAME-NAME-A");
            burst(rxB / "captures", "20991231T000200Z_net-1", "SAME-NAME-B");
            CHECK(wait_for([&] { return rx.count("SAME-NAME-A") == 1 && rx.count("SAME-NAME-B") == 1; }, 3000));
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            CHECK(rx.size() == 4 && rx.count("OLD-A") == 0);
            m.stop();
        }
        const auto st = lines_of(c.state_file);
        std::set<std::string> s(st.begin(), st.end());
        const std::string same = "20991231T000200Z_net-1.modems.json";
        CHECK(s.count(fs::absolute(rxA).lexically_normal().string() + "/" + same) == 1);
        CHECK(s.count(fs::absolute(rxB).lexically_normal().string() + "/" + same) == 1);
        CHECK(s.count(same) == 0);  // never by name alone outside --captures
        CHECK(s.count(fs::absolute(rxA / "captures").lexically_normal().string() + "/") == 1);  // taken in

        // A restart reads what came while it was down, and nothing again.
        burst(rxB / "captures", "20991231T000300Z_net-2", "WHILE-DOWN");
        Rx rx2;
        GreybeardModem m2(c);
        m2.start(rx2.cb());
        CHECK(wait_for([&] { return rx2.count("WHILE-DOWN") == 1; }, 3000));
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        CHECK(rx2.size() == 1);
        m2.stop();
    }

    // An old state file (names only, from before every folder was read):
    // its entries still hold for --captures, and a folder it does not know
    // is taken in: listings from before this start are old, later ones read.
    {
        const fs::path home2 = dir / "home2";
        fs::create_directories(home2);
        burst(home2, "20991231T001000Z_net-1", "LEGACY");
        GreybeardConfig c = config(dir, "two", home2);
        write(c.state_file, "20991231T001000Z_net-1.modems.json\n");
        burst(home2, "20991231T001001Z_net-1", "HOME-NEW");  // not in the state file: read, as before
        // rxC is added to the station: hundreds of old listings must not flood the inbox.
        for (int i = 0; i < 300; ++i) {
            char b[64];
            std::snprintf(b, sizeof b, "20991230T%06dZ_net-3", i);
            burst(rxC / "captures", b, "BACKLOG");
            make_old(rxC / "captures", b);
        }
        sv::Paths q = sv::paths();
        q.captures = home2.string();
        q.radio_recordings = {rxC.string()};
        sv::set_paths(q);
        Rx rx;
        GreybeardModem m(c);
        m.start(rx.cb());
        CHECK(wait_for([&] { return rx.count("HOME-NEW") == 1; }, 3000));
        burst(rxC / "captures", "20991231T001100Z_net-3", "NEW-C");
        CHECK(wait_for([&] { return rx.count("NEW-C") == 1; }, 3000));
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        CHECK(rx.count("LEGACY") == 0);
        CHECK(rx.count("BACKLOG") == 0);
        CHECK(rx.size() == 2);
        m.stop();
    }

    // One burst heard by two radios makes one received row.
    {
        const fs::path rxD = store / "rxD", rxE = store / "rxE", home3 = dir / "home3";
        fs::create_directories(rxD / "captures");
        fs::create_directories(rxE / "captures");
        fs::create_directories(home3);
        sv::Paths q = sv::paths();
        q.captures = home3.string();
        q.radio_recordings = {rxD.string(), rxE.string()};
        sv::set_paths(q);
        GreybeardConfig c = config(dir, "three", home3);
        Core core(CoreConfig{"STA-A", (dir / "three.db").string(), 3, 1, true}, std::make_unique<GreybeardModem>(c));
        core.set_services(test_services());
        core.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        const std::string text = "VZCZC\r\nRR STA-A DE STA-C #0021 3280300\r\nBT\r\nUNCLAS\r\nTWICE HEARD\r\nBT\r\nNNNN\r\n";
        burst(rxD / "captures", "20991231T002000Z_net-1", text);
        burst(rxE / "captures", "20991231T002000Z_net-1", text);
        auto plain_rows = [&] {
            int n = 0;
            for (auto& x : core.list(100))
                if (x.direction == "in" && x.id.rfind("PLAIN-", 0) == 0) ++n;
            return n;
        };
        auto dec_rows = [&] {
            int n = 0;
            for (auto& x : core.list(100))
                if (x.direction == "in" && x.id.rfind("DEC-", 0) == 0) ++n;
            return n;
        };
        const auto st = [&] { return lines_of(c.state_file); };
        auto both_read = [&] {
            int n = 0;
            for (auto& l : st())
                if (l.find("20991231T002000Z_net-1.modems.json") != std::string::npos) ++n;
            return n == 2;
        };
        CHECK(wait_for(both_read, 3000));
        CHECK(wait_for([&] { return plain_rows() >= 1; }, 3000));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(plain_rows() == 1);
        CHECK(dec_rows() == 1);
        for (auto& x : core.list(100))
            if (x.id.rfind("PLAIN-", 0) == 0) CHECK(x.state == "received" && x.src == "STA-C");
        core.stop();
    }

    fs::remove_all(dir);
    return check::report("test_all_captures");
}
