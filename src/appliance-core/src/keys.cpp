// Key tapes and the station keyring. See keys.h and docs/crypto.md.
#include "keys.h"

#include "crypto.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace pna {
namespace keys {

namespace {

bool fail(std::string* error, const std::string& why) {
    if (error) *error = why;
    return false;
}

std::vector<std::string> split_ws(const std::string& s) {
    std::istringstream in(s);
    std::vector<std::string> w;
    for (std::string t; in >> t;) w.push_back(t);
    return w;
}

bool valid_net(const std::string& s) {
    if (s.empty() || s.size() > 40 || s.front() == ' ' || s.back() == ' ') return false;
    for (char c : s)
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '/')) return false;
    return true;
}

bool valid_tape_id(const std::string& s) {
    if (s.size() != 3) return false;
    for (char c : s)
        if (c < 'A' || c > 'Z') return false;
    return true;
}

bool valid_indicator(const std::string& ind, const std::string& tape) {
    return ind.size() == 5 && ind.compare(0, 3, tape) == 0 && ind[3] >= '0' && ind[3] <= '9' && ind[4] >= '0' &&
           ind[4] <= '9' && ind.substr(3) != "00";
}

std::string two(int v) {
    char b[16];
    std::snprintf(b, sizeof b, "%02d", v);
    return b;
}

// Lines of text, CRLF or LF, with '#' notes and blank lines dropped. Each
// kept line also carries where it starts, for the end check.
struct Line {
    std::string text;
    size_t start = 0;
};
std::vector<Line> lines_of(const std::string& t) {
    std::vector<Line> out;
    size_t i = 0;
    while (i <= t.size()) {
        size_t e = t.find('\n', i);
        if (e == std::string::npos) e = t.size();
        std::string l = t.substr(i, e - i);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        size_t a = l.find_first_not_of(' ');
        if (a != std::string::npos && l[a] != '#') out.push_back({l, i});
        if (e == t.size()) break;
        i = e + 1;
    }
    return out;
}

// "key IND FROM UNTIL HEX" (a tape) or "key IND FROM UNTIL HEX TAPE
// [cipher=NAME] NET..." (the keyring). A version 1 tape's keys are 32 bytes;
// a version 2 tape's and the keyring's may be any size up to kMaxKeyBytes.
bool read_key_line(const std::vector<std::string>& w, Key& k, bool keyring, bool any_size, std::string* error) {
    if (w.size() < (keyring ? 7u : 5u)) return fail(error, "a key line is short");
    k.indicator = w[1];
    std::string secret;
    if (!parse_time(w[2], k.from) || !parse_time(w[3], k.until) || k.from >= k.until)
        return fail(error, "key " + k.indicator + ": bad start or end time");
    if (!any_size && w[4].size() != 64) return fail(error, "key " + k.indicator + ": the key is not 64 hex digits");
    if (w[4].empty() || w[4].size() > 2 * kMaxKeyBytes || !crypto::from_hex(w[4], secret))
        return fail(error, "key " + k.indicator + ": the key is not hex digits");
    k.secret = std::move(secret);
    if (keyring) {
        k.tape = w[5];
        size_t at = 6;
        if (w[6].compare(0, 7, "cipher=") == 0) {
            k.cipher = w[6].substr(7);
            ++at;
            if (at >= w.size()) return fail(error, "a key line is short");
        }
        k.net = w[at];
        for (size_t i = at + 1; i < w.size(); ++i) k.net += " " + w[i];
    }
    return true;
}

std::string key_line(const Key& k, bool keyring) {
    std::string l = "key " + k.indicator + " " + time_text(k.from) + " " + time_text(k.until) + " " +
                    crypto::to_hex(k.secret);
    if (keyring) l += " " + k.tape + (k.cipher.empty() ? "" : " cipher=" + k.cipher) + " " + k.net;
    return l;
}

