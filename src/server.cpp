#include "server.hpp"
#include "http_parser.hpp"
#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdexcept>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <utility>
#ifdef __linux__
#include <sys/epoll.h>
#endif

namespace http {
namespace {

void setNonBlocking(int fd) {
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags == -1) throw std::runtime_error("fcntl(F_GETFL) failed");
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) == -1) throw std::runtime_error("fcntl(F_SETFL) failed");
}

void configureClient(int fd) {
    setNonBlocking(fd);
    int yes = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
}

// Accepts one pending connection. Returns -1 when none is pending (or another
// loop sharing the listener won the race).
int acceptPending(int listenFd) {
    while (true) {
        const int fd = accept(listenFd, nullptr, nullptr);
        if (fd != -1) return fd;
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNABORTED) return -1;
        throw std::runtime_error(std::string("accept failed: ") + std::strerror(errno));
    }
}

// ---------------------------------------------------------------------------
// poll(2) backend: the original loop. The pollfd array is rebuilt each pass, so
// every wakeup costs O(connections) in user space and in the kernel.
class PollLoop {
public:
    PollLoop(Server& server, int listenFd) : server_(server), listenFd_(listenFd) {}

    void run() {
        pollFds_.push_back({listenFd_, POLLIN, 0});
        while (true) {
            refreshPollEvents();
            const int ready = poll(pollFds_.data(), pollFds_.size(), -1);
            if (ready == -1) {
                if (errno == EINTR) continue;
                throw std::runtime_error("poll failed");
            }
            if (pollFds_[0].revents & POLLIN) acceptClients();
            for (std::size_t i = 1; i < pollFds_.size();) {
                const int fd = pollFds_[i].fd;
                const auto events = pollFds_[i].revents;
                if (events & (POLLERR | POLLNVAL)) {
                    closeClient(i);
                } else {
                    Connection& client = clients_[i - 1];
                    bool alive = true;
                    // POLLHUP may accompany unread request bytes. Drain input and
                    // flush the queued response before closing a half-closed peer.
                    if ((events & (POLLIN | POLLHUP)) && !client.readClosed && !client.closeAfterWrite)
                        alive = server_.ingest(client);
                    if (alive && (events & POLLOUT)) alive = Server::flush(client);
                    if (!alive || Server::finished(client)) closeClient(i);
                }
                // A close shifts the next client's slot into this position. Its
                // readiness belongs to its own fd and must be processed afresh.
                if (i < pollFds_.size() && pollFds_[i].fd == fd) ++i;
            }
        }
    }

private:
    void acceptClients() {
        while (true) {
            const int fd = acceptPending(listenFd_);
            if (fd == -1) return;
            configureClient(fd);
            Connection client;
            client.fd = fd;
            clients_.push_back(std::move(client));
            pollFds_.push_back({fd, POLLIN, 0});
        }
    }

    void closeClient(std::size_t index) {
        if (index == 0 || index >= pollFds_.size()) return;
        close(clients_[index - 1].fd);
        clients_.erase(clients_.begin() + static_cast<std::ptrdiff_t>(index - 1));
        pollFds_.erase(pollFds_.begin() + static_cast<std::ptrdiff_t>(index));
    }

    void refreshPollEvents() {
        pollFds_[0].events = POLLIN;
        pollFds_[0].revents = 0;
        for (std::size_t i = 1; i < pollFds_.size(); ++i) {
            const Connection& client = clients_[i - 1];
            pollFds_[i].events = client.readClosed || client.closeAfterWrite ? 0 : POLLIN;
            if (!client.outBuffer.empty()) pollFds_[i].events |= POLLOUT;
            pollFds_[i].revents = 0;
        }
    }

    Server& server_;
    int listenFd_;
    std::vector<pollfd> pollFds_;
    std::vector<Connection> clients_;
};

#ifdef __linux__
// ---------------------------------------------------------------------------
// epoll(7) backend. Each connection is registered once for
// EPOLLIN | EPOLLOUT | EPOLLRDHUP in edge-triggered mode, so the steady state
// makes no epoll_ctl calls and a wakeup costs O(ready connections). Edge
// triggering requires draining reads and writes to EAGAIN, which ingest() and
// flush() already do, and attempting a write as soon as output is queued
// (the writable edge may already have been consumed).
class EpollLoop {
public:
    EpollLoop(Server& server, int listenFd) : server_(server), listenFd_(listenFd) {
        epollFd_ = epoll_create1(EPOLL_CLOEXEC);
        if (epollFd_ == -1) throw std::runtime_error("epoll_create1 failed");
        epoll_event listen{};
        listen.events = EPOLLIN;  // level-triggered: an unhandled backlog is re-reported
        listen.data.u64 = kListenToken;
        if (epoll_ctl(epollFd_, EPOLL_CTL_ADD, listenFd_, &listen) == -1)
            throw std::runtime_error("epoll_ctl(listen) failed");
    }
    ~EpollLoop() { if (epollFd_ != -1) close(epollFd_); }
    EpollLoop(const EpollLoop&) = delete;
    EpollLoop& operator=(const EpollLoop&) = delete;

