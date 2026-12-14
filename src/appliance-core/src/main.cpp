// appliance-core: the headless station service.
//
//   appliance-core --station A --tx-mode 600S --captures DIR --db-dir ./data
//   appliance-core --loopback-pair A,B --db-dir ./data --api-port 4100
//
// See README.md for every option.
#include "api_server.h"
#include "api_roundtrip.h"
#include "web_server.h"
#include "net.h"
#include "bbs.h"
#include "compose.h"
#include "config.h"
#include "records.h"
#include "settings.h"
#include "first_start.h"
#include "core.h"
#include "station.h"
#include "greybeard_modem.h"
#include "link_monitor.h"
#include "tuner.h"
#include "gale_key.h"
#include "station_view.h"
#include "ops.h"
#include "loopback_modem.h"
#include "s5066.h"
#include <algorithm>
#include <sstream>
#include "s5066_client.h"
#include "appa_modem.h"

#include <csignal>
#include <filesystem>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace pna;

namespace {

volatile std::sig_atomic_t g_stop = 0;
std::atomic<bool> g_stop_flag{false};  // the same, for first-start setup (lock-free)
void on_signal(int) {
    g_stop = 1;
    g_stop_flag.store(true);
}

std::mutex g_out_mu;
void log_line(const std::string& station, const std::string& text) {
    std::time_t t = std::time(nullptr);
    char ts[32];
    std::strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%SZ", std::gmtime(&t));
    std::lock_guard<std::mutex> g(g_out_mu);
    std::cout << ts << " [" << station << "] " << text << std::endl;
}

std::shared_ptr<const Services> g_services;  // read once at start

void usage() {
    std::cout <<
        "appliance-core: headless MARS station core\n\n"
        "  --config FILE         read settings from FILE first (key = value, the long\n"
        "                        options below without the dashes); options given\n"
        "                        on the command line win\n"
        "  --check-services DIR  validate every service table in DIR and stop\n"
        "  --check               check the settings, say what would run, and stop\n\n"
        "One station, greybeard-ale as the modem (separate programs, files only):\n"
        "  --station NAME        this station's call (A-Z 0-9 -)\n"
        "  --tx-mode MODE        gale-tx --mode, e.g. 600S (required)\n"
        "  --tx-level-dbfs N     test peak for gale-tx (-60 to 0, default set by gale-tx)\n"
        "  --tx-cmd PROG         gale-tx, or a stand-in (default gale-tx)\n"
        "  --tx-arg ARG          an argument put before gale-tx's own (repeatable)\n"
        "  --captures DIR        greybeard-ale's capture directory (watched; each service's\n"
        "                        capture folders are read too, never a radio recordings folder)\n"
        "  --captures-fallback DIR  its local fallback while the data store fails, watched\n"
        "                        too; a capture is taken once, from either (default none)\n"
        "  --outbox DIR          where burst WAVs go (default DB-DIR/outbox)\n"
        "  --db-dir DIR          the store, work files and state (default .)\n"
        "  --api-port N          local API on 127.0.0.1:N (default 4100)\n"
        "  --web-port N          the operator screen (gale-web) on 127.0.0.1:N: its files\n"
        "                        and a WebSocket at /ws on the same calls (default off)\n"
        "  --web-root DIR        gale-web's built files (default /opt/gale/web)\n\n"
        "One station, through the STANAG 5066 node (greybeard-ale's interface 7):\n"
        "  --station NAME        this station's call\n"
        "  --link s5066          send through the 5066 node instead of gale-tx\n"
        "  --s5066-peers FILE    CALL ADDRESS per line, e.g. STA-B 0.0.0.2 (required)\n"
        "  --s5066-port N        the node's SIS port on 127.0.0.1 (default 5066)\n"
        "  --s5066-sap N         SAP to bind, 0-15 (default 3, HMTP; same on every box)\n"
        "  --s5066-ttl SEC       time to live per send (default 600)\n"
        "  --s5066-confirm WHAT  node or client delivery confirmation (default node)\n"
        "  --s5066-broadcast HOW each: a copy to every station in the peers file\n"
        "                        (default); group: one copy to the all-stations address\n\n"
        "One station, through greybeard-ale's station controller over STANAG 5066 SIS:\n"
        "  --station NAME        this station's call\n"
        "  --link controller     write each frame and hand it down over SIS, one Unix\n"
        "                        socket per service that transmits: SAP 13 for the\n"
        "                        operator's y, SAP 14 for automatic sends (where the\n"
        "                        service's table allows an automatic mode).\n"
        "                        The controller runs gale-tx: no --tx-mode or --tx-cmd.\n"
        "                        Needs --captures and --controller-socket (its status,\n"
        "                        grant and revoke)\n"
        "  --controller-sis-dir DIR  where sis-<service>.sock are (default /run/gale-rx)\n"
        "  --s5066-ttl SEC       time to live per frame (default 600)\n\n"
        "One station, straight to the modem over 110D Appendix A (no 5066 node):\n"
        "  --station NAME        this station's call\n"
        "  --link appa           be the modem's DTE on its Appendix A TCP data socket\n"
        "  --appa-port N         the modem's data socket on 127.0.0.1 (default 3000)\n\n"
        "Two stations in one process, no modem:\n"
        "  --loopback-pair A,B   stations A and B wired back to back\n"
        "  --db-dir DIR          where their stores go (default .)\n"
        "  --api-port N          A answers on N, B on N+1\n"
        "  --web-port N          A's screen on N, B's on N+1\n"
        "  --loopback-bps N      simulated airtime (default 600, 0 = instant)\n\n"
        "Both:\n"
        "  --no-acks             do not answer received messages with an ACK\n"
        "  --max-attempts N      modem failures before a message fails (default 3)\n"
        "  --ack-timeout S       seconds to wait for an ack before sending again; 0: never (default 120)\n"
        "  --ack-retries N       sends after the first before a message waits as unacked (default 2)\n"
        "  --tx-gap S            quiet seconds after any send or receive before keying up\n"
        "                        (default 6; 0 with --loopback-pair)\n"
        "  --link-wait S         with --link-gate, give up on a message after S seconds\n"
        "                        without a link; requeue sends it again (default 0: wait)\n"
        "  --handling Z,O,P,R    minutes before an unsent message is logged as past its\n"
        "                        handling time (default 10,30,180,360; 0 turns one off)\n"
        "  --expire-h H          mark a message expired H hours after filing if still\n"
        "                        queued, held or unacked (default 0: never)\n"
        "  --parts-hold-h H      hold a long tape or bundle sent in parts H hours for its\n"
        "                        missing parts, then drop the incomplete set (default 72;\n"
        "                        0: hold forever)\n"
        "  --parts-resend-per-hour N  parts sent again from the resend queue, at most N\n"
        "                        an hour (default 12; 0: no cap)\n"
        "  --raw-rx-log on|off   keep every burst heard, as heard, in STATION.rx-raw/\n"
        "                        one file a day (default on)\n"
        "  --advisor PROG        a local program that explains compose fields and suggests\n"
        "                        wording (gets the request as one JSON argument; see\n"
        "                        docs/api.md). Without it the built-in guidance is used.\n"
        "  --advisor-arg ARG     an argument put before the request (repeatable)\n"
        "  --link-socket PATH    read link state from greybeard-ale: ale-scan --control's\n"
        "                        socket (status every --link-poll-ms, default 2000)\n"
        "  --link-gate           hold each message until greybeard-ale reports a link to\n"
        "                        its station (needs --link-socket)\n"
        "  --tuner-socket PATH   greybeard-ale's LDG tuner daemon (ldg-tuner/1); the\n"
        "                        tuner_* calls go there, and each channel's antenna\n"
        "                        ports with them (default: no tuner)\n"
        "  --controller-socket PATH  greybeard-ale's station controller (gale-rx): the\n"
        "                        core hands it each burst in the outbox (the operator's\n"
        "                        y, or a standing mode), never the radio itself (default\n"
        "                        /run/gale-rx/control.sock; none: nothing is keyed).\n"
        "                        --gale-key-socket is read as it for one release\n"
        "  --controller-timeout-ms N  how long to wait for the controller to accept a\n"
        "                        send (default 5000; never the key itself)\n"
        "  --services-dir DIR    the service tables, one SERVICE.json each (default\n"
        "                        /etc/greybeard-ale/services; greybeard-ale docs/services.md)\n"
        "  --services-unlocked   a test stand: the tables need not be root's (never on a\n"
        "                        station)\n"
        "  --rx-service S        the service of traffic heard on a link that names no\n"
        "                        channel (loopback, STANAG 5066, Appendix A; default none)\n"
        "  --rx-schedule-dir DIR  write gale-rx's net_schedule.txt and slot-channels.txt\n"
        "                        there from the net schedules, on every change (default:\n"
        "                        none written; docs/formats.md)\n"
        "  --roundtrip-dir DIR   greybeard-ale's round-trip test summaries, read by\n"
        "                        roundtrip_status (default /var/lib/gale-roundtrip)\n"
        "  --roundtrip-trigger PATH  the file roundtrip_start creates to start\n"
        "                        gale-roundtrip.service through its path unit (default\n"
        "                        /run/gale-roundtrip/start)\n"
        "  --lock KIND           refuse every change to a kind of record from the kiosk\n"
        "                        (repeatable): channels, schedule, book, key-tape, cipher,\n"
        "                        cards, handouts, forms, guide, bbs-rules\n"
        "  --book-auto-add-heard yes|no  add stations heard to the book, in the service of\n"
        "                        the channel heard on (default no; the operator sets it)\n"
        "  --help-unit NAME      this unit's name for GUIDE's Ask: alpha-NN, gangleri or har\n"
        "                        (help_ask is refused until it is set)\n"
        "  --help-runner HOST:PORT  the local help runner (default 127.0.0.1:7381)\n"
        "  --help-timeout-s N    seconds to wait for the help runner (default 330)\n"
        "  --scan-via controller|scanner  with --link controller, the scan is asked of the\n"
        "                        station controller (default) or, until it carries it,\n"
        "                        of ale-scan's own --link-socket\n"
        "  --services LIST       the services worked (default: every table marked worked;\n"
        "                        the operator sets it from the kiosk)\n\n"
        "The radio side, read for gale-web (station_view.h; channels go by name, never\n"
        "by frequency). Each defaults to GALE-DIR/its usual name; a file that isn't\n"
        "there (the store not mounted) is reported, never an error:\n"
        "  --gale-dir DIR        greybeard-ale's local folder (default .)\n"
        "  --words PREFIX        word log: PREFIX itself, the newest PREFIX-YYYYMMDD.jsonl\n"
        "                        or PREFIX.jsonl (default GALE-DIR/words)\n"
        "  --scan-log FILE       ale-scan.log         --wwv-dir DIR   wwv/\n"
        "  --gps-status FILE     gps/status.json      --health-file FILE  health.json\n"
        "  --idle-cpu-file FILE  health sampler notice\n"
        "  --engine-status FILE  engine_status.json   --lqa-db FILE   lqa.sqlite (read only)\n"
        "  --favourites FILE     favourites.txt       --own-address FILE  own_address.txt\n"
        "  --scan-plan FILE      plans/scan.plan (channel labels)\n"
        "  --terminal-dir DIR    the station's directory on the data store: <terminal>/ in a\n"
        "                        service table's data folders (default GALE-DIR)\n"
        "  --SERVICE-own-address FILE  one service's identity file (default: its table's\n"
        "                        keying.identity_file under GALE-DIR; identity_set writes it)\n"
        "  --SERVICE-words PREFIX  one service's word log (default: its table's\n"
        "                        data.word_log folder, words-YYYYMMDD.jsonl in it)\n"
        "  --modem-rx DIR        the receive event log's day files (default GALE-DIR/modem-rx;\n"
        "                        modem-rx beside each radio's recordings folder is read too)\n"
        "  --radio-table FILE    the station controller's radio table, read only: which\n"
        "                        radios receive and which program keys each (default\n"
        "                        /etc/greybeard-ale/radios.json; empty: none read)\n"
        "  --modem-rx-fallback DIR  its writer's fallback while the store fails (default: not read)\n"
        "  --radio-file FILE     radio.json           (captures: --captures, else GALE-DIR/captures)\n"
        "  --radio-recordings DIR  a radio's recordings folder, as its receive recorder publishes\n"
        "                        it (recordings below it, listings in captures/); any number,\n"
        "                        repeated or with commas. Also read: each such folder under\n"
        "                        --terminal-dir\n"
        "  --store-root DIR      the data store's mount point: replies say whether it is\n"
        "                        mounted (default: not checked)\n";
    // One line for each service table found, so an installer can see each flag.
    if (g_services && !g_services->all().empty()) {
        std::cout << "\nThe service tables found (" << g_services->dir() << "):\n";
        for (const Service* x : g_services->all())
            std::cout << "  --" << x->name << "-words PREFIX  --" << x->name << "-own-address FILE\n";
    }
}

struct Station {
    std::unique_ptr<Core> core;
    std::unique_ptr<ApiServer> api;
    std::unique_ptr<WebServer> web;