// Checks the "end SHA256" line: the hash of every byte before it.
bool check_end(const std::string& text, const std::vector<Line>& L, std::string* error) {
    if (L.empty()) return fail(error, "empty");
    auto w = split_ws(L.back().text);
    if (w.size() != 2 || w[0] != "end") return fail(error, "no end line: the file is cut off");
    // Over the text with plain line ends, so a copy that gained CRs still reads.
    std::string body;
    for (size_t i = 0; i < L.back().start; ++i)
        if (!(text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n')) body += text[i];
    if (crypto::sha256_hex(body) != w[1])
        return fail(error, "the end check does not match: the file was changed or damaged");
    return true;
}

std::string with_end(const std::string& body) { return body + "end " + crypto::sha256_hex(body) + "\n"; }

// The CNSA 2.0 note (keys.h): "# COMPLIANCE:..." lines before the end line,
// which the end check covers. Each gives the text after "COMPLIANCE:".
const char* const kComplianceNote = "COMPLIANCE:";
const char* const kCompliantWords = "CNSA 2.0 COMPLIANT";
const char* const kNotCompliantWords = "NOT CNSA 2.0 COMPLIANT";

std::vector<std::string> compliance_notes(const std::string& text, size_t end_start) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < end_start) {
        size_t e = text.find('\n', i);
        if (e == std::string::npos || e > end_start) e = end_start;
        std::string l = text.substr(i, e - i);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        size_t a = l.find_first_not_of(' ');
        if (a != std::string::npos && l[a] == '#') {
            size_t b = l.find_first_not_of(' ', a + 1);
            const size_t n = std::strlen(kComplianceNote);
            if (b != std::string::npos && l.compare(b, n, kComplianceNote) == 0) {
                std::string v = l.substr(b + n);
                while (!v.empty() && v.back() == ' ') v.pop_back();
                out.push_back(v);
            }
        }
        i = e + 1;
    }
    return out;
}

bool write_all(int fd, const std::string& s) {
    size_t off = 0;
    while (off < s.size()) {
        ssize_t n = ::write(fd, s.data() + off, s.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        off += static_cast<size_t>(n);
    }
    return true;
}

std::string read_file(const std::string& path, bool* exists) {
    *exists = false;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return "";
    *exists = true;
    std::string s;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
    std::fclose(f);
    return s;
}

const char* kKeyringHead = "PNA STATION KEYS 1";

bool parse_keyring(const std::string& text, std::vector<Key>& out, std::string* error) {
    auto L = lines_of(text);
    if (L.empty() || L[0].text != kKeyringHead) return fail(error, "not a station key file");
    if (!check_end(text, L, error)) return false;
    for (size_t i = 1; i + 1 < L.size(); ++i) {
        auto w = split_ws(L[i].text);
        if (w.empty() || w[0] != "key") return fail(error, "unknown line in the station key file");
        Key k;
        if (!read_key_line(w, k, true, true, error)) return false;
        out.push_back(std::move(k));
    }
    // A key is compliant only when its own note says so; a key held before
    // the label has none, so it reads not compliant. A pna-aes key only.
    for (auto& v : compliance_notes(text, L.back().start)) {
        auto w = split_ws(v);
        if (w.size() < 2 || v.substr(v.find(' ') + 1) != kCompliantWords) continue;
        for (auto& k : out)
            if (k.indicator == w[0] && k.cipher.empty()) k.cnsa2 = true;
    }
    return true;
}

void wipe_keys(std::vector<Key>& v) {
    for (auto& k : v) crypto::wipe(k.secret);
    v.clear();
}

}  // namespace

std::string time_text(int64_t t) {
    std::time_t tt = static_cast<std::time_t>(t);
    std::tm u{};
    gmtime_r(&tt, &u);
    return std::to_string(u.tm_year + 1900) + two(u.tm_mon + 1) + two(u.tm_mday) + two(u.tm_hour) + two(u.tm_min) + "Z";
}

