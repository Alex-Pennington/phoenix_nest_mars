// First start: a box taken out of the can has no station call yet. Rather
// than have the member edit a settings file, appliance-core answers on its
// API port in setup mode until it is told the call:
//
//   {"cmd":"setup_status"}                     what the box needs
//   {"cmd":"setup_station","call":"STA-B"}     sets the call, makes the station
//                                              keys and card, then the station starts
//
// The call is kept in DB_DIR/station-call, written by the core. A station
// given in the settings file or on the command line wins over it, so the
// settings-file route keeps working, and setup never writes the settings
// file: it can't touch tx-cmd, tx-arg, advisor, link or anything else there.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace pna {
namespace station {
struct Identity;
}
namespace first_start {

// Where the call set at first start is kept.
std::string call_file(const std::string& db_dir);
// The call set at first start, if there is one.
bool saved_call(const std::string& db_dir, std::string& call);

// What setup needs of a station that has keys and forms. The ALE side
// (pna_ale) runs setup with none of it: the call alone is set. The messaging
// core's (core_setup, first_start_core.cpp) makes the station keys and
// answers the SETUP form and the guide.
struct Keys {
    bool made = false;
    std::string fingerprint, card;  // the station's card and its fingerprint
};
// Makes (or reads) the station keys for a call. False with *err when it can't.
using KeyMaker = std::function<bool(const std::string& db_dir, const std::string& call, int64_t now, Keys* out,
                                    std::string* err)>;
struct Setup {
    KeyMaker keys;  // none: no station keys are made
    // Takes a request before the call is looked at (form_*, guide_*); nullopt
    // when it is not its. call_set says whether the call is saved; run is
    // setup's own handler, for a form's action.
    std::function<std::optional<std::string>(const std::string& line, const std::string& cmd, bool call_set,
                                             const std::function<std::string(const std::string&)>& run)>
        extra;
};

// Handles one setup-mode request line and returns the reply (no newline).
// On setup_station it checks the call, makes and saves the station keys (when
// `setup` makes any) where the station looks for them, then writes the call
// file; *call_set gets the call.
std::string handle(const Setup& setup, const std::string& db_dir, int64_t now, const std::string& line,
                   std::string* call_set);

// Serves setup mode on 127.0.0.1:port until a call is set (returned) or
// *stop turns true (returns ""). False in *opened when the port can't open.
std::string serve(const Setup& setup, const std::string& db_dir, uint16_t port, const std::atomic<bool>* stop,
                  bool* opened);

// The messaging core's setup (first_start_core.cpp, pna_core), and the calls
// above made with it.
const Setup& core_setup();
std::string handle(const std::string& db_dir, int64_t now, const std::string& line, std::string* call_set);
std::string serve(const std::string& db_dir, uint16_t port, const std::atomic<bool>* stop, bool* opened);

// The station keys for CALL at DB_DIR/CALL.id: read if there, made if not
// (*made). False with *err when they can't be read or made, or are another
// call's. (pna_core.)
bool station_keys(const std::string& db_dir, const std::string& call, int64_t now, station::Identity& id, bool* made,
                  std::string* err);

}  // namespace first_start
}  // namespace pna
