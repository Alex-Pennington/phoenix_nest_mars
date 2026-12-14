// The ALE side's local API on its own: the calls a terminal with no message
// core answers (settings, the controller's keying, steps, audio levels and
// ALE calls), over the same one-object-per-line form as the core's API
// (line_server.h, docs/api.md). The messaging core's ApiServer answers these
// same calls through the same handlers.
#pragma once

#include <cstdint>
#include <string>

#include "ale_host.h"
#include "line_server.h"

namespace pna {

class AleApi {
public:
    AleApi(AleHost& host, uint16_t port);
    bool start() { return server_.start(); }
    void stop() { server_.stop(); }
    uint16_t port() const { return server_.port(); }

    // The reply line (no newline) for one request line. Every reply ends
    // with "store_mode":"real" (there is no training store without a core),
    // and a request with expect_store=training is refused (store_mode.h).
    static std::string handle(AleHost& host, const std::string& line);

private:
    static std::string dispatch(AleHost& host, const std::string& line);

public:
private:
    LineServer server_;
};

}  // namespace pna