bool parse_time(const std::string& s, int64_t& t) {
    if (s.size() != 13 || s[12] != 'Z') return false;
    for (int i = 0; i < 12; ++i)
        if (s[i] < '0' || s[i] > '9') return false;
    std::tm u{};
    u.tm_year = std::stoi(s.substr(0, 4)) - 1900;
    u.tm_mon = std::stoi(s.substr(4, 2)) - 1;
    u.tm_mday = std::stoi(s.substr(6, 2));
    u.tm_hour = std::stoi(s.substr(8, 2));
    u.tm_min = std::stoi(s.substr(10, 2));
    if (u.tm_mon < 0 || u.tm_mon > 11 || u.tm_mday < 1 || u.tm_mday > 31 || u.tm_hour > 23 || u.tm_min > 59) return false;
    t = static_cast<int64_t>(timegm(&u));
    return time_text(t) == s;  // refuses 31 FEB and the like
}

bool make_tape(const std::string& net, int64_t start, int count, int period_hours, int64_t now, Tape& out,
               std::string* error, const std::string& cipher, size_t key_bytes) {
    if (!valid_net(net)) return fail(error, "net name: 1 to 40 of A-Z, 0-9, space, - and /");
    std::string cid = cipher_id(cipher);
    if (!cipher.empty() && cid.empty() && cipher != "pna-aes" && cipher != "PNA-AES")
        return fail(error, "cipher name: 1 to 32 of a-z, 0-9 and -");
    if (cid.empty()) key_bytes = 32;
    if (key_bytes < 1 || key_bytes > kMaxKeyBytes) return fail(error, "key size: 1 to 4096 bytes");
    if (count < 1 || count > kMaxKeys) return fail(error, "a tape holds 1 to 99 keys");
    if (period_hours < 1 || period_hours > 24 * 31) return fail(error, "period: 1 hour to 31 days");
    if (start % 60) return fail(error, "the start time must be on the minute");
    out = Tape{};
    out.net = net;
    out.made = now - now % 60;
    out.period_hours = period_hours;
    out.cipher = cid;
    // Three random letters, without bias (rejection sampling).
    while (out.tape.size() < 3) {
        unsigned char c = static_cast<unsigned char>(crypto::random_bytes(1)[0]);
        if (c < 26 * 9) out.tape += static_cast<char>('A' + c % 26);
    }
    for (int i = 0; i < count; ++i) {
        Key k;
        k.indicator = out.tape + two(i + 1);
        k.net = net;
        k.tape = out.tape;
        k.from = start + static_cast<int64_t>(i) * period_hours * 3600;
        k.until = k.from + static_cast<int64_t>(period_hours) * 3600;
        k.secret = crypto::random_bytes(key_bytes);
        k.cipher = cid;
        out.keys.push_back(std::move(k));
    }
    return true;
}

std::string format_tape(const Tape& t) {
    std::string b = "PNA KEY TAPE " + std::to_string(t.cipher.empty() ? kTapeVersion : kTapeVersionCipher) + "\n";
    b += "# Key tape for one net. Handle it like the keys it holds: copy it only to the\n";
    b += "# stations of this net, and destroy every copy when its last key has ended.\n";
    b += "net " + t.net + "\n";
    b += "tape " + t.tape + "\n";
    if (!t.cipher.empty()) b += "cipher " + t.cipher + "\n";
    b += "made " + time_text(t.made) + "\n";
    b += "period-hours " + std::to_string(t.period_hours) + "\n";
    // The keymaster's CNSA 2.0 word, as a note so older boxes still load the
    // tape. Only a pna-aes tape can say compliant.
    b += std::string("# ") + kComplianceNote + (t.cnsa2 && t.cipher.empty() ? kCompliantWords : kNotCompliantWords) +
         "\n";
    for (size_t i = 0; i < t.keys.size(); ++i) {
        for (auto& l : label_lines(key_labels(t, i))) b += "# " + l + "\n";
        b += key_line(t.keys[i], false) + "\n";
    }
    return with_end(b);
}

