// Net keys for codress: the key tape a keymaster makes, and the station's
// keyring that imports tapes, picks the key for now and zeroizes expired keys.
//
// Simple start (docs/crypto.md): one shared key per net per period, on a dated
// key tape. A keymaster makes a tape for a net (pna-keymaster), copies it to a
// USB stick for each station, and each station imports it (appliance-cli keys
// import FILE). A key is used to send from its start time until its end time,
// and to read traffic until kReceiveHold after its end; then it is zeroized.
//
// A key tape, version 1, is text, one item a line ('#' lines are notes):
//
//   PNA KEY TAPE 1
//   net PRACTICE NET
//   tape QXR
//   made 202611231040Z
//   period-hours 24
//   key QXR01 202611240000Z 202611250000Z <64 hex digits: the 32-byte key>
//   key QXR02 202611250000Z 202611260000Z <...>
//   end <SHA-256, hex, of every byte before this line>
//
// The key indicator (QXR01) is the tape's three letters and the key's number;
// it goes in the clear after the date-time group of a codress message, the
// way MARS key indicators do (batch 2 samples 02, 03). Later tape versions
// (station public keys, keys wrapped for one station's hardware token, a
// keymaster signature) add lines and a higher version; a version 1 tape stays
// valid. A version 1 reader refuses a newer tape by name.
//
// On a USB stick the tape travels as a key tape file, framed the way MSC
// frames its .ekt tapes (a run of records, each a 4-byte big-endian length
// and its bytes): a head label, a warning, <CHECKSUM> with the SHA-256 of the
// tape, and <KEYTAPE> with the tape itself. Our head label is
// "[PNA KEY TAPE]"; an MSC tape says "[ENCRYPTED KEY TAPE]" and is refused
// at that first record: this appliance never opens MSC tapes or their keys.
//
// Each key also gets the five labels MSC's key list shows (KEY_CKR, KEYNAME,
// KEYDESC, INTRVAL, CREATED), so a keymaster used to MSC reads ours the
// same way. They are made from the tape; they are not secrets.
//
// A tape for a net that uses another cipher in the slot (cipher_slot.h) is
// version 2: it adds "cipher NAME" after the tape line, and its keys are as
// long as that cipher's keys (any whole number of bytes, up to 4096). A tape
// with no cipher line is for our own pna-aes. A station loads only tapes for
// the cipher in its slot, and sends only with keys for that cipher.
//
// CNSA 2.0 label. Every key a station holds is either "CNSA 2.0 compliant" or
// "not CNSA 2.0 compliant". A key is compliant only when it is our own
// AES-256 (pna-aes) and reached this box with no public-key step: a plain
// key tape loaded by hand. A key that came through a tape sealed with X25519
// (over the air, on a stick, in a handout), a key made here for sealing
// (net_tape), a key for another cipher in the slot, and a key held before the
// label existed are all not compliant, because a sealed copy recorded now can
// be opened later by whoever breaks X25519 (record now, decrypt later). The
// label blocks nothing; it only tells the operator which keys are exposed.
//
// The keymaster writes its view on the tape as a note line, so a tape made
// here still loads on a box built before the label:
//
//   # COMPLIANCE:CNSA 2.0 COMPLIANT          (or NOT CNSA 2.0 COMPLIANT)
//
// The station never takes the tape's word for more than its route allows:
// the line can lower the label, never raise it (earned_compliance). A tape
// with no line, or a line that says anything else, is not compliant. The
// keyring keeps the label the same way, as a note per compliant key
// ("# COMPLIANCE:QXR01 CNSA 2.0 COMPLIANT"); a key with no note, which is
// every key held before this, is not compliant.
//
// Real keys never go in a repository. Tests make throwaway tapes.
#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace pna {
namespace keys {

constexpr int kTapeVersion = 1;         // our own cipher
constexpr int kTapeVersionCipher = 2;   // a tape that names another cipher
constexpr size_t kMaxKeyBytes = 4096;
constexpr int64_t kReceiveHold = 6 * 3600;  // a key still reads traffic this long after its end
constexpr int kMaxKeys = 99;

struct Key {
    std::string indicator;  // "QXR01"
    std::string net;
    std::string tape;       // "QXR"
    int64_t from = 0;       // unix seconds UTC; sends from here...
    int64_t until = 0;      // ...to here (exclusive)
    std::string secret;     // 32 bytes for pna-aes; the cipher's key size otherwise
    std::string cipher;     // the module name, "" for our own pna-aes
    bool cnsa2 = false;     // CNSA 2.0 compliant: earned by the route it came in by, never defaulted
};

struct Tape {
    std::string net;
    std::string tape;
    int64_t made = 0;
    int period_hours = 24;
    std::string cipher;     // "" for our own pna-aes
    std::vector<Key> keys;
    bool cnsa2 = false;     // the tape's COMPLIANCE line says compliant (format_tape writes it, parse_tape reads it)
};

// The two labels, in the words the kiosk shows as they are.
constexpr const char* kCompliant = "CNSA 2.0 compliant";
constexpr const char* kNotCompliant = "not CNSA 2.0 compliant";
inline const char* compliance_text(bool cnsa2) { return cnsa2 ? kCompliant : kNotCompliant; }

// How a tape's keys reached the keyring.
enum class Route {
    Plain,     // a plain key tape file loaded by hand (key_import): no public-key step
    Sealed,    // opened from a tape sealed with X25519 (key_open, a handout): any medium
    MadeHere,  // made on this box by net_tape, to be sealed to the net's members
    Unproven,  // a route the station can't vouch for
};
// The label a key from tape `t` is stored with when it arrives by `route`:
// compliant only for a Plain route, a pna-aes tape, and a tape whose own line
// says compliant. The line can lower the label, never raise it.
bool earned_compliance(Route route, const Tape& t);

// "202611231040Z" and back (UTC, to the minute).
std::string time_text(int64_t t);
bool parse_time(const std::string& s, int64_t& t);

// A new tape with fresh random keys: `count` periods of `period_hours`, the
// first starting at `start`. Net names: A-Z, 0-9, space, '-' and '/', 1 to 40.
// `cipher` names the module the keys are for ("" or "pna-aes": our own, 32
// bytes); key_bytes is that module's key size.
bool make_tape(const std::string& net, int64_t start, int count, int period_hours, int64_t now, Tape& out,
               std::string* error, const std::string& cipher = "", size_t key_bytes = 32);
std::string format_tape(const Tape& t);
bool parse_tape(const std::string& text, Tape& out, std::string* error);

// The key tape file (above) around a tape's text, and back. open_tape_file
// takes either a framed file or plain tape text, and gives the text. An MSC
// tape is refused by its head label, before any other byte is read.
std::string tape_file(const std::string& tape_text);
bool open_tape_file(const std::string& bytes, std::string& tape_text, std::string* error);
// Whether bytes start the way a framed tape file does (ours or MSC's).
bool looks_framed(const std::string& bytes);

// MSC's five key labels, for one key of a tape:
//   KEY_CKR  QXR01                       the key's short title (its indicator)
//   KEYNAME  QXR01 QXR1126               short title, the tape, and MMYY it starts
//   KEYDESC  PRACTICE NET KEY 1 OF 31
//   INTRVAL  Daily                       Daily, Weekly, Monthly or Every N hours
//   CREATED  23Nov2026@10:40:00          when the tape was made, UTC
struct Labels {
    std::string ckr, name, desc, interval, created;
};
Labels key_labels(const Tape& t, size_t index);
// "KEY_CKR:QXR01" ... "CREATED:23Nov2026@10:40:00", one label a line.
std::vector<std::string> label_lines(const Labels& l);

// A key's check value: four letters and figures (no I, O, 0 or 1) from
// SHA-256 over the indicator and the key. Two stations read theirs to each
// other to confirm they hold the same key; it gives away nothing usable.
std::string key_check(const std::string& indicator, const std::string& secret);

// What a station holds. Never shows the key itself.
struct Info {
    std::string indicator, net, tape;
    int64_t from = 0, until = 0;
    std::string state;  // "current" (sends now), "next" (starts later), "receive only" (ended, still reads)
    std::string check;  // the slot's key check (key_check() for pna-aes)
    std::string cipher; // "pna-aes" or the module's name
    bool usable = true; // false when the key is for a cipher not in the slot
    bool cnsa2 = false; // CNSA 2.0 compliant (keys.h, CNSA 2.0 label); never stops a key's use
    std::string compliance() const { return compliance_text(cnsa2); }
};

struct ImportResult {
    std::string net, tape;
    int added = 0, already = 0, expired = 0;
    bool cnsa2 = false;  // the label this route gave the tape's keys
    int lowered = 0;     // keys already held compliant, now marked not compliant
};

// The station's keys, kept in one file (mode 0600) beside its database. Every
// change rewrites it whole: the new file is written and synced, the old one is
// overwritten with zeros and synced, then the new one takes its name. Flash
// storage may still keep old blocks: docs/crypto.md says what that means.
class Keyring {
public:
    explicit Keyring(std::string path);
    ~Keyring();
    // Reads the file (none yet is fine). False with *error when it is damaged.
    bool load(std::string* error);
    const std::string& path() const { return path_; }