    Station() = default;
    Station(Station&&) = default;
    Station& operator=(Station&&) = default;
    // Every way out of main, a failed start included, stops what runs in
    // order: the screen and the API, then the BBS (its thread reads the
    // core), then the core.
    ~Station() {
        if (web) web->stop();
        if (api) api->stop();
        if (core) bbs::stop(*core);
        if (core) core->stop();
    }
};

std::shared_ptr<LinkMonitor> g_link;
std::vector<Core*> g_cores;  // every station's core: the services worked go to each
std::map<std::string, std::string> g_service_words, g_service_own;
std::string g_scan_via = "controller";  // --scan-via: controller (with link = controller) or scanner  // --SERVICE-words, --SERVICE-own-address
std::string g_tuner_socket;
std::string g_rx_schedule_dir;          // ask 28: "" writes no gale-rx schedule file
RoundtripConfig g_roundtrip;            // --roundtrip-dir, --roundtrip-trigger
std::vector<std::string> g_lock_kinds;  // ask 26: kinds of record the host locked
std::string g_gale_key_socket = kControllerSocket;  // the controller's socket (old name kept)
int g_gale_key_timeout_ms = kControllerTimeoutMs;
std::string g_services_dir = "/etc/greybeard-ale/services";
bool g_services_unlocked = false;
std::string g_rx_service;  // the service of a channel-less link's traffic
std::shared_ptr<GaleKey> g_gale_key;  // for the greybeard-ale station only: its bursts are in the outbox
sv::Paths g_view = [] {  // the radio side's files (station_view.h)
    sv::Paths p;
    p.radio_table = "/etc/greybeard-ale/radios.json";  // the station controller's own default
    return p;
}();
bool g_link_gate = false;
int g_ack_timeout = 120, g_ack_retries = 2, g_tx_gap = 6;
bool g_tx_gap_set = false;
int g_link_wait = 0, g_expire_h = 0, g_parts_hold_h = 72, g_parts_resend = 12;
int g_handling[4] = {10, 30, 180, 360};
bool g_raw_rx = true;
int g_web_port = 0;  // 0: no web port
std::string g_web_root = "/opt/gale/web";

// The operator screen's web port (web_server.h) for one handler. Off when
// --web-port isn't given; a web root that isn't there only means every file
// is 404, so the screen's socket still works for a dev server elsewhere.
std::unique_ptr<WebServer> start_web(const std::string& who, uint16_t port, WebServer::Handler h) {
    auto web = std::make_unique<WebServer>(port, g_web_root, std::move(h));
    if (!web->start()) {
        log_line(who, "cannot open web port " + std::to_string(port));
        return nullptr;
    }
    log_line(who, "web screen on http://127.0.0.1:" + std::to_string(port) + "/ (files from " + g_web_root +
                      (web->root_ok() ? ")" : ", which isn't a directory: files are 404)"));
    return web;
}

// "10,30,180,360": handling minutes for FLASH, IMMEDIATE, PRIORITY, ROUTINE.
bool parse_handling(const std::string& v, int out[4]) {
    std::istringstream in(v);
    std::string part;
    int n = 0;
    while (std::getline(in, part, ',')) {
        if (n == 4 || part.empty() || part.find_first_not_of("0123456789") != std::string::npos) return false;
        out[n++] = std::stoi(part);
    }
    return n == 4;
}

// The scanner's capture folders, for the greybeard modem's reader: those of
// the folders captures_list reads (sv::decode_folders), never a radio
// recordings folder's captures/.
std::vector<ListingDir> station_listing_dirs() {
    std::vector<ListingDir> out;
    for (auto& f : sv::decode_folders(g_services.get(), sv::paths())) out.push_back({f.dir, f.pair});
    return out;
}

bool start_station(Station& s, CoreConfig cfg, std::unique_ptr<ModemDriver> modem, uint16_t port,
                   uint16_t web_port = 0) {
    std::string name = cfg.station;
    std::string db = cfg.db_path;
    cfg.link_gate = g_link_gate;
    cfg.ack_timeout_s = g_ack_timeout;
    cfg.rx_service = g_rx_service;
    cfg.ack_retries = g_ack_retries;
    cfg.tx_gap_s = g_tx_gap;
    cfg.link_wait_s = g_link_wait;
    cfg.expire_h = g_expire_h;
    cfg.parts_hold_s = g_parts_hold_h * 3600;
    cfg.parts_resend_per_hour = g_parts_resend;
    for (int i = 0; i < 4; ++i) cfg.handling_min[i] = g_handling[i];
    if (g_raw_rx)
        cfg.raw_rx_dir = (db.size() > 3 && db.compare(db.size() - 3, 3, ".db") == 0 ? db.substr(0, db.size() - 3) : db) +
                         ".rx-raw";
    s.core = std::make_unique<Core>(std::move(cfg), std::move(modem));
    // The station book (address book, nets, duty, log, reports) in the same file.
    s.core->set_ops(std::make_shared<Ops>(name, db));
    s.core->set_services(g_services);
    s.core->set_services_on(settings::services_worked());
    g_cores.push_back(s.core.get());
    if (g_link) s.core->set_link_monitor(g_link);
    // The LDG tuner (tuner.h). Transmit stays pinned to gale-tx/WAV: the core
    // keys nothing, holds no keyer and refuses a tune.
    if (!g_tuner_socket.empty()) {
        auto tk = std::make_shared<TunerKeying>(std::make_shared<TunerSocket>(g_tuner_socket));
        tk->set_log([name](const std::string& t) { log_line(name, t); });
        s.core->set_tuner(tk);
    }
    // Codress keys beside the database: STATION.keys (keys.h).
    {
        std::string kp = db.size() > 3 && db.compare(db.size() - 3, 3, ".db") == 0 ? db.substr(0, db.size() - 3) : db;
        auto kr = std::make_shared<keys::Keyring>(kp + ".keys");
        std::string err;
        if (!kr->load(&err)) log_line(name, "codress keys not loaded (" + err + "): import the key tape again");
        s.core->set_keyring(kr);
        // The cipher slot (cipher_slot.h): the net's module if one was
        // installed from a handout packet, else our own pna-aes.
        std::string cd = kp + ".cipher";
        s.core->set_cipher_dir(cd);
        auto slot = cipher::load_installed(cd);
        if (!slot->usable()) log_line(name, slot->why_unusable());
        else if (!slot->is_builtin())
            log_line(name, "cipher slot: " + slot->info().name + " " + slot->info().version + " from the net's packet");
        s.core->set_cipher(slot);
        // The station's own keypair (station.h): made here the first time.
        auto id = std::make_shared<station::Identity>();
        bool exists = false;
        std::string ip = kp + ".id";
        if (!station::load_identity(ip, *id, &exists, &err)) {
            log_line(name, "station keys not loaded (" + err + ")");
        } else if (!exists || id->station != name) {
            if (exists) log_line(name, "station keys in " + ip + " are for " + id->station + ", not " + name + ": left alone");
            else if (station::make_identity(name, static_cast<int64_t>(std::time(nullptr)), *id, &err) &&
                     station::save_identity(ip, *id, &err))
                log_line(name, "station keys made: fingerprint " + station::fingerprint(station::card_of(*id)));
            else log_line(name, "station keys not made (" + err + ")");
        }
        if (!id->station.empty() && id->station == name) s.core->set_identity(id, ip);
    }
    s.core->on_log([name](const std::string& t) { log_line(name, t); });
    if (g_gale_key) s.core->set_gale_key(g_gale_key);
    // The BBS opens (and brings its tables up to date) before the core's
    // threads start writing to the same file.
    bbs::engine(*s.core);
    s.core->start();
    bbs::start(*s.core);  // machine mode and routing (bbs.h); off until the operator turns them on
    s.api = std::make_unique<ApiServer>(*s.core, port);
    if (!s.api->start()) {
        log_line(name, "cannot open API port " + std::to_string(port));
        return false;
    }
    log_line(name, "API on 127.0.0.1:" + std::to_string(port));
    if (web_port) {
        Core* core = s.core.get();
        s.web = start_web(name, web_port, [core](const std::string& line) { return ApiServer::handle(*core, line); });
        if (!s.web) return false;
    }
    return true;
}

// A program named on its own is looked for on PATH, as the service will.
std::string find_program(const std::string& prog) {
    if (prog.find('/') != std::string::npos) return ::access(prog.c_str(), X_OK) == 0 ? prog : "";
    const char* path = std::getenv("PATH");
    std::string p = path ? path : "";
    size_t start = 0;
    while (start <= p.size()) {
        size_t end = p.find(':', start);
        std::string dir = p.substr(start, end == std::string::npos ? std::string::npos : end - start);
        std::string full = (dir.empty() ? "." : dir) + "/" + prog;
        if (::access(full.c_str(), X_OK) == 0) return full;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return "";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--check-services") {
        const bool unlocked = argc == 4 && std::string(argv[3]) == "--services-unlocked";
        if ((argc != 3 && !unlocked) || argv[2][0] == '\0' || argv[2][0] == '-') {
            std::cerr << "usage: appliance-core --check-services DIR [--services-unlocked]\n";
            return 2;
        }
        Services::Options opt;
        opt.require_root = !unlocked;
        std::vector<std::string> refused;
        auto tables = Services::load(argv[2], opt, &refused);
        for (const auto& reason : refused) std::cerr << "services: " << reason << "\n";
        if (tables->all().empty()) {
            std::cerr << "services: no valid tables\n";
            return 1;
        }
        return refused.empty() ? 0 : 1;
    }
    std::string pair, db_dir = ".", station, tx_mode, tx_level_dbfs, captures, captures_fallback, outbox;
    std::string tx_prog = "gale-tx";
    std::vector<std::string> tx_args;
    std::string advisor_prog;
    std::vector<std::string> advisor_args;
    uint16_t api_port = 4100;
    int loop_bps = 600;
    bool acks = true;
    int max_attempts = 3;
    std::string link_socket;
    int link_poll_ms = 2000;
    bool link_gate = false;
    std::string link_kind = "burst";
    S5066Config s5066;
    SisLinkConfig sis;
    AppaConfig appa;

    bool check_only = false;
    std::string config_path;
    // The config file's settings come first, so the command line wins.
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "--config" && i + 1 < argc) config_path = argv[i + 1];
    if (!config_path.empty()) {
        std::string err;
        if (!read_config(config_path, &args, &err)) {
            std::cerr << "config: " << err << "\n";
            return 2;
        }
    }
    std::vector<std::string> config_args = args, cli_args;
    for (int i = 1; i < argc; ++i) cli_args.push_back(argv[i]);
    args.insert(args.end(), cli_args.begin(), cli_args.end());
    // The operator's own settings (settings.h), read last so the kiosk's word
    // stands. A line no longer valid is skipped, never a reason not to start.
    auto config_map = settings::args_map(config_args), cli_map = settings::args_map(cli_args);
    auto from = [&](const char* k, const std::string& def) {
        if (cli_map.count(k)) return cli_map[k];
        if (config_map.count(k)) return config_map[k];
        return def;
    };
    {
        // The service tables, read once at start (services.h), before the
        // operator's settings: the services worked are checked against them.
        // A refused file is said and skipped; the other services still load.
        g_services_dir = from("services-dir", g_services_dir);
        // A flag, not a settings row: read from the arguments themselves.
        g_services_unlocked = std::find(args.begin(), args.end(), "--services-unlocked") != args.end();
        Services::Options so;
        so.require_root = !g_services_unlocked;
        std::vector<std::string> refused;
        g_services = Services::load(g_services_dir, so, &refused);
        for (auto& r : refused) std::cerr << "services: " << r << "\n";
        settings::set_services(g_services, [](const std::vector<std::string>& on) {
            for (Core* c : g_cores) c->set_services_on(on);
            return g_link ? g_link->set_services_on(on) : std::string("no station controller carries the scan");
        });
    }
    std::vector<std::string> op_skipped;
    auto op_map = settings::load_operator(from("db-dir", "."), &op_skipped);
    for (auto& why : op_skipped)
        std::cerr << "operator settings (" << settings::operator_file(from("db-dir", ".")) << "), skipped " << why
                  << "\n";
    {
        auto ov = settings::overlay_args(op_map);
        args.insert(args.end(), ov.begin(), ov.end());
    }