    void run() {
        std::vector<epoll_event> events(256);
        while (true) {
            const int ready = epoll_wait(epollFd_, events.data(), static_cast<int>(events.size()), -1);
            if (ready == -1) {
                if (errno == EINTR) continue;
                throw std::runtime_error("epoll_wait failed");
            }
            for (int i = 0; i < ready; ++i) {
                if (events[i].data.u64 == kListenToken) acceptClients();
                else handle(events[i]);
            }
        }
    }

private:
    static constexpr std::uint64_t kListenToken = ~0ull;

    void acceptClients() {
        while (true) {
            const int fd = acceptPending(listenFd_);
            if (fd == -1) return;
            configureClient(fd);
            if (static_cast<std::size_t>(fd) >= clients_.size()) clients_.resize(static_cast<std::size_t>(fd) * 2 + 16);
            Connection& client = clients_[static_cast<std::size_t>(fd)];
            const auto generation = client.generation + 1;
            client = Connection{};
            client.fd = fd;
            client.generation = generation;
            epoll_event event{};
            event.events = EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET;
            event.data.u64 = (static_cast<std::uint64_t>(generation) << 32) | static_cast<std::uint32_t>(fd);
            if (epoll_ctl(epollFd_, EPOLL_CTL_ADD, fd, &event) == -1) {
                close(fd);
                client.fd = -1;
            }
        }
    }

    void handle(const epoll_event& event) {
        const auto fd = static_cast<std::size_t>(event.data.u64 & 0xFFFFFFFFu);
        const auto generation = static_cast<std::uint32_t>(event.data.u64 >> 32);
        if (fd >= clients_.size()) return;
        Connection& client = clients_[fd];
        // Closed earlier in this batch, possibly with the fd already reused.
        if (client.fd == -1 || client.generation != generation) return;
        if (event.events & EPOLLERR) { closeClient(client); return; }
        bool alive = true;
        if ((event.events & (EPOLLIN | EPOLLRDHUP | EPOLLHUP)) && !client.readClosed && !client.closeAfterWrite)
            alive = server_.ingest(client);
        // Flush on EPOLLOUT and whenever ingest() just queued a response.
        if (alive && !client.outBuffer.empty()) alive = Server::flush(client);
        if (!alive || Server::finished(client)) closeClient(client);
    }

    void closeClient(Connection& client) {
        close(client.fd);  // close() also removes the fd from the epoll set
        client.fd = -1;
        std::string().swap(client.inBuffer);
        std::string().swap(client.outBuffer);
    }

    Server& server_;
    int listenFd_;
    int epollFd_ = -1;
    std::vector<Connection> clients_;  // indexed by fd
};
#endif

}  // namespace

Server::Server(int port, std::string staticRoot, bool quiet, bool loopbackOnly, ServerOptions options)
    : port_(port), quiet_(quiet), loopbackOnly_(loopbackOnly), options_(options),
      staticFiles_(std::move(staticRoot)) {
    if (options_.threads == 0) throw std::invalid_argument("at least one event loop is required");
#ifndef __linux__
    if (options_.backend == Backend::Epoll) throw std::invalid_argument("the epoll backend requires Linux");
#endif
    router_.get("/health", [](const HttpRequest&) { return HttpResponse(200).contentType("application/json").body("{\"status\":\"ok\"}\n"); });
    router_.post("/echo", [](const HttpRequest& request) { return HttpResponse(200).contentType("text/plain").body(request.body); });
}