    // Adds a tape's keys. Keys already past their receive hold are skipped
    // (counted as expired); a key already held is skipped; an indicator held
    // with a different key refuses the whole tape. `route` is how the tape
    // reached this box; it sets the CNSA 2.0 label (earned_compliance). A key
    // already held that now arrives by a route that isn't compliant is
    // lowered to not compliant; a held key is never raised.
    bool import_tape(const std::string& text, Route route, ImportResult& r, std::string* error);
    // The same, from a route the station can't vouch for: never compliant.
    bool import_tape(const std::string& text, ImportResult& r, std::string* error) {
        return import_tape(text, Route::Unproven, r, error);
    }
    // Marks every held key of tape `t` (same indicator and key) not
    // compliant: the tape was sealed with X25519 from this box. Returns how
    // many were lowered, or -1 with *error when the file can't be rewritten.
    int mark_exposed(const Tape& t, std::string* error);

    std::vector<Info> list();
    std::vector<Info> for_sending();  // the keys current now
    // The key to send with now, or false with *error.
    bool send_key(const std::string& indicator, std::string& secret, std::string* error);
    // The key to read traffic sent with this indicator, if held and not past its hold.
    bool receive_key(const std::string& indicator, std::string& secret);

    // Zeroizes keys past their receive hold. Returns one log line per key.
    std::vector<std::string> sweep();
    // Zeroizes by the operator's word: one indicator ("QXR01") or a whole tape ("QXR").
    int zeroize(const std::string& which, std::string* error);

    void set_clock(std::function<int64_t()> c) { clock_ = std::move(c); }

    // The cipher in the slot: its name, a test that a key loads in it, and
    // its key check. Until set, our own pna-aes and key_check().
    using KeyTest = std::function<bool(const std::string& indicator, const std::string& key, std::string* error)>;
    using CheckFn = std::function<std::string(const std::string& indicator, const std::string& key)>;
    void set_cipher(const std::string& name, KeyTest accept, CheckFn check);
    std::string cipher() const;
    int64_t now() const;

private:
    bool save_locked(std::string* error);
    std::string path_;
    std::mutex mu_;
    std::vector<Key> keys_;
    std::function<int64_t()> clock_;
    std::string cipher_;  // "" = pna-aes
    KeyTest accept_;
    CheckFn check_;
};

// "" for our own cipher (any spelling of pna-aes, or none), else the
// module's name in lower case.
std::string cipher_id(const std::string& name);

}  // namespace keys
}  // namespace pna
