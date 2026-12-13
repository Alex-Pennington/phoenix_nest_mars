// See store_mode.h.
#include "store_mode.h"

#include "json.h"

namespace pna {

std::string with_store_mode(const std::string& reply, const char* mode) {
    if (reply.size() < 2 || reply[0] != '{' || reply.back() != '}') return reply;
    std::string f = std::string("\"store_mode\":\"") + mode + "\"";
    return reply == "{}" ? "{" + f + "}" : reply.substr(0, reply.size() - 1) + "," + f + "}";
}

std::string store_mismatch_reply(const std::string& expected, const char* mode) {
    JsonWriter w;
    w.begin_object()
        .field("ok", false)
        .field("error", std::string("training is ") + (std::string(mode) == "training" ? "on" : "off") +
                            " now, so this was answered from the " + mode +
                            " store: nothing was done. Look again and send it once more.")
        .field("store_mismatch", true)
        .field("expected", expected)
        .end_object();
    return with_store_mode(w.str(), mode);
}

}  // namespace pna