namespace {

const char* const kOurHead = "[PNA KEY TAPE]\n";
const char* const kMscHead = "[ENCRYPTED KEY TAPE]\n";
const char* const kWarning = "[WARNING] - Editing this file will corrupt the keys!\n\n";

// One record: a 4-byte big-endian length, then the bytes. Labels carry their
// closing NUL, as MSC's do.
void put_record(std::string& out, const std::string& bytes) {
    uint32_t n = static_cast<uint32_t>(bytes.size());
    out += static_cast<char>((n >> 24) & 0xff);
    out += static_cast<char>((n >> 16) & 0xff);
    out += static_cast<char>((n >> 8) & 0xff);
    out += static_cast<char>(n & 0xff);
    out += bytes;
}
std::string label(const char* s) { return std::string(s) + std::string(1, '\0'); }

bool get_record(const std::string& in, size_t& at, std::string& out) {
    if (at + 4 > in.size()) return false;
    uint32_t n = (static_cast<uint32_t>(static_cast<unsigned char>(in[at])) << 24) |
                 (static_cast<uint32_t>(static_cast<unsigned char>(in[at + 1])) << 16) |
                 (static_cast<uint32_t>(static_cast<unsigned char>(in[at + 2])) << 8) |
                 static_cast<uint32_t>(static_cast<unsigned char>(in[at + 3]));
    if (n > in.size() - at - 4) return false;
    out = in.substr(at + 4, n);
    at += 4 + n;
    return true;
}

}  // namespace

bool looks_framed(const std::string& bytes) {
    size_t at = 0;
    std::string head;
    if (!get_record(bytes, at, head)) return false;
    return head == label(kOurHead) || head == label(kMscHead);
}

std::string tape_file(const std::string& tape_text) {
    std::string digest;
    crypto::from_hex(crypto::sha256_hex(tape_text), digest);
    std::string out;
    put_record(out, label(kOurHead));
    put_record(out, label(kWarning));
    put_record(out, label("<CHECKSUM>"));
    put_record(out, digest);
    put_record(out, label("</CHECKSUM>\n\n"));
    put_record(out, label("<KEYTAPE>"));
    put_record(out, tape_text);
    put_record(out, label("</KEYTAPE>\n\n"));
    return out;
}

bool open_tape_file(const std::string& bytes, std::string& tape_text, std::string* error) {
    size_t at = 0;
    std::string head;
    if (bytes.empty() || bytes[0] != '\0' || !get_record(bytes, at, head)) {
        tape_text = bytes;  // plain tape text
        return true;
    }
    if (head == label(kMscHead))
        return fail(error, "this is an MSC key tape. It stays closed: this appliance uses its own keys and never "
                           "opens MSC tapes. Load the tape your net's keymaster made with pna-keymaster");
    if (head != label(kOurHead)) return fail(error, "not a key tape file");
    std::string r[7];
    for (auto& x : r)
        if (!get_record(bytes, at, x)) return fail(error, "the key tape file is cut off");
    if (at != bytes.size() || r[0] != label(kWarning) || r[1] != label("<CHECKSUM>") ||
        r[3] != label("</CHECKSUM>\n\n") || r[4] != label("<KEYTAPE>") || r[6] != label("</KEYTAPE>\n\n"))
        return fail(error, "the key tape file is damaged");
    if (crypto::to_hex(r[2]) != crypto::sha256_hex(r[5])) {
        crypto::wipe(r[5]);
        return fail(error, "the key tape file's checksum does not match: it was changed or damaged");
    }
    tape_text = std::move(r[5]);
    return true;
}

