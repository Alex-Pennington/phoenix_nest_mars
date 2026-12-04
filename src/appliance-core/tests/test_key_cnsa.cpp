// The CNSA 2.0 label on net keys (keys.h, docs/crypto.md "CNSA 2.0 label").
// A key is "CNSA 2.0 compliant" only when it is AES-256 pna-aes and reached
// the box with no public-key step: a plain tape loaded by hand. Everything
// that passed X25519 is "not CNSA 2.0 compliant", whatever the tape says.
//
//   1. A sealed tape never carries the compliant mark: one sent over the
//      loopback air and opened; one sealed to a stick with tape_seal out and
//      opened from the file (and from the handout file); one whose inner
//      plain text carries a forged compliant line. The keymaster's own
//      net_tape copy, and its hand-loaded copy once it seals it, too.
//   2. A plain stick tape from pna-keymaster, loaded by hand, is compliant,
//      and stays so across a restart.
//   3. Legacy: a tape with no line, and a keyring from before the label, are
//      not compliant.
//   4. A tape for another cipher (the toy test module) is not compliant,
//      even with a forged line.
//   5. The label blocks nothing: not-compliant keys send and read.
//
// Calls are made up and every tape is a throwaway made here.
#include "../src/api_server.h"
#include "../src/core.h"
#include "../src/crypto.h"
#include "../src/json.h"
#include "../src/keys.h"
#include "../src/loopback_modem.h"
#include "../src/station.h"
#include "check.h"
#include "services_fixture.h"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <thread>
#include <unistd.h>

using namespace pna;
namespace fs = std::filesystem;

static const std::string kBuild = PNA_BUILD_DIR;
static const std::string kYes = "CNSA 2.0 compliant";
static const std::string kNo = "not CNSA 2.0 compliant";

static bool wait_for(const std::function<bool()>& cond, int ms = 8000) {
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (cond()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return cond();
}

static std::string esc(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        if (c == '\n') {
            o += "\\n";
            continue;
        }
        if (c == '\r') {
            o += "\\r";
            continue;
        }
        o += c;
    }
    return o;
}

static JsonValue call(Core& c, std::initializer_list<std::pair<std::string, std::string>> kv) {
    std::string line = "{";
    bool first = true;
    for (auto& [k, v] : kv) {
        if (!first) line += ",";
        first = false;
        line += "\"" + k + "\":\"" + esc(v) + "\"";
    }
    line += "}";
    JsonValue out;
    parse_json(ApiServer::handle(c, line), out);
    return out;
}
static bool ok(const JsonValue& v) {
    const JsonValue* o = v.get("ok");
    return o && o->type == JsonValue::Type::Bool && o->b;
}
static bool flag(const JsonValue& v, const char* k, bool want) {
    const JsonValue* o = v.get(k);
    return o && o->type == JsonValue::Type::Bool && o->b == want;
}
static std::string str(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x && x->type == JsonValue::Type::String ? x->s : "";
}
static double num(const JsonValue& v, const char* k) {
    const JsonValue* x = v.get(k);
    return x && x->type == JsonValue::Type::Number ? x->n : -1;
}

static std::string read_all(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}
static void write_all(const fs::path& p, const std::string& s) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << s;
}

// The "end" line again over the text before it, as a keymaster with an editor would.
static std::string rehash(const std::string& text) {
    size_t at = text.rfind("\nend ");
    std::string body = text.substr(0, at + 1);
    return body + "end " + crypto::sha256_hex(body) + "\n";
}
static std::string replace_all(std::string s, const std::string& from, const std::string& to) {
    for (size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size())) s.replace(at, from.size(), to);
    return s;
}

// Every key of `tape` in keys_list: its count, and whether each has `want`
// as compliance and the matching cnsa2_compliant.
static int labelled(Core& c, const std::string& tape, const std::string& want) {
    JsonValue r = call(c, {{"cmd", "keys_list"}});
    const JsonValue* ks = r.get("keys");
    if (!ok(r) || !ks) return -1;
    int n = 0;
    for (auto& k : ks->arr) {
        if (str(k, "tape") != tape) continue;
        if (str(k, "compliance") != want || !flag(k, "cnsa2_compliant", want == kYes)) return -1;
        ++n;
    }
    return n;
}