void Server::run() {
    // epoll: one SO_REUSEPORT listener per loop, so the kernel spreads new
    // connections across loops without a shared accept queue.
    // poll: loops share one listener; a nonblocking accept tolerates the race.
    const bool perLoopListener = options_.backend == Backend::Epoll && options_.threads > 1;
    std::vector<int> listeners;
    listeners.push_back(createListenSocket(perLoopListener));
    for (unsigned i = 1; i < options_.threads; ++i)
        listeners.push_back(perLoopListener ? createListenSocket(true) : listeners.front());

    if (!quiet_) {
        logger_.info("listening on port " + std::to_string(port_) + " (" +
                     (options_.backend == Backend::Epoll ? "epoll" : "poll") + ", " +
                     std::to_string(options_.threads) + (options_.threads == 1 ? " loop)" : " loops)"));
    }

    const auto runLoop = [this](int listenFd) {
#ifdef __linux__
        if (options_.backend == Backend::Epoll) { EpollLoop(*this, listenFd).run(); return; }
#endif
        PollLoop(*this, listenFd).run();
    };

    std::vector<std::thread> workers;
    for (unsigned i = 1; i < options_.threads; ++i) {
        workers.emplace_back([&, fd = listeners[i]] {
            try {
                runLoop(fd);
            } catch (const std::exception& error) {
                std::fprintf(stderr, "server error: %s\n", error.what());
                std::_Exit(1);
            }
        });
    }
    runLoop(listeners.front());  // never returns normally; exceptions propagate to main
    for (auto& worker : workers) worker.join();
}

int Server::createListenSocket(bool reusePort) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == -1) throw std::runtime_error("socket failed");
    int yes = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes)) == -1) { close(fd); throw std::runtime_error("setsockopt failed"); }
#ifdef SO_REUSEPORT
    if (reusePort && setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &yes, sizeof(yes)) == -1) {
        close(fd);
        throw std::runtime_error("setsockopt(SO_REUSEPORT) failed");
    }
#else
    if (reusePort) { close(fd); throw std::runtime_error("SO_REUSEPORT is unavailable"); }
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(loopbackOnly_ ? INADDR_LOOPBACK : INADDR_ANY);
    addr.sin_port = htons(static_cast<std::uint16_t>(port_));
    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == -1) { close(fd); throw std::runtime_error("bind failed"); }
    if (listen(fd, SOMAXCONN) == -1) { close(fd); throw std::runtime_error("listen failed"); }
    if (port_ == 0) {
        socklen_t length = sizeof(addr);
        if (getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &length) == 0) port_ = ntohs(addr.sin_port);
    }
    setNonBlocking(fd);
    return fd;
}

bool Server::ingest(Connection& client) const {
    char buffer[8192];
    while (true) {
        const ssize_t n = recv(client.fd, buffer, sizeof(buffer), 0);
        if (n > 0) client.inBuffer.append(buffer, static_cast<std::size_t>(n));
        else if (n == 0) { client.readClosed = true; break; }
        else {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            return false;
        }
    }
    while (true) {
        const auto start = std::chrono::steady_clock::now();
        ParseResult result = HttpParser::parse(client.inBuffer);
        if (result.status == ParseStatus::Incomplete) break;
        if (result.status == ParseStatus::BadRequest) {
            HttpResponse bad(400);
            bad.contentType("text/plain").body("400 Bad Request\n").header("Connection", "close");
            client.outBuffer += bad.serialise();
            client.closeAfterWrite = true;
            client.inBuffer.clear();
            break;
        }
        HttpRequest request = std::move(*result.request);
        client.inBuffer.erase(0, result.consumed);
        HttpResponse response = handleRequest(request);
        if (request.keepAlive()) response.header("Connection", "keep-alive");
        else { response.header("Connection", "close"); client.closeAfterWrite = true; }
        std::string serialised = response.serialise();
        const auto end = std::chrono::steady_clock::now();
        const auto latency = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
        if (!quiet_) logger_.request(request.method, request.path, response.statusCode(), serialised.size(), latency);
        client.outBuffer += serialised;
        if (client.closeAfterWrite) break;
    }
    if (client.readClosed) client.closeAfterWrite = true;
    return true;
}

bool Server::flush(Connection& client) {
    while (!client.outBuffer.empty()) {
#ifdef MSG_NOSIGNAL
        constexpr int flags = MSG_NOSIGNAL;
#else
        constexpr int flags = 0;
#endif
        const ssize_t n = send(client.fd, client.outBuffer.data(), client.outBuffer.size(), flags);
        if (n > 0) client.outBuffer.erase(0, static_cast<std::size_t>(n));
        else if (n == -1 && errno == EINTR) continue;
        else if (n == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        else return false;
    }
    return true;
}

HttpResponse Server::handleRequest(const HttpRequest& request) const {
    if (request.method == "GET" && (request.path == "/" || request.path.rfind("/static", 0) == 0)) return staticFiles_.serve(request.path);
    if (request.method != "GET" && request.method != "POST") return HttpResponse(405).contentType("text/plain").body("405 Method Not Allowed\n");
    return router_.route(request);
}

}