Labels key_labels(const Tape& t, size_t index) {
    static const char* kMon[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    Labels l;
    if (index >= t.keys.size()) return l;
    const Key& k = t.keys[index];
    auto utc = [](int64_t s) {
        std::time_t tt = static_cast<std::time_t>(s);
        std::tm u{};
        gmtime_r(&tt, &u);
        return u;
    };
    std::tm f = utc(k.from), m = utc(t.made);
    l.ckr = k.indicator;
    l.name = k.indicator + " " + t.tape + two(f.tm_mon + 1) + two(f.tm_year % 100);
    l.desc = t.net + " KEY " + std::to_string(index + 1) + " OF " + std::to_string(t.keys.size());
    int h = t.period_hours;
    l.interval = h == 24 ? "Daily" : h == 24 * 7 ? "Weekly" : (h >= 24 * 28 && h <= 24 * 31) ? "Monthly"
               : "Every " + std::to_string(h) + " hours";
    l.created = two(m.tm_mday) + kMon[m.tm_mon] + std::to_string(m.tm_year + 1900) + "@" + two(m.tm_hour) + ":" +
                two(m.tm_min) + ":" + two(m.tm_sec);
    return l;
}

std::vector<std::string> label_lines(const Labels& l) {
    return {"KEY_CKR:" + l.ckr, "KEYNAME:" + l.name, "KEYDESC:" + l.desc, "INTRVAL:" + l.interval,
            "CREATED:" + l.created};
}

bool parse_tape(const std::string& bytes, Tape& out, std::string* error) {
    out = Tape{};
    std::string text;
    if (!open_tape_file(bytes, text, error)) return false;
    struct Wipe {
        std::string& s;
        ~Wipe() { crypto::wipe(s); }
    } wipe{text};
    auto L = lines_of(text);
    if (L.empty()) return fail(error, "not a key tape: it is empty");
    auto head = split_ws(L[0].text);
    if (head.size() != 4 || head[0] != "PNA" || head[1] != "KEY" || head[2] != "TAPE")
        return fail(error, "not a key tape: the first line must be PNA KEY TAPE 1");
    const bool v2 = head[3] == std::to_string(kTapeVersionCipher);
    if (head[3] != std::to_string(kTapeVersion) && !v2)
        return fail(error, "a key tape version " + head[3] + " needs a newer appliance; this one reads versions 1 and 2");
    if (!check_end(text, L, error)) return false;
    for (size_t i = 1; i + 1 < L.size(); ++i) {
        const std::string& l = L[i].text;
        auto w = split_ws(l);
        if (w[0] == "net") {
            out.net = l.substr(l.find("net") + 4);
            while (!out.net.empty() && out.net.back() == ' ') out.net.pop_back();
        } else if (w[0] == "tape" && w.size() == 2) {
            out.tape = w[1];
        } else if (w[0] == "cipher" && w.size() == 2 && v2) {
            out.cipher = cipher_id(w[1]);
            if (out.cipher.empty()) return fail(error, "a version 2 tape must name a cipher other than pna-aes");
        } else if (w[0] == "made" && w.size() == 2) {
            if (!parse_time(w[1], out.made)) return fail(error, "bad made time");
        } else if (w[0] == "period-hours" && w.size() == 2) {
            out.period_hours = std::atoi(w[1].c_str());
        } else if (w[0] == "key") {
            Key k;
            if (!read_key_line(w, k, false, v2, error)) return false;
            out.keys.push_back(std::move(k));
        } else {
            return fail(error, "unknown line on the key tape: " + w[0]);
        }
    }
    if (v2 && out.cipher.empty()) return fail(error, "a version 2 tape must have a cipher line");
    // The tape's CNSA 2.0 word: compliant only when it has the line, every
    // such line says compliant, and the tape is pna-aes. No line (an older
    // tape) or any other word is not compliant.
    {
        auto notes = compliance_notes(text, L.back().start);
        out.cnsa2 = !notes.empty() && out.cipher.empty();
        for (auto& v : notes) out.cnsa2 = out.cnsa2 && v == kCompliantWords;
    }
    if (!valid_net(out.net)) return fail(error, "the tape's net name is missing or not allowed");
    if (!valid_tape_id(out.tape)) return fail(error, "the tape's id must be three letters");
    if (out.keys.empty() || out.keys.size() > static_cast<size_t>(kMaxKeys)) return fail(error, "a tape holds 1 to 99 keys");
    for (size_t i = 0; i < out.keys.size(); ++i) {
        auto& k = out.keys[i];
        k.net = out.net;
        k.tape = out.tape;
        k.cipher = out.cipher;
        if (!valid_indicator(k.indicator, out.tape))
            return fail(error, "key indicator " + k.indicator + " must be the tape's letters and two digits");
        for (size_t j = 0; j < i; ++j)
            if (out.keys[j].indicator == k.indicator) return fail(error, "key " + k.indicator + " is on the tape twice");
    }
    return true;
}

std::string cipher_id(const std::string& name) {
    std::string o;
    if (name.empty() || name.size() > 32) return "";
    for (char c : name) {
        char l = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
        if (!((l >= 'a' && l <= 'z') || (l >= '0' && l <= '9') || l == '-')) return "";
        o += l;
    }
    return o == "pna-aes" ? "" : o;
}

// ---- Keyring

Keyring::Keyring(std::string path) : path_(std::move(path)) {}
Keyring::~Keyring() { wipe_keys(keys_); }

void Keyring::set_cipher(const std::string& name, KeyTest accept, CheckFn check) {
    std::lock_guard<std::mutex> g(mu_);
    cipher_ = cipher_id(name);
    accept_ = std::move(accept);
    check_ = std::move(check);
}

std::string Keyring::cipher() const { return cipher_.empty() ? "pna-aes" : cipher_; }

int64_t Keyring::now() const { return clock_ ? clock_() : static_cast<int64_t>(std::time(nullptr)); }

bool Keyring::load(std::string* error) {
    std::lock_guard<std::mutex> g(mu_);
    wipe_keys(keys_);
    bool exists = false;
    std::string text = read_file(path_, &exists);
    std::string err;
    if (exists && parse_keyring(text, keys_, &err)) {
        crypto::wipe(text);
        return true;
    }
    crypto::wipe(text);
    wipe_keys(keys_);
    // A save cut off between zeroing the old file and the rename leaves the
    // new file beside it: take it.
    bool tmp_exists = false;
    std::string tmp = read_file(path_ + ".new", &tmp_exists);
    std::string terr;
    if (tmp_exists && parse_keyring(tmp, keys_, &terr)) {
        crypto::wipe(tmp);
        if (std::rename((path_ + ".new").c_str(), path_.c_str()) != 0) return fail(error, "cannot rename " + path_ + ".new");
        return true;
    }
    crypto::wipe(tmp);
    wipe_keys(keys_);
    if (!exists) return true;  // no keys yet
    return fail(error, path_ + ": " + err);
}

bool earned_compliance(Route route, const Tape& t) {
    // The route sets the ceiling: only a plain tape loaded by hand passed no
    // public-key step. The tape's own line can only lower it.
    const bool route_allows = route == Route::Plain && t.cipher.empty();
    return route_allows && t.cnsa2;
}

bool Keyring::save_locked(std::string* error) {
    std::string body = std::string(kKeyringHead) + "\n";
    for (auto& k : keys_) {
        // A compliant key's note goes before its line (keys.h); an older core
        // skips notes, and drops them when it rewrites, which lowers, never raises.
        if (k.cnsa2 && k.cipher.empty())
            body += std::string("# ") + kComplianceNote + k.indicator + " " + kCompliantWords + "\n";
        body += key_line(k, true) + "\n";
    }
    std::string text = with_end(body);
    crypto::wipe(body);
    std::string tmp = path_ + ".new";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        crypto::wipe(text);
        return fail(error, "cannot write " + tmp + ": " + std::strerror(errno));
    }
    bool ok = write_all(fd, text) && ::fsync(fd) == 0;
    ::close(fd);
    crypto::wipe(text);
    if (!ok) {
        ::unlink(tmp.c_str());
        return fail(error, "cannot write " + tmp);
    }
    // Zero the old file in place before the new one takes its name.
    int old = ::open(path_.c_str(), O_WRONLY | O_CLOEXEC);
    if (old >= 0) {
        struct stat st {};
        if (::fstat(old, &st) == 0 && st.st_size > 0) {
            std::string zeros(static_cast<size_t>(st.st_size), '\0');
            if (write_all(old, zeros)) ::fsync(old);
        }
        ::close(old);
    }
    if (std::rename(tmp.c_str(), path_.c_str()) != 0) return fail(error, "cannot rename " + tmp);
    std::string dir = path_.substr(0, path_.find_last_of('/') == std::string::npos ? 0 : path_.find_last_of('/'));
    int dfd = ::open(dir.empty() ? "." : dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) {
        ::fsync(dfd);
        ::close(dfd);
    }
    return true;
}