struct Box {
    std::unique_ptr<Core> core;
    std::shared_ptr<keys::Keyring> keys;
    std::shared_ptr<station::Identity> id;
    std::string fp, base;
};

static Box make_box(const fs::path& dir, const std::string& call, std::unique_ptr<ModemDriver> modem) {
    Box b;
    b.base = (dir / call).string();
    b.core = std::make_unique<Core>(on_mars_link(CoreConfig{call, b.base + ".db", 3, 1, true}), std::move(modem));
    b.core->set_services(test_services());
    b.keys = std::make_shared<keys::Keyring>(b.base + ".keys");
    std::string err;
    b.keys->load(&err);
    b.core->set_keyring(b.keys);
    b.id = std::make_shared<station::Identity>();
    CHECK(station::make_identity(call, static_cast<int64_t>(std::time(nullptr)), *b.id, &err));
    CHECK(station::save_identity(b.base + ".id", *b.id, &err));
    b.fp = station::fingerprint(station::card_of(*b.id));
    b.core->set_identity(b.id, b.base + ".id");
    b.core->start();
    return b;
}

// Today, YYYYMMDD, UTC.
static std::string today() {
    return keys::time_text(static_cast<int64_t>(std::time(nullptr))).substr(0, 8);
}

// A pna-keymaster tape, unframed the way `appliance-cli keys import` does.
static std::string keymaster_tape(const fs::path& dir, const std::string& name, const std::string& net,
                                  const std::string& extra = "") {
    fs::path out = dir / name;
    std::string cmd = kBuild + "/pna-keymaster --net \"" + net + "\" --start " + today() + " --days 3 " + extra +
                      " --out " + out.string() + " > /dev/null";
    CHECK(std::system(cmd.c_str()) == 0);
    std::string bytes = read_all(out), plain, err;
    CHECK(keys::looks_framed(bytes));
    CHECK(keys::open_tape_file(bytes, plain, &err));
    return plain;
}

static std::string tape_id_of(const std::string& text) {
    keys::Tape t;
    std::string err;
    CHECK(keys::parse_tape(text, t, &err));
    for (auto& k : t.keys) crypto::wipe(k.secret);
    return t.tape;
}

