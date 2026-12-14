// GUIDE's Ask (help_ask) and the guide's built-in pages (guide_*) for a host
// with no message core: no forms, no message types, only the pages built in
// and the host's own copies (AleHost::guide_dir). The messaging core's
// api_guide.cpp adds its forms, types and steps, and answers help_ask here.
#pragma once

#include <map>
#include <optional>
#include <string>

namespace pna {

class AleHost;

std::optional<std::string> handle_help(AleHost& host, const std::string& cmd, std::map<std::string, std::string>& req,
                                       bool training = false);

}  // namespace pna