bool Keyring::import_tape(const std::string& text, Route route, ImportResult& r, std::string* error) {
    Tape t;
    if (!parse_tape(text, t, error)) {
        wipe_keys(t.keys);
        return false;
    }
    r = ImportResult{};
    r.net = t.net;
    r.tape = t.tape;
    r.cnsa2 = earned_compliance(route, t);
    for (auto& k : t.keys) k.cnsa2 = r.cnsa2;
    const int64_t n = now();
    std::lock_guard<std::mutex> g(mu_);
    if (t.cipher != cipher_) {
        wipe_keys(t.keys);
        return fail(error, "tape " + t.tape + " is for the cipher " + (t.cipher.empty() ? "pna-aes" : t.cipher) +
                               ", but this appliance's cipher slot holds " + (cipher_.empty() ? "pna-aes" : cipher_) +
                               ": load the net's packet with its cipher module first");
    }
    if (accept_)
        for (auto& k : t.keys) {
            std::string e;
            if (!accept_(k.indicator, k.secret, &e)) {
                wipe_keys(t.keys);
                return fail(error, "tape " + t.tape + " not loaded: " + e);
            }
        }
    for (auto& k : t.keys)
        for (auto& h : keys_)
            if (h.indicator == k.indicator && (h.secret != k.secret || h.net != k.net)) {
                wipe_keys(t.keys);
                return fail(error, "key " + k.indicator + " is already held from another tape: zeroize tape " + h.tape +
                                       " first if this one replaces it");
            }
    std::vector<Key> before = keys_;
    for (auto& k : t.keys) {
        if (k.until + kReceiveHold <= n) {
            ++r.expired;
            continue;
        }
        bool held = false;
        for (auto& h : keys_)
            if (h.indicator == k.indicator) {
                held = true;
                // The same key by a route that isn't compliant: it is exposed now.
                if (h.cnsa2 && !k.cnsa2) {
                    h.cnsa2 = false;
                    ++r.lowered;
                }
                // Never raised: the reply says not compliant if any held copy isn't.
                if (!h.cnsa2) r.cnsa2 = false;
            }
        if (held) {
            ++r.already;
            continue;
        }
        keys_.push_back(k);
        ++r.added;
    }
    wipe_keys(t.keys);
    std::sort(keys_.begin(), keys_.end(), [](const Key& a, const Key& b) {
        return a.from != b.from ? a.from < b.from : a.indicator < b.indicator;
    });
    if ((r.added || r.lowered) && !save_locked(error)) {
        wipe_keys(keys_);
        keys_ = before;
        wipe_keys(before);
        return false;
    }
    wipe_keys(before);
    return true;
}