// ---- Units: the rule itself, without a station.
static void units(const fs::path& dir) {
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    const int64_t start = now - now % 86400;
    std::string err;
    keys::Tape t;
    CHECK(keys::make_tape("UNIT NET", start, 2, 24, now, t, &err));
    // A tape not marked by its maker says not compliant; marked, compliant.
    CHECK(!t.cnsa2);
    std::string plain_no = keys::format_tape(t);
    CHECK(plain_no.find("# COMPLIANCE:NOT CNSA 2.0 COMPLIANT\n") != std::string::npos);
    t.cnsa2 = true;
    std::string plain_yes = keys::format_tape(t);
    CHECK(plain_yes.find("# COMPLIANCE:CNSA 2.0 COMPLIANT\n") != std::string::npos);
    keys::Tape p;
    CHECK(keys::parse_tape(plain_yes, p, &err) && p.cnsa2);
    CHECK(keys::parse_tape(plain_no, p, &err) && !p.cnsa2);
    // Only a plain route with a compliant line earns the mark.
    CHECK(keys::parse_tape(plain_yes, p, &err));
    CHECK(keys::earned_compliance(keys::Route::Plain, p));
    CHECK(!keys::earned_compliance(keys::Route::Sealed, p));
    CHECK(!keys::earned_compliance(keys::Route::MadeHere, p));
    CHECK(!keys::earned_compliance(keys::Route::Unproven, p));
    CHECK(keys::parse_tape(plain_no, p, &err));
    for (auto r : {keys::Route::Plain, keys::Route::Sealed, keys::Route::MadeHere, keys::Route::Unproven})
        CHECK(!keys::earned_compliance(r, p));
    // 3. A tape from before the label (no line) is readable, and not compliant.
    std::string legacy = rehash(replace_all(plain_yes, "# COMPLIANCE:CNSA 2.0 COMPLIANT\n", ""));
    CHECK(legacy.find("COMPLIANCE") == std::string::npos);
    CHECK(keys::parse_tape(legacy, p, &err) && !p.cnsa2);
    CHECK(!keys::earned_compliance(keys::Route::Plain, p));
    // A line that says anything else, or two lines that disagree, is not compliant.
    std::string odd = rehash(replace_all(plain_yes, "# COMPLIANCE:CNSA 2.0 COMPLIANT\n", "# COMPLIANCE:MAYBE\n"));
    CHECK(keys::parse_tape(odd, p, &err) && !p.cnsa2);
    std::string two = rehash(replace_all(plain_yes, "# COMPLIANCE:CNSA 2.0 COMPLIANT\n",
                                         "# COMPLIANCE:CNSA 2.0 COMPLIANT\n# COMPLIANCE:NOT CNSA 2.0 COMPLIANT\n"));
    CHECK(keys::parse_tape(two, p, &err) && !p.cnsa2);
    // A line after the end line isn't covered by the end check, so it counts for nothing.
    std::string after = rehash(replace_all(plain_yes, "# COMPLIANCE:CNSA 2.0 COMPLIANT\n", "")) +
                        "# COMPLIANCE:CNSA 2.0 COMPLIANT\n";
    CHECK(keys::parse_tape(after, p, &err) && !p.cnsa2);
    // A line someone changed without the end check fails the tape outright.
    CHECK(!keys::parse_tape(replace_all(plain_no, "NOT CNSA 2.0 COMPLIANT", "CNSA 2.0 COMPLIANT"), p, &err));

    // 3. The keyring: a compliant key is kept across a restart; a keyring
    // written before the label (no notes) reads not compliant.
    fs::path kp = dir / "unit.keys";
    {
        keys::Keyring kr(kp.string());
        CHECK(kr.load(&err));
        keys::ImportResult r;
        CHECK(kr.import_tape(plain_yes, keys::Route::Plain, r, &err) && r.added == 2 && r.cnsa2);
        for (auto& i : kr.list()) CHECK(i.cnsa2 && i.compliance() == kYes);
    }
    {
        keys::Keyring kr(kp.string());
        CHECK(kr.load(&err));
        CHECK(kr.list().size() == 2);
        for (auto& i : kr.list()) CHECK(i.cnsa2);
    }
    std::string file = read_all(kp);
    CHECK(file.find("# COMPLIANCE:" + t.keys[0].indicator + " CNSA 2.0 COMPLIANT") != std::string::npos);
    // The same file as a core before this change wrote it: no notes.
    std::string old;
    {
        std::istringstream in(file);
        for (std::string l; std::getline(in, l);)
            if (l.rfind("#", 0) != 0) old += l + "\n";
    }
    write_all(kp, rehash(old));
    {
        keys::Keyring kr(kp.string());
        CHECK(kr.load(&err));
        CHECK(kr.list().size() == 2);
        for (auto& i : kr.list()) CHECK(!i.cnsa2 && i.compliance() == kNo);
        // Loading the compliant tape again by hand never raises a held key.
        keys::ImportResult r;
        CHECK(kr.import_tape(plain_yes, keys::Route::Plain, r, &err) && r.already == 2 && !r.cnsa2);
        for (auto& i : kr.list()) CHECK(!i.cnsa2);
    }
    // A compliant held key that arrives again sealed is lowered.
    fs::remove(kp);
    {
        keys::Keyring kr(kp.string());
        keys::ImportResult r;
        CHECK(kr.import_tape(plain_yes, keys::Route::Plain, r, &err) && r.cnsa2);
        CHECK(kr.import_tape(plain_yes, keys::Route::Sealed, r, &err) && r.already == 2 && r.lowered == 2 && !r.cnsa2);
        for (auto& i : kr.list()) CHECK(!i.cnsa2);
        // and the 3-argument form is a route nobody vouched for.
        keys::Keyring k2((dir / "unit2.keys").string());
        CHECK(k2.import_tape(plain_yes, r, &err) && r.added == 2 && !r.cnsa2);
    }
    // mark_exposed lowers only the same keys.
    fs::remove(kp);
    {
        keys::Keyring kr(kp.string());
        keys::ImportResult r;
        CHECK(kr.import_tape(plain_yes, keys::Route::Plain, r, &err));
        keys::Tape other;
        CHECK(keys::make_tape("UNIT NET", start, 2, 24, now, other, &err));
        CHECK(kr.mark_exposed(other, &err) == 0);
        CHECK(keys::parse_tape(plain_yes, p, &err));
        CHECK(kr.mark_exposed(p, &err) == 2);
        for (auto& i : kr.list()) CHECK(!i.cnsa2);
        keys::Keyring again(kp.string());
        CHECK(again.load(&err));
        for (auto& i : again.list()) CHECK(!i.cnsa2);
        for (auto& k : other.keys) crypto::wipe(k.secret);
    }
    for (auto& k : p.keys) crypto::wipe(k.secret);
    for (auto& k : t.keys) crypto::wipe(k.secret);

    // 4. Another cipher's tape: its keys are not AES-256 pna-aes.
    keys::Tape v2;
    CHECK(keys::make_tape("TOY NET", start, 2, 24, now, v2, &err, "toy-text", 16));
    v2.cnsa2 = true;  // even when its maker says so
    std::string toy = keys::format_tape(v2);
    CHECK(toy.find("PNA KEY TAPE 2") == 0 && toy.find("# COMPLIANCE:NOT CNSA 2.0 COMPLIANT") != std::string::npos);
    std::string toy_forged = rehash(replace_all(toy, "NOT CNSA 2.0 COMPLIANT", "CNSA 2.0 COMPLIANT"));
    CHECK(keys::parse_tape(toy_forged, p, &err) && !p.cnsa2 && p.cipher == "toy-text");
    CHECK(!keys::earned_compliance(keys::Route::Plain, p));
    {
        keys::Keyring kr((dir / "toy.keys").string());
        kr.set_cipher("toy-text", nullptr, nullptr);
        keys::ImportResult r;
        CHECK(kr.import_tape(toy_forged, keys::Route::Plain, r, &err) && r.added == 2 && !r.cnsa2);
        for (auto& i : kr.list()) CHECK(!i.cnsa2 && i.usable);
        // 5. It still sends.
        std::string secret;
        CHECK(kr.send_key(v2.keys[0].indicator, secret, &err));
        crypto::wipe(secret);
    }
    for (auto& k : p.keys) crypto::wipe(k.secret);
    for (auto& k : v2.keys) crypto::wipe(k.secret);
}

