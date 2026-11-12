#pragma once
#include "logger.hpp"
#include "router.hpp"
#include "static_file.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace http {

enum class Backend {
    Poll,   // portable poll(2) loop; rebuilds the interest set every iteration
    Epoll,  // Linux edge-triggered epoll(7); interest set registered once per connection
};

#ifdef __linux__
inline constexpr Backend kDefaultBackend = Backend::Epoll;
#else
inline constexpr Backend kDefaultBackend = Backend::Poll;
#endif

struct ServerOptions {
    Backend backend = kDefaultBackend;
    unsigned threads = 1;  // independent event loops, each owning its connections
};

// One HTTP connection's state. All buffering, parsing and response generation
// is shared by both backends; only readiness notification differs.
struct Connection {
    int fd = -1;
    std::uint32_t generation = 0;  // epoll: detects events for a closed, reused fd
    std::string inBuffer;
    std::string outBuffer;
    bool closeAfterWrite = false;
    bool readClosed = false;
};

class Server {
public:
    Server(int port, std::string staticRoot, bool quiet = false, bool loopbackOnly = false,
           ServerOptions options = {});
    void run();

    // Shared request path used by every event loop.
    // Reads until EAGAIN/EOF, parses complete requests, queues responses.
    // Returns false if the connection failed and must be closed.
    bool ingest(Connection& connection) const;
    // Writes queued output until EAGAIN. Returns false on a send error.
    static bool flush(Connection& connection);
    // A connection is finished once it must close and has no output pending.
    static bool finished(const Connection& connection) {
        return connection.closeAfterWrite && connection.outBuffer.empty();
    }
    // Binds and listens on the configured port. Port 0 picks a free port once;
    // later listeners (SO_REUSEPORT) reuse it.
    int createListenSocket(bool reusePort);

private:
    [[nodiscard]] HttpResponse handleRequest(const HttpRequest& request) const;

    int port_;
    bool quiet_ = false;
    bool loopbackOnly_ = false;
    ServerOptions options_;

    Router router_;
    StaticFileServer staticFiles_;
    mutable Logger logger_;
};

}