std::string key_check(const std::string& indicator, const std::string& secret) {
    static const char* b32 = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    std::string d;
    crypto::from_hex(crypto::sha256_hex("PNA KEY CHECK 1|" + indicator + "|" + secret), d);
    uint32_t v = (static_cast<uint32_t>(static_cast<unsigned char>(d[0])) << 16) |
                 (static_cast<uint32_t>(static_cast<unsigned char>(d[1])) << 8) | static_cast<unsigned char>(d[2]);
    std::string o;
    for (int i = 3; i >= 0; --i) o += b32[(v >> (4 + 5 * i)) & 31];
    return o;
}

std::vector<Info> Keyring::list() {
    const int64_t n = now();
    std::lock_guard<std::mutex> g(mu_);
    std::vector<Info> out;
    for (auto& k : keys_) {
        Info i{k.indicator, k.net, k.tape, k.from, k.until, "", "", k.cipher.empty() ? "pna-aes" : k.cipher,
               k.cipher == cipher_};
        if (i.usable) i.check = check_ ? check_(k.indicator, k.secret) : key_check(k.indicator, k.secret);
        i.state = n < k.from ? "next" : n < k.until ? "current" : "receive only";
        i.cnsa2 = k.cnsa2 && k.cipher.empty();
        out.push_back(i);
    }
    return out;
}