    for (size_t i = 0; i < args.size(); ++i) {
        std::string a = args[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= args.size()) {
                std::cerr << a << " needs a value\n";
                std::exit(2);
            }
            return args[++i];
        };
        try {
            if (a == "--help" || a == "-h") {
                usage();
                return 0;
            } else if (a == "--config") next();
            else if (a == "--check") check_only = true;
            else if (a == "--api-port") api_port = static_cast<uint16_t>(std::stoi(next()));
            else if (a == "--web-port") {
                g_web_port = std::stoi(next());
                if (g_web_port < 1 || g_web_port > 65535) {
                    std::cerr << "--web-port: 1 to 65535\n";
                    return 2;
                }
            } else if (a == "--web-root") g_web_root = next();
            else if (a == "--loopback-pair") pair = next();
            else if (a == "--station") station = next();
            else if (a == "--tx-mode") tx_mode = next();
            else if (a == "--tx-level-dbfs") {
                tx_level_dbfs = next();
                std::istringstream in(tx_level_dbfs);
                double level;
                if (!(in >> level) || !in.eof() || !(level >= -60 && level <= 0)) {
                    std::cerr << "--tx-level-dbfs: a number from -60 to 0\n";
                    return 2;
                }
            } else if (a == "--tx-cmd") tx_prog = next();
            else if (a == "--tx-arg") tx_args.push_back(next());
            else if (a == "--captures") captures = next();
            else if (a == "--captures-fallback") captures_fallback = next();
            else if (a == "--outbox") outbox = next();
            else if (a == "--db-dir") db_dir = next();
            else if (a == "--loopback-bps") loop_bps = std::stoi(next());
            else if (a == "--no-acks") acks = false;
            else if (a == "--acks") acks = true;
            else if (a == "--no-link-gate") link_gate = false;
            else if (a == "--rx-schedule-dir") g_rx_schedule_dir = next();
            else if (a == "--roundtrip-dir") g_roundtrip.dir = next();
            else if (a == "--roundtrip-trigger") g_roundtrip.trigger = next();
            else if (a == "--lock") g_lock_kinds.push_back(next());
            else if (a == "--world" || a == "--tx-world" || a == "--services" || a == "--ptt-line" || a == "--cat-ptt" ||
                     a == "--engineering-readouts" || a == "--keying-file" || a == "--book-auto-add-heard" ||
                     a == "--help-unit" || a == "--help-runner" || a == "--help-timeout-s") {
                // Read by settings.h (the keying rows are gale-key's): checked below.
                std::string v = next(), norm, why;
                if (const settings::Row* r = settings::find(a.substr(2)); r && r->cls == "operator" &&
                                                                          !settings::check(*r, v, &norm, &why)) {
                    std::cerr << a << ": " << why << "\n";
                    return 2;
                }
            }
            else if (a == "--max-attempts") max_attempts = std::stoi(next());
            else if (a == "--ack-timeout") g_ack_timeout = std::stoi(next());
            else if (a == "--ack-retries") g_ack_retries = std::stoi(next());
            else if (a == "--link-wait") g_link_wait = std::stoi(next());
            else if (a == "--expire-h") g_expire_h = std::stoi(next());
            else if (a == "--parts-hold-h") g_parts_hold_h = std::stoi(next());
            else if (a == "--parts-resend-per-hour") g_parts_resend = std::stoi(next());
            else if (a == "--handling") {
                if (!parse_handling(next(), g_handling)) {
                    std::cerr << "--handling: four minute counts, FLASH,IMMEDIATE,PRIORITY,ROUTINE, e.g. 10,30,180,360\n";
                    return 2;
                }
            } else if (a == "--raw-rx-log") {
                std::string v = next();
                if (v == "on") g_raw_rx = true;
                else if (v == "off") g_raw_rx = false;
                else {
                    std::cerr << "--raw-rx-log: on or off\n";
                    return 2;
                }
            }
            else if (a == "--tx-gap") {
                g_tx_gap = std::stoi(next());
                g_tx_gap_set = true;
            }
            else if (a == "--advisor") advisor_prog = next();
            else if (a == "--advisor-arg") advisor_args.push_back(next());
            else if (a == "--link-socket") link_socket = next();
            else if (a == "--tuner-socket") g_tuner_socket = next();
            else if (a == "--controller-socket" || a == "--gale-key-socket") g_gale_key_socket = next();
            else if (a == "--services-dir") g_services_dir = next();
            else if (a == "--services-unlocked") g_services_unlocked = true;
            else if (a == "--rx-service") g_rx_service = next();
            else if (a == "--controller-timeout-ms" || a == "--gale-key-timeout-ms") {
                g_gale_key_timeout_ms = std::stoi(next());
                if (g_gale_key_timeout_ms < 100 || g_gale_key_timeout_ms > 60000) {
                    std::cerr << a << ": 100 to 60000\n";
                    return 2;
                }
            }
            else if (a == "--gale-dir") g_view.gale_dir = next();
            else if (a == "--words") g_view.words = next();
            else if (a == "--scan-log") g_view.scan_log = next();
            else if (a == "--wwv-dir") g_view.wwv_dir = next();
            else if (a == "--gps-status") g_view.gps = next();
            else if (a == "--health-file") g_view.health = next();
            else if (a == "--idle-cpu-file") g_view.idle_cpu = next();
            else if (a == "--engine-status") g_view.engine_status = next();
            else if (a == "--lqa-db") g_view.lqa_db = next();
            else if (a == "--favourites") g_view.favourites = next();
            else if (a == "--own-address") g_view.own = next();
            else if (a == "--terminal-dir") g_view.terminal_dir = next();
            else if (a == "--scan-via") {
                g_scan_via = next();
                if (g_scan_via != "controller" && g_scan_via != "scanner") {
                    std::cerr << "--scan-via: controller or scanner\n";
                    return 2;
                }
            }
            else if (a.size() > 2 && a.rfind("--", 0) == 0 && service_path_key(a.substr(2))) {
                // --SERVICE-words, --SERVICE-own-address: checked against the tables below.
                const std::string k = a.substr(2);
                const bool words = k.size() > 6 && k.compare(k.size() - 6, 6, "-words") == 0;
                const std::string svc = k.substr(0, k.size() - (words ? 6 : 12));
                (words ? g_service_words : g_service_own)[svc] = next();
            }
            else if (a == "--modem-rx") g_view.modem_rx = next();
            else if (a == "--modem-rx-fallback") g_view.modem_rx_fallback = next();
            else if (a == "--scan-plan") g_view.scan_plan = next();
            else if (a == "--radio-file") g_view.radio = next();
            else if (a == "--radio-recordings") {
                // Any number: repeated, or one value with commas.
                std::string v = next(), one;
                std::istringstream in(v);
                while (std::getline(in, one, ','))
                    if (!one.empty()) g_view.radio_recordings.push_back(one);
            }
            else if (a == "--store-root") g_view.store_root = next();
            else if (a == "--radio-table") g_view.radio_table = next();
            else if (a == "--link-poll-ms") link_poll_ms = std::stoi(next());
            else if (a == "--link-gate") link_gate = true;
            else if (a == "--link") link_kind = next();
            else if (a == "--controller-sis-dir") sis.dir = next();
            else if (a == "--s5066-peers") s5066.peers_file = next();
            else if (a == "--appa-port") appa.port = static_cast<uint16_t>(std::stoi(next()));
            else if (a == "--s5066-port") s5066.port = static_cast<uint16_t>(std::stoi(next()));
            else if (a == "--s5066-sap") {
                int v = std::stoi(next());
                if (v < 0 || v > 15) {
                    std::cerr << "--s5066-sap: 0 to 15\n";
                    return 2;
                }
                s5066.sap = static_cast<uint8_t>(v);
            } else if (a == "--s5066-ttl") sis.ttl_seconds = s5066.ttl_seconds = static_cast<uint32_t>(std::stoul(next()));
            else if (a == "--s5066-confirm") {
                std::string v = next();
                if (v == "node") s5066.confirm = s5066::kNodeConfirm;
                else if (v == "client") s5066.confirm = s5066::kClientConfirm;
                else {
                    std::cerr << "--s5066-confirm: node or client\n";
                    return 2;
                }
            } else if (a == "--s5066-broadcast") {
                std::string v = next();
                if (v == "each") s5066.broadcast_each_peer = true;
                else if (v == "group") s5066.broadcast_each_peer = false;
                else {
                    std::cerr << "--s5066-broadcast: each or group\n";
                    return 2;
                }
            }
            else {
                std::cerr << "unknown option " << a << " (try --help)\n";
                return 2;
            }
        } catch (const std::exception&) {
            std::cerr << a << " needs a number\n";
            return 2;
        }
    }

    if (link_kind != "burst" && link_kind != "controller" && link_kind != "s5066" && link_kind != "appa") {
        std::cerr << "--link: burst, controller, s5066 or appa\n";
        return 2;
    }
    // --rx-service is for a link that names no channel. A station's burst or
    // controller link reads captures (both need --captures below), and its
    // traffic takes its capture's channel's service. A loopback pair reads no
    // capture on any --link, so it keeps the --rx-service it was given.
    if (!g_rx_service.empty() && pair.empty() && (link_kind == "burst" || link_kind == "controller")) {
        std::cerr << "rx-service: ignored on link " << link_kind
                  << " (heard traffic takes the service of its capture's channel)\n";
        g_rx_service.clear();
    }
    if (link_gate && link_socket.empty()) {
        if (op_map.count("link-gate")) {
            // The operator's setting never stops the core: it waits for a link socket.
            std::cerr << "operator settings: link-gate needs a link socket (link-socket in appliance.conf); "
                         "sending without it\n";
            link_gate = false;
        } else {
            std::cerr << "--link-gate needs --link-socket\n";
            return 2;
        }
    }
    {
        settings::Start st;
        st.db_dir = db_dir;
        st.gale_dir = g_view.gale_dir.empty() ? "." : g_view.gale_dir;
        st.config = config_map;
        st.cli = cli_map;
        st.op = op_map;
        st.keys = first_start::core_setup().keys;
        settings::init(st);
        std::string why;
        if (!records::set_locked(g_lock_kinds, &why)) {
            std::cerr << why << "\n";
            return 2;
        }
        if (!check_only && !settings::write_keying(static_cast<int64_t>(std::time(nullptr)), &why))
            std::cerr << "keying settings: " << why << " (gale-key reads them from keying_settings)\n";
    }
    {
        sv::Paths vp = g_view;
        for (auto* m : {&g_service_words, &g_service_own})
            for (auto& [svc, _] : *m)
                if (!g_services->valid(svc)) {
                    std::cerr << "--" << svc << (m == &g_service_words ? "-words" : "-own-address") << ": "
                              << no_table(svc) << "\n";
                    return 2;
                }
        vp.service_words = g_service_words;
        vp.service_own = g_service_own;
        if (vp.captures.empty()) vp.captures = captures;
        vp.captures_fallback = captures_fallback;
        sv::set_paths(vp);
        set_roundtrip_config(g_roundtrip);
    }
    {
        // The service tables, as read above.
        std::string names;
        for (const Service* x : g_services->all()) names += (names.empty() ? "" : ", ") + x->name;
        std::cerr << "services: " << (names.empty() ? std::string("none: every send is refused") : names) << " ("
                  << g_services_dir << ")\n";
        if (!g_rx_service.empty() && !g_services->valid(g_rx_service)) {
            std::cerr << "--rx-service: " << no_table(g_rx_service) << "\n";
            return 2;
        }
    }
    // The scanner: with the station controller (link = controller) the core
    // asks the controller for the scan (scan_status, scan_*, services_on),
    // never the scanner; otherwise ale-scan's own socket (--link-socket).
    if (link_kind == "controller" && g_scan_via == "controller" && !g_gale_key_socket.empty() &&
        g_gale_key_socket != "none") {
        // Said at the start only, never in --check: the launcher reads --check's
        // first line as the settings line, and this is no refusal.
        if (!check_only && !link_socket.empty() && link_socket != g_gale_key_socket)
            std::cerr << "link-socket: not read; the scanner is reached through the station controller ("
                      << g_gale_key_socket << ")\n";
        g_link = std::make_shared<LinkMonitor>(g_gale_key_socket, link_poll_ms < 200 ? 200 : link_poll_ms, true);
        g_link->start();
        g_link_gate = link_gate;
        if (!check_only) {
            const std::string told = g_link->set_services_on(settings::services_worked());
            std::cerr << "services worked: said to the station controller: " << told << "\n";
        }
    } else if (!link_socket.empty()) {
        g_link = std::make_shared<LinkMonitor>(link_socket, link_poll_ms < 200 ? 200 : link_poll_ms);
        g_link->start();
        g_link_gate = link_gate;
    }
    if (!advisor_prog.empty()) {
        std::vector<std::string> argv_adv{advisor_prog};
        argv_adv.insert(argv_adv.end(), advisor_args.begin(), advisor_args.end());
        pna::compose::set_advisor(pna::compose::program_advisor(argv_adv));
    } else if (!advisor_args.empty()) {
        std::cerr << "--advisor-arg needs --advisor\n";
        return 2;
    }

    if (g_web_port) {
        int last_api = pair.empty() ? api_port : api_port + 1, last_web = pair.empty() ? g_web_port : g_web_port + 1;
        if (last_web > 65535 || (g_web_port <= last_api && api_port <= last_web)) {
            std::cerr << "--web-port: pick a port apart from the API port" << (pair.empty() ? "" : "s") << "\n";
            return 2;
        }
    }

    // No call in the settings or on the command line: the one set at first
    // start (first_start.h), if there is one.
    bool first_start_needed = false;
    if (pair.empty() && station.empty()) {
        std::string saved;
        if (first_start::saved_call(db_dir, saved)) station = saved;
        else first_start_needed = true;
    }

    if (check_only) {
        // Say what would run and what stands in the way, then stop.
        namespace fs = std::filesystem;
        std::vector<std::string> problems, notes;
        std::cout << "appliance-core settings" << (config_path.empty() ? "" : " from " + config_path) << "\n";
        if (!pair.empty()) {
            std::cout << "  practice pair  " << pair << " on the loopback modem, no radio\n"
                      << "  API            127.0.0.1:" << api_port << " and " << api_port + 1 << "\n";
        } else if (!station.empty() || first_start_needed) {
            if (first_start_needed) {
                std::cout << "  station        (not set: the first start asks for it on the API)\n";
                notes.push_back("no station call yet: appliance-core waits on 127.0.0.1:" + std::to_string(api_port) +
                                " for setup_station (appliance-cli setup CALL), then starts");
            } else if (!valid_station(station) || is_broadcast(station)) {
                problems.push_back("station \"" + station + "\": use A-Z, digits and -, at most 16, not ALL");
            }
            if (!first_start_needed) std::cout << "  station        " << station << "\n";
            if (link_kind == "s5066") {
                std::cout << "  link           STANAG 5066 node at 127.0.0.1:" << s5066.port << ", SAP "
                          << int(s5066.sap) << "\n";
                std::map<std::string, uint32_t> peers;
                std::string perr;
                if (s5066.peers_file.empty()) problems.push_back("s5066-peers isn't set (CALL ADDRESS per line)");
                else if (!s5066::read_peers(s5066.peers_file, peers, &perr)) problems.push_back("s5066-peers: " + perr);
                else std::cout << "  5066 peers     " << peers.size() << " stations in " << s5066.peers_file << "\n";
                notes.push_back("the 5066 node is looked for at start and every few seconds after; it needn't be up now");
            } else if (link_kind == "controller") {
                std::cout << "  link           the station controller over STANAG 5066 SIS, " << sis.dir
                          << "/sis-<service>.sock (SAP 13 operator, SAP 14 automatic)\n";
                if (!tx_mode.empty() || tx_prog != "gale-tx")
                    notes.push_back("tx-mode and tx-cmd are not used with link controller: the controller runs gale-tx");
                for (const Service* x : g_services->all())
                    if (x->transmit) {
                        std::error_code sec;
                        std::string sp = sis.dir + "/sis-" + x->name + ".sock";
                        if (!fs::exists(sp, sec))
                            notes.push_back("no SIS socket at " + sp + " yet: until the controller serves it, " + x->name +
                                            " frames stay written");
                    }
                std::cout << "  captures       " << (captures.empty() ? "(not set)" : captures) << "\n";
                std::error_code ec;
                if (captures.empty()) problems.push_back("captures isn't set (greybeard-ale's capture directory)");
                else if (!fs::is_directory(captures, ec)) problems.push_back("captures: " + captures + " isn't a directory");
            } else if (link_kind == "appa") {
                std::cout << "  link           110D Appendix A modem at 127.0.0.1:" << appa.port
                          << " (the waveform is the modem's setting)\n";
                notes.push_back("the modem is looked for at start and every few seconds after; it needn't be up now");
            } else {
                std::cout << "  modem          greybeard-ale, gale-tx mode " << (tx_mode.empty() ? "(not set)" : tx_mode)
                          << "\n";
                if (!tx_level_dbfs.empty()) std::cout << "  tx-level-dbfs  " << tx_level_dbfs << "\n";
                if (tx_mode.empty()) problems.push_back("tx-mode isn't set (the gale-tx mode, like 600S)");
                std::string tx = find_program(tx_prog);
                std::cout << "  gale-tx        " << (tx.empty() ? tx_prog + " (not found)" : tx) << "\n";
                if (tx.empty())
                    problems.push_back("tx-cmd: " + tx_prog + " isn't found; give its full path, as the service " +
                                       "may not have your PATH");
                std::cout << "  captures       " << (captures.empty() ? "(not set)" : captures) << "\n";
                std::error_code ec;
                if (captures.empty()) problems.push_back("captures isn't set (greybeard-ale's capture directory)");
                else if (!fs::is_directory(captures, ec)) problems.push_back("captures: " + captures + " isn't a directory");
                if (!captures_fallback.empty()) {
                    std::cout << "  fallback       " << captures_fallback << " (captures while the store fails)\n";
                    if (!fs::is_directory(captures_fallback, ec))
                        notes.push_back("captures-fallback " + captures_fallback + " isn't there yet; it is made at the first start");
                }
            }
            std::cout << "  API            127.0.0.1:" << api_port << "\n";
            if (g_web_port) {
                std::error_code wec;
                std::cout << "  web screen     http://127.0.0.1:" << g_web_port << "/ from " << g_web_root << "\n";
                if (!fs::is_directory(g_web_root, wec))
                    notes.push_back("web-root " + g_web_root + " isn't a directory yet: the screen's files are 404 until gale-web is installed there");
            }
        } else {
            problems.push_back("set station (this station's call), or loopback-pair to practise with no radio");
        }
        std::error_code ec;
        std::cout << "  data           " << db_dir << "\n";
        if (fs::exists(db_dir, ec)) {
            if (!fs::is_directory(db_dir, ec)) problems.push_back("db-dir: " + db_dir + " isn't a directory");
            else if (::access(db_dir.c_str(), W_OK) != 0) problems.push_back("db-dir: " + db_dir + " can't be written");
        } else {
            notes.push_back("db-dir " + db_dir + " doesn't exist yet; it is made at the first start");
        }
        if (!link_socket.empty()) {
            std::cout << "  link state     " << link_socket << (link_gate ? ", messages wait for a link" : "") << "\n";
            if (!fs::exists(link_socket, ec))
                notes.push_back("the link socket isn't there yet: start greybeard-ale's ale-scan with --control");
        } else {
            std::cout << "  link state     not read (no link-socket)\n";
        }
        {
            sv::Paths vp = g_view;
            if (vp.captures.empty()) vp.captures = captures;
            vp = vp.resolved();
            std::cout << "  radio side     " << vp.gale_dir << " (words " << vp.words << ", scan log " << vp.scan_log
                      << ", captures " << vp.captures << ")\n";
            if (!vp.store_root.empty()) {
                bool there = fs::is_directory(vp.store_root, ec);
                std::cout << "  data store     " << vp.store_root << (there ? "" : " (not there)") << "\n";
                if (!there) notes.push_back("store-root " + vp.store_root + " isn't there: the radio side reads report it");
            }
        }
        if (!g_tuner_socket.empty()) {
            std::cout << "  tuner          " << g_tuner_socket << " (transmit pinned: tunes refused)\n";
            if (!fs::exists(g_tuner_socket, ec))
                notes.push_back("the tuner socket isn't there yet: start greybeard-ale's ldg-tuner daemon");
        } else {
            std::cout << "  tuner          none (no tuner-socket)\n";
        }
        if (g_gale_key_socket.empty() || g_gale_key_socket == "none") {
            std::cout << "  controller     none: bursts are written and never keyed\n";
        } else {
            std::cout << "  controller     " << g_gale_key_socket
                      << " (handed each burst; the core never keys)\n";
            if (!fs::exists(g_gale_key_socket, ec))
                notes.push_back("the controller's socket isn't there: until greybeard-ale's gale-rx runs, bursts stay written");
        }
        {
            std::string names;
            for (const Service* x : g_services->all()) names += (names.empty() ? "" : ", ") + x->name;
            std::cout << "  services       " << (names.empty() ? std::string("none") : names) << " (" << g_services_dir
                      << ")\n";
            if (names.empty()) notes.push_back("no service tables in " + g_services_dir + ": every send is refused");
        }
        if (!advisor_prog.empty()) {
            std::string adv = find_program(advisor_prog);
            std::cout << "  advisor        " << (adv.empty() ? advisor_prog + " (not found)" : adv) << "\n";
            if (adv.empty()) problems.push_back("advisor: " + advisor_prog + " isn't found");
        }
        for (auto& n : notes) std::cout << "note: " << n << "\n";
        for (auto& p : problems) std::cout << "problem: " << p << "\n";
        std::cout << (problems.empty() ? "ready to run\n" : "fix the problems above, then check again\n");
        return problems.empty() ? 0 : 1;
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    std::vector<Station> stations;

    if (first_start_needed) {
        // First start: answer setup calls on the API port until the member
        // gives this box its call. Nothing else runs until then.
        std::error_code ec;
        std::filesystem::create_directories(db_dir, ec);
        log_line("SETUP", "no station call yet: waiting for setup_station on 127.0.0.1:" + std::to_string(api_port));
        bool opened = false;
        // The screen sets the call too: its requests go through the setup
        // port, one at a time, so setup has one door.
        std::unique_ptr<WebServer> setup_web;
        if (g_web_port)
            setup_web = start_web("SETUP", static_cast<uint16_t>(g_web_port), [api_port](const std::string& line) {
                int fd = tcp_connect("127.0.0.1", api_port, 2000);
                std::string buf;
                if (fd >= 0 && send_all(fd, line + "\n")) {
                    auto until = std::chrono::steady_clock::now() + std::chrono::seconds(15);
                    while (buf.find('\n') == std::string::npos && std::chrono::steady_clock::now() < until) {
                        int r = wait_readable(fd, 200);
                        if (r < 0 || (r == 1 && read_some(fd, buf) <= 0)) break;
                    }
                }
                close_fd(fd);
                size_t nl = buf.find('\n');
                if (nl == std::string::npos) return std::string("{\"ok\":false,\"error\":\"setup is busy; try again\"}");
                return buf.substr(0, nl);
            });
        station = first_start::serve(db_dir, api_port, &g_stop_flag, &opened);
        if (setup_web) setup_web->stop();
        if (!opened) {
            std::cerr << "cannot open API port " << api_port << " for first-start setup\n";
            return 1;
        }
        if (station.empty()) return 0;  // stopped before setup
        log_line(station, "call set at first start; starting the station");
    }

    try {
        std::filesystem::create_directories(db_dir);
        if (!pair.empty()) {
            size_t comma = pair.find(',');
            std::string a = pair.substr(0, comma), b = comma == std::string::npos ? "" : pair.substr(comma + 1);
            if (!valid_station(a) || !valid_station(b) || a == b) {
                std::cerr << "--loopback-pair needs two different station names, e.g. A,B\n";
                return 2;
            }
            auto ma = std::make_unique<LoopbackModem>(loop_bps);
            auto mb = std::make_unique<LoopbackModem>(loop_bps);
            LoopbackModem::connect(*ma, *mb);
            // Two stations in one process have no radio to turn round: no gap
            // unless --tx-gap asks for one.
            if (!g_tx_gap_set) g_tx_gap = 0;
            stations.resize(2);
            CoreConfig ca{a, db_dir + "/" + a + ".db", max_attempts, 10, acks};
            CoreConfig cb{b, db_dir + "/" + b + ".db", max_attempts, 10, acks};
            uint16_t wa = static_cast<uint16_t>(g_web_port), wb = g_web_port ? static_cast<uint16_t>(g_web_port + 1) : 0;
            if (!start_station(stations[0], ca, std::move(ma), api_port, wa)) return 1;
            if (!start_station(stations[1], cb, std::move(mb), api_port + 1, wb)) return 1;
        } else if (!station.empty()) {
            if (!valid_station(station)) {
                std::cerr << "--station: letters A-Z, digits and -, at most 16\n";
                return 2;
            }
            stations.resize(1);
            CoreConfig c{station, db_dir + "/" + station + ".db", max_attempts, 30, acks};
            std::unique_ptr<ModemDriver> modem;
            if (link_kind == "s5066") {
                if (s5066.peers_file.empty()) {
                    std::cerr << "--link s5066 needs --s5066-peers (try --help)\n";
                    return 2;
                }
                modem = std::make_unique<S5066Client>(s5066);
            } else if (link_kind == "appa") {
                modem = std::make_unique<AppaModem>(appa);
            } else if (link_kind == "controller") {
                // The station controller over SIS (docs/api.md, "Keying"). The core
                // writes frames, never bursts, and the modems' captures still come in.
                if (captures.empty()) {
                    std::cerr << "--link controller needs --captures (try --help)\n";
                    return 2;
                }
                GreybeardConfig g;
                g.frames_only = true;
                g.captures_dir = captures;
                g.captures_fallback_dir = captures_fallback;
                g.work_dir = db_dir + "/" + station + "-work";
                g.outbox_dir = outbox.empty() ? db_dir + "/" + station + "-outbox" : outbox;
                {
                    sv::Paths q = sv::paths();  // station_health's send queue
                    q.outbox = g.outbox_dir;
                    sv::set_paths(q);
                }
                g.state_file = db_dir + "/" + station + "-captures-seen.txt";
                g.listing_dirs = station_listing_dirs;
                modem = std::make_unique<GreybeardModem>(g);
                if (g_gale_key_socket.empty() || g_gale_key_socket == "none") {
                    std::cerr << "--link controller needs the controller's local socket (--controller-socket)\n";
                    return 2;
                }
                // One SIS connection per service whose table transmits: SAP 13,
                // and SAP 14 where its table allows an automatic mode the core
                // sends (ale is the controller's answer, not the core's).
                auto link = std::make_shared<SisControllerLink>(sis);
                for (const Service* x : g_services->all())
                    if (x->transmit) {
                        const bool modes = !x->payload_modes.empty();
                        link->add(x->name, false, modes);
                        if (x->core_sends_automatic()) link->add(x->name, true, modes);
                    }
                g_gale_key = std::make_shared<GaleKey>(
                    std::make_shared<GaleKeySocket>(g_gale_key_socket, g_gale_key_timeout_ms), g.outbox_dir);
                g_gale_key->set_poll_ms(2000);
                g_gale_key->set_sis(link);
            } else {
                if (tx_mode.empty() || captures.empty()) {
                    std::cerr << "--station needs --tx-mode and --captures (try --help)\n";
                    return 2;
                }
                GreybeardConfig g;
                g.tx_cmd = {tx_prog};
                g.tx_cmd.insert(g.tx_cmd.end(), tx_args.begin(), tx_args.end());
                g.mode = tx_mode;
                g.tx_level_dbfs = tx_level_dbfs;
                g.captures_dir = captures;
                g.captures_fallback_dir = captures_fallback;
                g.work_dir = db_dir + "/" + station + "-work";
                g.outbox_dir = outbox.empty() ? db_dir + "/" + station + "-outbox" : outbox;
                {
                    sv::Paths q = sv::paths();  // station_health's send queue
                    q.outbox = g.outbox_dir;
                    sv::set_paths(q);
                }
                g.state_file = db_dir + "/" + station + "-captures-seen.txt";
                g.listing_dirs = station_listing_dirs;
                modem = std::make_unique<GreybeardModem>(g);
                // The station controller keys the outbox's bursts when handed them (gale_key.h).
                if (!g_gale_key_socket.empty() && g_gale_key_socket != "none") {
                    g_gale_key = std::make_shared<GaleKey>(
                        std::make_shared<GaleKeySocket>(g_gale_key_socket, g_gale_key_timeout_ms), g.outbox_dir);
                    g_gale_key->set_poll_ms(2000);  // the radio's channel, from the controller's status
                }
            }
            if (!start_station(stations[0], c, std::move(modem), api_port, static_cast<uint16_t>(g_web_port))) return 1;
            // Ask 28: gale-rx's schedule files, written now and on every change.
            if (!g_rx_schedule_dir.empty() && stations[0].core->ops()) {
                stations[0].core->ops()->set_rx_schedule_dir(g_rx_schedule_dir);
                log_line(station, "gale-rx schedule file " + stations[0].core->ops()->write_rx_schedule(true) + " (" +
                                      g_rx_schedule_dir + ")");
            }
        } else {
            std::cerr << "give --station (greybeard-ale) or --loopback-pair (try --help)\n";
            return 2;
        }
    } catch (const std::exception& e) {
        std::cerr << "startup failed: " << e.what() << "\n";
        return 1;
    }

    while (!g_stop) std::this_thread::sleep_for(std::chrono::milliseconds(200));

    for (auto& s : stations) {
        if (s.web) s.web->stop();
        if (s.api) s.api->stop();
        if (s.core) bbs::stop(*s.core);
        if (s.core) s.core->stop();
    }
    if (g_link) g_link->stop();
    return 0;
}