// ---- pna-keymaster sets the field when it issues the tape.
static void keymaster_tool(const fs::path& dir) {
    std::string plain = keymaster_tape(dir, "aes.ekt", "TOOL NET");
    CHECK(plain.find("\n# COMPLIANCE:CNSA 2.0 COMPLIANT\n") != std::string::npos);
    keys::Tape t;
    std::string err;
    CHECK(keys::parse_tape(plain, t, &err) && t.cnsa2 && t.cipher.empty());
    for (auto& k : t.keys) crypto::wipe(k.secret);
    // 4. With the toy test module in the slot folder: another cipher, not compliant.
    fs::create_directories(dir / "toy");
    fs::copy_file(kBuild + "/test_text_module.so", dir / "toy" / "module.so", fs::copy_options::overwrite_existing);
    std::string toy = keymaster_tape(dir, "toy.ekt", "TOY NET", "--cipher " + (dir / "toy").string());
    CHECK(toy.find("PNA KEY TAPE 2") == 0);
    CHECK(toy.find("\n# COMPLIANCE:NOT CNSA 2.0 COMPLIANT\n") != std::string::npos);
    CHECK(keys::parse_tape(toy, t, &err) && !t.cnsa2);
    for (auto& k : t.keys) crypto::wipe(k.secret);
}

