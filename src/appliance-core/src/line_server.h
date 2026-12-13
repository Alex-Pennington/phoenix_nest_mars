// The local API's transport: one JSON object per line over TCP on
// 127.0.0.1, each line answered with one line by a handler the host gives.
// The messaging core's ApiServer (api_server.h) and the ALE side's own
// (ale_api.h) both run on it. See docs/api.md.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace pna {

class LineServer {
public:
    // Takes one request line (no newline) and returns the reply line (no newline).
    using Handler = std::function<std::string(const std::string& line)>;
    LineServer(Handler handler, uint16_t port);
    ~LineServer();
    bool start();  // false if the port could not be opened
    void stop();
    uint16_t port() const { return port_; }

private:
    void accept_loop();
    void client_loop(int fd);

    Handler handler_;
    uint16_t port_;
    int listen_fd_ = -1;
    std::atomic<bool> running_{false};
    std::thread accept_;
    std::mutex clients_mu_;
    std::vector<std::thread> clients_;
};

}  // namespace pna
