// Local API calls for the station book (ops.h): address book, nets, duty,
// station log and the monthly report. See docs/api.md.
#pragma once

#include <map>
#include <optional>
#include <string>

namespace pna {

class Core;

// The reply for an ops call, or nullopt when `cmd` isn't one.
std::optional<std::string> handle_ops(Core& core, const std::string& cmd, std::map<std::string, std::string>& req);

class GaleKey;

// The channel plan's calls beside the station controller's channel table of
// record (docs/api.md, "The channel table of record"; Network management):
// channels_list, channels_get_full, channel_put, channel_remove and
// channels_reload. `plan` is the core whose plan is answered (the practice
// station's in training); `controller` is the station controller to ask
// (the real station's in training; nullptr for none). nullopt when `cmd`
// isn't one of them.
std::optional<std::string> handle_channels(Core& plan, GaleKey* controller, const std::string& cmd,
                                           std::map<std::string, std::string>& req);

// Training's refusal of channels_reload: nothing is sent to the controller.
constexpr const char* kChannelsReloadTraining = "training: the station's channels are not reloaded in practice";

}  // namespace pna