int Keyring::mark_exposed(const Tape& t, std::string* error) {
    std::lock_guard<std::mutex> g(mu_);
    int n = 0;
    for (auto& h : keys_)
        for (auto& k : t.keys)
            if (h.cnsa2 && h.indicator == k.indicator && h.secret == k.secret) {
                h.cnsa2 = false;
                ++n;
            }
    if (n && !save_locked(error)) return -1;
    return n;
}

std::vector<Info> Keyring::for_sending() {
    std::vector<Info> out;
    for (auto& i : list())
        if (i.state == "current" && i.usable) out.push_back(i);
    return out;
}

bool Keyring::send_key(const std::string& indicator, std::string& secret, std::string* error) {
    const int64_t n = now();
    std::lock_guard<std::mutex> g(mu_);
    for (auto& k : keys_)
        if (k.indicator == indicator) {
            if (k.cipher != cipher_)
                return fail(error, "key " + indicator + " is for the cipher " + (k.cipher.empty() ? "pna-aes" : k.cipher) +
                                       ", which is not in this appliance's cipher slot");
            if (n < k.from) return fail(error, "key " + indicator + " starts at " + time_text(k.from));
            if (n >= k.until) return fail(error, "key " + indicator + " ended at " + time_text(k.until));
            secret = k.secret;
            return true;
        }
    return fail(error, "no key " + indicator + " is loaded");
}

bool Keyring::receive_key(const std::string& indicator, std::string& secret) {
    const int64_t n = now();
    std::lock_guard<std::mutex> g(mu_);
    for (auto& k : keys_)
        if (k.indicator == indicator && k.cipher == cipher_ && n < k.until + kReceiveHold && n >= k.from - kReceiveHold) {
            secret = k.secret;
            return true;
        }
    return false;
}

std::vector<std::string> Keyring::sweep() {
    const int64_t n = now();
    std::lock_guard<std::mutex> g(mu_);
    std::vector<std::string> lines;
    std::vector<Key> keep;
    for (auto& k : keys_) {
        if (k.until + kReceiveHold <= n) {
            lines.push_back("key " + k.indicator + " (" + k.net + ") ended " + time_text(k.until) + ": zeroized");
            crypto::wipe(k.secret);
        } else {
            keep.push_back(std::move(k));
        }
    }
    keys_ = std::move(keep);
    if (!lines.empty()) {
        std::string err;
        if (!save_locked(&err)) lines.push_back("could not rewrite the key file: " + err);
    }
    return lines;
}

int Keyring::zeroize(const std::string& which, std::string* error) {
    std::lock_guard<std::mutex> g(mu_);
    std::vector<Key> keep;
    int n = 0;
    for (auto& k : keys_) {
        if (k.indicator == which || k.tape == which) {
            crypto::wipe(k.secret);
            ++n;
        } else {
            keep.push_back(std::move(k));
        }
    }
    keys_ = std::move(keep);
    if (n && !save_locked(error)) return -1;
    if (!n && error) *error = "no key or tape " + which + " is held";
    return n;
}

}  // namespace keys
}  // namespace pna
