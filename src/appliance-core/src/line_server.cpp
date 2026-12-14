// See line_server.h.
#include "line_server.h"

#include "gale_key.h"
#include "json.h"
#include "net.h"

#include <sys/socket.h>

namespace pna {

namespace {
std::string error_reply(const std::string& why) {
    JsonWriter w;
    w.begin_object().field("ok", false).field("error", why).end_object();
    return w.str();
}
}  // namespace

LineServer::LineServer(Handler handler, uint16_t port) : handler_(std::move(handler)), port_(port) {}

LineServer::~LineServer() { stop(); }

bool LineServer::start() {
    listen_fd_ = tcp_listen_local(port_);
    if (listen_fd_ < 0) return false;
    running_ = true;
    accept_ = std::thread([this] { accept_loop(); });
    return true;
}

void LineServer::stop() {
    if (!running_.exchange(false)) return;
    if (accept_.joinable()) accept_.join();
    close_fd(listen_fd_);
    std::lock_guard<std::mutex> g(clients_mu_);
    for (auto& t : clients_)
        if (t.joinable()) t.join();
    clients_.clear();
}

void LineServer::accept_loop() {
    while (running_) {
        if (wait_readable(listen_fd_, 200) != 1) continue;
        int fd = accept(listen_fd_, nullptr, nullptr);
        if (fd < 0) continue;
        std::lock_guard<std::mutex> g(clients_mu_);
        clients_.emplace_back([this, fd] { client_loop(fd); });
    }
}

void LineServer::client_loop(int fd) {
    KeyConnection conn;  // y dialogs opened here are dropped when it closes (gale_key.h)
    std::string buf;
    while (running_) {
        int r = wait_readable(fd, 200);
        if (r < 0) break;
        if (r == 0) continue;
        if (read_some(fd, buf) <= 0) break;
        if (buf.size() > 65536) {
            send_all(fd, error_reply("request too long") + "\n");
            break;
        }
        size_t nl;
        bool ok = true;
        while ((nl = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            if (line.find_first_not_of(" \r\t") == std::string::npos) continue;
            if (!send_all(fd, handler_(line) + "\n")) {
                ok = false;
                break;
            }
        }
        if (!ok) break;
    }
    close_fd(fd);
}

}  // namespace pna
