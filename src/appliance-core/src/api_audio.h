// The sound card of each radio and its capture and playback levels (greybeard-ale issues #122
// and #123; docs/api.md, "Audio"): audio_status and audio_set, from the kiosk's RADIO screen to
// the station controller's local socket. The controller reads the live system (the cards, the
// radio table, the mixer) and keeps the levels it sets; the core passes the read and the one set
// on and holds nothing of its own. It sets the card's mixer only: the controller refuses a set
// while the radio is keyed.
#pragma once

#include <map>
#include <optional>
#include <string>

namespace pna {
class AleHost;

// The reply for audio_status or audio_set, or nullopt when `cmd` is neither.
std::optional<std::string> handle_audio(AleHost& core, const std::string& cmd, std::map<std::string, std::string>& req);

// audio_status or audio_set.
bool is_audio_call(const std::string& cmd);

// Training refuses audio_set: the card is the real station's.
constexpr const char* kAudioTraining = "training: the station's audio levels are not changed in practice";

constexpr int kAudioReadMs = 8000;  // the controller reads a radio head's card over ssh
constexpr int kAudioSetMs = 15000;  // a set on a radio head reads the card back over ssh
}  // namespace pna