// ---- Stations: every route a key reaches a keyring by.
static void stations(const fs::path& dir) {
    auto ma = std::make_unique<LoopbackModem>(0);
    auto mb = std::make_unique<LoopbackModem>(0);
    LoopbackModem::connect(*ma, *mb);
    Box A = make_box(dir, "NCS-A", std::move(ma));  // the keymaster
    Box B = make_box(dir, "STA-B", std::move(mb));  // on the air with A
    Box C = make_box(dir, "STA-C", std::make_unique<LoopbackModem>(0));  // sticks only
    Box D = make_box(dir, "STA-D", std::make_unique<LoopbackModem>(0));  // a handout on a stick

    // Cards by stick, read back by voice; the members name A keymaster.
    const std::string acard = str(call(*A.core, {{"cmd", "station_card"}}), "card");
    for (Box* m : {&B, &C, &D}) {
        const std::string call_sign = m->id->station;
        CHECK(ok(call(*A.core, {{"cmd", "card_import"}, {"text", str(call(*m->core, {{"cmd", "station_card"}}), "card")}})));
        CHECK(ok(call(*A.core, {{"cmd", "card_check"}, {"station", call_sign}, {"fingerprint", m->fp}})));
        CHECK(ok(call(*m->core, {{"cmd", "card_import"}, {"text", acard}})));
        CHECK(ok(call(*m->core, {{"cmd", "card_check"}, {"station", "NCS-A"}, {"fingerprint", A.fp}, {"keymaster", "Y"}})));
    }

    // 2. A plain stick tape from pna-keymaster, loaded by hand: compliant.
    const std::string hand = keymaster_tape(dir, "hand.ekt", "HAND NET");
    const std::string hand_id = tape_id_of(hand);
    JsonValue r = call(*C.core, {{"cmd", "key_import"}, {"text", hand}});
    CHECK(ok(r) && num(r, "added") == 3 && str(r, "compliance") == kYes && flag(r, "cnsa2_compliant", true));
    CHECK(labelled(*C.core, hand_id, kYes) == 3);
    r = call(*C.core, {{"cmd", "rally_status"}});
    const JsonValue* now_keys = r.get("keys_now");
    CHECK(ok(r) && now_keys && now_keys->arr.size() == 1 && str(now_keys->arr[0], "compliance") == kYes &&
          flag(now_keys->arr[0], "cnsa2_compliant", true));
    {
        // Kept with the key: a new keyring on the same file reads it the same.
        keys::Keyring again(C.base + ".keys");
        std::string err;
        CHECK(again.load(&err));
        for (auto& i : again.list()) CHECK(i.tape != hand_id || i.cnsa2);
    }

    // 1a. Over the air: net_tape seals A's tape to B and sends it; B opens it.
    r = call(*A.core, {{"cmd", "net_tape"}, {"service", "mars"}, {"net", "AIR NET"}, {"days", "2"},
                       {"members", "STA-B"}, {"send", "Y"}});
    CHECK(ok(r));
    const std::string air_id = str(r, "tape");
    std::string b_msg;
    if (const JsonValue* s = r.get("sealed"))
        for (auto& x : s->arr)
            if (str(x, "station") == "STA-B") b_msg = str(x, "id");
    CHECK(!b_msg.empty());
    // The keymaster's own copy was made here to be sealed: not compliant.
    CHECK(labelled(*A.core, air_id, kNo) == 2);
    CHECK(wait_for([&] { return B.core->get(b_msg).has_value(); }));
    r = call(*B.core, {{"cmd", "key_open"}, {"id", b_msg}});
    CHECK(ok(r) && num(r, "added") == 2 && str(r, "compliance") == kNo && flag(r, "cnsa2_compliant", false));
    CHECK(labelled(*B.core, air_id, kNo) == 2);

    // 1b. On a stick: the keymaster loads a compliant pna-keymaster tape by
    // hand, then seals it to C with tape_seal out. The sealed copy passed
    // X25519, so C stores not compliant, and A's own copy is lowered.
    const std::string stick = keymaster_tape(dir, "stick.ekt", "STICK NET");
    const std::string stick_id = tape_id_of(stick);
    CHECK(stick.find("# COMPLIANCE:CNSA 2.0 COMPLIANT") != std::string::npos);
    r = call(*A.core, {{"cmd", "key_import"}, {"text", stick}});
    CHECK(ok(r) && str(r, "compliance") == kYes);
    CHECK(labelled(*A.core, stick_id, kYes) == 3);
    fs::create_directories(dir / "stick-c");
    fs::create_directories(dir / "stick-d");
    r = call(*A.core, {{"cmd", "tape_seal"}, {"text", stick}, {"to", "STA-C"}, {"out", (dir / "stick-c").string()}});
    CHECK(ok(r) && r.get("sealed") && r.get("sealed")->arr.size() == 1);
    const std::string sealed_c = r.get("sealed") && !r.get("sealed")->arr.empty() ? str(r.get("sealed")->arr[0], "text") : "";
    CHECK(sealed_c.find("PNA SEALED TAPE 1") != std::string::npos);
    CHECK(labelled(*A.core, stick_id, kNo) == 3);
    write_all(dir / "stick-c" / "sealed.txt", sealed_c);
    r = call(*C.core, {{"cmd", "key_open"}, {"text", read_all(dir / "stick-c" / "sealed.txt")}});
    CHECK(ok(r) && num(r, "added") == 3 && str(r, "compliance") == kNo && flag(r, "cnsa2_compliant", false));
    CHECK(labelled(*C.core, stick_id, kNo) == 3);
    // The same tape in a handout on a stick for D: sealed too, not compliant.
    r = call(*A.core, {{"cmd", "tape_seal"}, {"text", stick}, {"to", "STA-D"}, {"out", (dir / "stick-d").string()}});
    CHECK(ok(r));
    CHECK(fs::exists(dir / "stick-d" / "HANDOUT-STA-D.TXT"));
    r = call(*D.core, {{"cmd", "handout_import"}, {"file", (dir / "stick-d" / "HANDOUT-STA-D.TXT").string()}});
    CHECK(ok(r) && flag(r, "tape_opened", true) && str(r, "compliance") == kNo && flag(r, "cnsa2_compliant", false));
    CHECK(labelled(*D.core, stick_id, kNo) == 3);

    // 1c. A forged line: the inner plain text says compliant, and it goes
    // sealed over the air. The station stores what the route allows.
    std::string forged;
    {
        const int64_t now = static_cast<int64_t>(std::time(nullptr));
        keys::Tape t;
        std::string err;
        CHECK(keys::make_tape("FORGED NET", now - now % 86400, 2, 24, now, t, &err));
        t.cnsa2 = true;
        forged = keys::format_tape(t);
        for (auto& k : t.keys) crypto::wipe(k.secret);
        keys::Tape check;
        CHECK(keys::parse_tape(forged, check, &err) && check.cnsa2);  // the line really says compliant
        for (auto& k : check.keys) crypto::wipe(k.secret);
    }
    const std::string forged_id = tape_id_of(forged);
    r = call(*A.core, {{"cmd", "tape_seal"}, {"service", "mars"}, {"text", forged}, {"to", "STA-B"}, {"send", "Y"}});
    CHECK(ok(r));
    std::string f_msg = r.get("sealed") && !r.get("sealed")->arr.empty() ? str(r.get("sealed")->arr[0], "id") : "";
    CHECK(!f_msg.empty());
    CHECK(wait_for([&] { return B.core->get(f_msg).has_value(); }));
    r = call(*B.core, {{"cmd", "key_open"}, {"id", f_msg}});
    CHECK(ok(r) && num(r, "added") == 2 && str(r, "compliance") == kNo && flag(r, "cnsa2_compliant", false));
    CHECK(labelled(*B.core, forged_id, kNo) == 2);
    // The forged tape sealed by hand to C and opened from text: the same.
    {
        station::Card cc = station::card_of(*C.id);
        std::string sealed, err;
        CHECK(station::seal_tape(forged, "FORGED NET", forged_id, *A.id, cc, sealed, &err));
        r = call(*C.core, {{"cmd", "key_open"}, {"text", sealed}});
        CHECK(ok(r) && str(r, "compliance") == kNo);
        CHECK(labelled(*C.core, forged_id, kNo) == 2);
    }

    // The hand tape C holds compliant, arriving again sealed: lowered, never kept high.
    {
        station::Card cc = station::card_of(*C.id);
        std::string sealed, err;
        CHECK(station::seal_tape(hand, "HAND NET", hand_id, *A.id, cc, sealed, &err));
        r = call(*C.core, {{"cmd", "key_open"}, {"text", sealed}});
        CHECK(ok(r) && num(r, "already") == 3 && str(r, "compliance") == kNo);
        CHECK(labelled(*C.core, hand_id, kNo) == 3);
    }

    // 3. Legacy: a tape with no line, loaded by hand, is not compliant.
    {
        std::string legacy = keymaster_tape(dir, "legacy.ekt", "OLD NET");
        legacy = rehash(replace_all(legacy, "# COMPLIANCE:CNSA 2.0 COMPLIANT\n", ""));
        r = call(*D.core, {{"cmd", "key_import"}, {"text", legacy}});
        CHECK(ok(r) && num(r, "added") == 3 && str(r, "compliance") == kNo);
        CHECK(labelled(*D.core, tape_id_of(legacy), kNo) == 3);
    }

    // 5. Nothing is blocked: A sends codress to B with the AIR NET key, which
    // is not compliant at both ends, and B reads it.
    std::string ind;
    for (auto& k : A.keys->for_sending())
        if (k.tape == air_id) ind = k.indicator;
    CHECK(!ind.empty());
    r = call(*A.core, {{"cmd", "compose_send"}, {"service", "mars"}, {"template", "FREE_FORM"},
                       {"procedure", "ACP127_CODRESS"}, {"key", ind}, {"prec", "P"}, {"routing", "UHAAAA"},
                       {"originator", "NCS-A"}, {"from", "MARS STATION NCS-A"}, {"to", "UHAAAA/STA-B"},
                       {"to_station", "STA-B"}, {"text", "LABEL BLOCKS NOTHING"}});
    CHECK(ok(r));
    const std::string sent = str(r, "id");
    CHECK(wait_for([&] { return B.core->get(sent).has_value(); }));
    r = call(*B.core, {{"cmd", "parse_traffic"}, {"id", sent}});
    CHECK(ok(r) && flag(r, "deciphered", true) && str(r, "text").find("LABEL BLOCKS NOTHING") != std::string::npos);
    // And B answers with the same not-compliant key.
    r = call(*B.core, {{"cmd", "compose_send"}, {"service", "mars"}, {"template", "FREE_FORM"},
                       {"procedure", "ACP127_CODRESS"}, {"key", ind}, {"prec", "P"}, {"routing", "UHAAAA"},
                       {"originator", "STA-B"}, {"from", "MARS STATION STA-B"}, {"to", "UHAAAA/NCS-A"},
                       {"to_station", "NCS-A"}, {"text", "READ YOU"}});
    CHECK(ok(r));
    const std::string back = str(r, "id");
    CHECK(wait_for([&] { return A.core->get(back).has_value(); }));
    r = call(*A.core, {{"cmd", "parse_traffic"}, {"id", back}});
    CHECK(ok(r) && flag(r, "deciphered", true));
    // Every not-compliant key still offers to send (keys_list usable, for_sending).
    for (Box* m : {&B, &C, &D})
        for (auto& k : m->keys->list())
            if (!k.cnsa2 && k.state == "current") {
                std::string secret, err;
                CHECK(k.usable && m->keys->send_key(k.indicator, secret, &err));
                crypto::wipe(secret);
            }

    for (Box* m : {&A, &B, &C, &D}) m->core->stop();
}

int main() {
    fs::path dir = fs::temp_directory_path() / ("pna_key_cnsa_" + std::to_string(::getpid()));
    fs::remove_all(dir);
    for (const char* sub : {"units", "tool", "stations"}) fs::create_directories(dir / sub);
    units(dir / "units");
    keymaster_tool(dir / "tool");
    stations(dir / "stations");
    fs::remove_all(dir);
    return check::report("test_key_cnsa");
}
