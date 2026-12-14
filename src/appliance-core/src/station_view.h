// The radio side of the station, for gale-web: what greybeard-ale's scanner,
// engine, clock and logs say, read from their files and the scanner's control
// socket and passed on through port 4100 (issue 3). The core does no ALE and
// no modem work here: it reads what greybeard-ale writes, names channels, and
// forwards the operator's scanner orders.
//
// Channels are named, never given by frequency. A frequency read from a file
// or the scanner is turned into a channel name here and goes no further: not
// into a reply, not into the log. A name is, in order:
//   1. the channel's designator in the station's channel plan (channels.h),
//   2. its label in the scanner's plan (record/voice HZ:LABEL),
//   3. its place in the scanner's plan, "W<window>C<channel>" (1-based),
//   4. in a scanner reply, its place in the running window that reply names,
//   5. "unlisted".
//
// Where the files are (settings, each optional; config keys in brackets):
//   gale-dir       base for the defaults below (default "."; on the terminal
//                  image the core runs in /var/lib/gale/local, so "." is it)
//   words          word log prefix: the file itself, else the newest
//                  PREFIX-YYYYMMDD.jsonl, else PREFIX.jsonl (default GALE/words)
//   scan-log       ale-scan.log (default GALE/ale-scan.log)
//   wwv-dir        clock.json, clock_history.jsonl, anchor.json, wwv_live.log
//                  (default GALE/wwv)
//   gps-status     gps_pps.py's status.json (default GALE/gps/status.json)
//   health-file    ale_health.py's health.json (default GALE/health.json)
//   idle-cpu-file  minute sampler notice (default GALE/idle-cpu.json)
//   engine-status  ale-engine --status (default GALE/engine_status.json)
//   lqa-db         lqa_db.py's database, read only (default GALE/lqa.sqlite);
//                  each service's own is its table's data.store/lqa/lqa.sqlite
//   favourites     ADDRESS [name] per line (default GALE/favourites.txt)
//   own-address    our own ALE address(es) (default GALE/own_address.txt)
//   scan-plan      the scanner's plan, for channel labels (default GALE/plans/scan.plan)
//   radio-file     the launcher's radio.json (default GALE/radio.json)
//   captures       the engine's capture folder (the core's --captures, else GALE/captures);
//                  each service's own is its table's data.captures
//   radio-recordings  a radio's recordings folder, any number (no default; each
//                  such folder under terminal-dir is read too: see Paths)
//   captures-fallback  where the engine writes captures while the store fails
//                  (the core's --captures-fallback; no default: not read)
//   modem-rx       the receive event log's day files (default GALE/modem-rx)
//   modem-rx-fallback  where its writer goes while the store fails (no default)
//   store-root     the data store's mount point; when set, every reply says
//                  whether it is mounted (no default: not checked)
//   radio-table    the station controller's radio table, read only, for what
//                  its status does not carry: which radios receive, and which
//                  program keys each (the host sets the controller's own,
//                  /etc/greybeard-ale/radios.json; empty: none read)
// On Gangleri they point under /srv/greybeard-store/greybeard-ale/gangleri/.
// A file or folder that isn't there (the store not mounted) makes the call
// say so ("available": false with why) and never fails the call.
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace pna {

class AleHost;
class Services;
struct Service;

namespace sv {

struct Paths {
    std::string gale_dir;
    std::string words, scan_log, wwv_dir, gps, health, idle_cpu, engine_status, lqa_db, favourites, own, scan_plan, radio,
        captures, captures_fallback, store_root;
    // Each service's identity file and word log come from its table
    // (keying.identity_file under gale_dir; data.word_log, "<terminal>/" under
    // terminal_dir, default gale_dir). A host setting overrides either for one
    // service: --SERVICE-own-address FILE, --SERVICE-words PREFIX.
    std::string terminal_dir;
    std::map<std::string, std::string> service_own, service_words;
    // The receive event log (greybeard-ale docs/rx-events.md): its folder of
    // rx-YYYYMMDD.jsonl day files, default modem-rx; and its writer's
    // fallback folder (no default: not read).
    std::string modem_rx, modem_rx_fallback;
    // The radios' recordings folders (radio-recordings, any number), each in
    // the layout a receive recorder publishes (greybeard-ale
    // docs/rx-scheduler.md 7a): its recordings, NAME.flac with NAME.json, in
    // folders below it, and their listings, NAME.modems.json, in captures/.
    // Besides these, every folder under terminal_dir whose captures/ holds a
    // listing whose `recording` is a file under that folder.
    std::vector<std::string> radio_recordings;
    // The station controller's radio table (greybeard-ale
    // docs/station-controller.md, "The radio table"); "" reads none.
    std::string radio_table;
    // The send queue: the folder the core writes each burst into for the
    // station controller (the greybeard modem's outbox); "" for a link with none.
    std::string outbox;
    // Each empty one filled with its default under gale_dir ("." when empty).
    Paths resolved() const;
};

void set_paths(const Paths& p);
// The paths the settings in force name (settings.h: gale-dir, words, lqa-db,
// own-address, radio-table and the rest), for a host that reads its station
// file with read_config and settings::init. A key left unset stays empty, and
// takes its default under gale-dir.
Paths paths_from_settings();
Paths paths();  // resolved

// One row of the station controller's radio table, the columns the core
// reads: whether it transmits and receives, which program drives it and
// which keys it ("" for none), and the folder its recordings land in.
struct TableRadio {
    std::string radio, driver, ptt;
    bool transmit = false, receive = false;
    // recordings_dir (station-controller.md, "Each radio's recordings
    // folder"): the row's own when it sets one (recordings_dir_set); a row
    // that leaves it out reads as kLegacyRecordingsDir. A value that is not a
    // folder name as the table allows names no folder ("").
    std::string recordings_dir;
    bool recordings_dir_set = false;
};
// The folder a row with no recordings_dir reads as, as the controller's
// document states it: the one every station used before the column existed.
extern const char* const kLegacyRecordingsDir;
struct RadioTable {
    bool read = false;  // the file was read and is a radio table
    std::string why;    // why not, when not
    std::vector<TableRadio> radios;
};
// The table at paths().radio_table, read on each call (it is small).
RadioTable radio_table();

// Whether a part of the station is fitted, decided from the controller's
// radio table and status (and, for the clock, its files), never from a host
// name. fitted is true unless that says it is not; why says so then.
struct Fitted {
    bool fitted = true;
    std::string why;
};
Fitted scanner_fitted(AleHost& core);  // the controller reports no receiver that scans
Fitted clock_fitted(AleHost& core);    // no scanner, and neither WWV's nor GPS's file
Fitted gale_key_fitted(AleHost& core); // no radio-table row is keyed by gale-key

inline constexpr int kUnknownSignalSinad = 31;

// One ALE word from the word log.
struct Word {
    double unix = 0, khz = 0, sinad = 0;
    std::string type, chars, engine;
    std::string service;  // the word's own service ("world" for one release); "" when the log doesn't say
    std::string label;    // the channel-table label of the channel the radio was on; "" when the row has none
    bool gap = false;
    int signal_sinad_score = kUnknownSignalSinad;
    bool signal_sinad_valid() const { return signal_sinad_score != kUnknownSignalSinad; }
    int window = 0;  // 0: not given
};
// A word log line, valid as gale_term.py's valid_word: unix, khz, sinad
// numbers; type and chars strings; word hex.
bool parse_word(const std::string& line, Word* w);

// Words heard on one channel close together, put back together as
// lqa_db.py does: a gap over 1.2 s starts a new one.
struct Transmission {
    double khz = 0, start = 0, end = 0, sinad_sum = 0;
    int words = 0, gaps = 0;
    int signal_sinad_score = kUnknownSignalSinad;
    int best_signal_sinad_score = kUnknownSignalSinad;
    std::vector<std::pair<std::string, std::string>> groups;  // (type, address)
    std::string caller;
    std::vector<std::string> called;
    std::string kind;              // sounding, call, call-partial, call-end, unknown
    std::vector<std::string> amd;  // AMD texts
    std::string service;           // its words' service, else its channel's, else its log's, else ""
    std::string label;             // its words' first label; "" when none carries one

};
std::vector<Transmission> group_words(const std::vector<Word>& words);
// The same transmission reported twice (by two word logs, or by one): one
// channel, one caller, no more than the word gap apart. Each is kept once, in
// first-seen order, spanning both reports, its called addresses both's, its
// service the first that names one. A transmission with no caller is never
// taken for another.
std::vector<Transmission> merge_duplicates(const std::vector<Transmission>& txs);

// The newest word log for a prefix (see the top of this file); empty if none.
std::string newest_words_file(const std::string& prefix);

// Scanner log state, as gale_term.py's ScanLog reads it.
struct ScanLog {
    bool available = false;
    std::string why;
    double mtime = 0;
    long long since = 0, stopped = 0;
    std::string link;        // "up", "down" or ""
    std::string last_visit;  // "engine", "local" or ""
    int overloads = 0, restarts = 0;
};
ScanLog read_scan_log(const std::string& path, size_t backlog = 256 * 1024);

// Channel names (see the top of this file).
class ChannelNames {
public:
    explicit ChannelNames(AleHost& core);
    std::string name(double khz) const;
    std::string name_hz(int64_t hz) const;
    // The service of a channel: the channel plan's channel on that dial, else
    // the scanner plan's "chan" line, else "" when neither says.
    std::string service(double khz) const;
    // How many channels the scanner plan labels (record/voice HZ:LABEL and chan lines).
    size_t label_count() const { return labels_.size(); }

private:
    AleHost& core_;
    std::map<int64_t, std::string> labels_;              // scanner plan labels, by Hz
    std::map<int64_t, std::string> services_;            // chan line services, by Hz
    std::vector<std::vector<int64_t>> windows_;          // scanner plan dials, Hz
};

// A service's word log prefix and identity file ("" when its table names none).
std::string service_words(const Paths& p, const Service& s);
std::string service_own(const Paths& p, const Service& s);
// A service's own LQA database: lqa/lqa.sqlite in its table's data.store
// folder, resolved as data.word_log is ("" when the table names no folder).
std::string service_lqa(const Paths& p, const Service& s);
// A service's capture folder (data.captures) and the one its captures go to
// while the store fails (captures/ in data.fallback), resolved as
// data.word_log is ("" when the table names none).
std::string service_captures(const Paths& p, const Service& s);
std::string service_captures_fallback(const Paths& p, const Service& s);

// Every folder the station's decoded listings (NAME.modems.json) land in,
// each once: the folders captures_list reads, from the same list, in its
// order. A scanner capture folder holds its listings itself (--captures,
// --captures-fallback, each service's data.captures and the captures/ in its
// data.fallback); a radio's recordings folder (radio-recordings, and each such
// folder found under terminal-dir) holds them in its captures/. `pair` is the
// store folder of a store-and-fallback pair, so a listing moved from one to
// the other is known as one; any other folder's pair is its own folder (a
// radio's: its recordings folder).
struct ListingFolder {
    std::string dir, pair;
    bool radio = false;
};
std::vector<ListingFolder> listing_folders(const Services* services, const Paths& p);
// The folders the greybeard modem reads decodes from: the scanner's capture
// folders of listing_folders only (--captures, --captures-fallback, each
// service's data.captures and the captures/ in its data.fallback), from the
// same list. A radio recordings folder's captures/ is never read for
// decodes: the recorder is not in the receive path, and live receive comes
// over SIS (docs/api.md, "Where decodes are read").
std::vector<ListingFolder> decode_folders(const Services* services, const Paths& p);

// The calls known to be of a service, each with its service and why: the
// service's own identity, and every call heard in its word log (as caller or
// called). Read again only when those files change. A call two services
// claim is left out: it can't be placed.
struct KnownCall {
    std::string service, why;
};
std::map<std::string, KnownCall> service_calls(const Services* services);

// Copies a scanner reply object with every frequency named or dropped: a
// member whose key holds "khz" becomes the same key with "label" for "khz"
// (numbers and arrays of numbers named), one holding "hz" or "freq" goes.
// A status reply's channels come out the same from either scanner: from an
// older one's channels_khz, or a newer one's channel_labels (a null label is
// named W<window>C<n>), "channels" is the window's channel names,
// "channel_labels" the labels, "channel_count" how many.
std::string name_channels(const std::string& reply_json, const ChannelNames& names);

// The calls: scanner_status, scanner_hold, scanner_release, scanner_record,
// scanner_plan, scanner_trim, word_feed, station_health, captures_list, capture_audio, rx_log,
// receivers_status, heard_stations.
// nullopt for any other cmd.
std::optional<std::string> handle(AleHost& core, const std::string& cmd, std::map<std::string, std::string>& req);

// identity_set in training (ask 39): the addresses checked as identity_set
// checks them, and nothing written. The identity files are the whole box's
// and the scanner reads them live, so practice never changes them.
std::string identity_check(AleHost& core, std::map<std::string, std::string>& req);

}  // namespace sv
}  // namespace pna
