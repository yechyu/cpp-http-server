#include "server.hpp"
#include <exception>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    int port = 8080;
    std::string staticRoot = "public";
    bool quiet = false;
    bool loopbackOnly = false;
    http::ServerOptions options;

    if (argc >= 2) {
        port = std::stoi(argv[1]);
    }

    if (argc >= 3) {
        staticRoot = argv[2];
    }

    for (int i = 3; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--quiet") {
            quiet = true;
        } else if (arg == "--loopback") {
            loopbackOnly = true;
        } else if (arg == "--backend" && i + 1 < argc) {
            const std::string value = argv[++i];
            if (value == "poll") options.backend = http::Backend::Poll;
            else if (value == "epoll") options.backend = http::Backend::Epoll;
            else { std::cerr << "unknown backend: " << value << " (use poll or epoll)\n"; return 1; }
        } else if (arg == "--threads" && i + 1 < argc) {
            const int value = std::stoi(argv[++i]);
            if (value < 1 || value > 256) { std::cerr << "--threads must be between 1 and 256\n"; return 1; }
            options.threads = static_cast<unsigned>(value);
        } else {
            std::cerr << "unknown argument: " << arg << '\n';
            return 1;
        }
    }

    try {
        http::Server server(port, staticRoot, quiet, loopbackOnly, options);
        server.run();
    } catch (const std::exception& ex) {
        std::cerr << "server error: " << ex.what() << '\n';
        return 1;
    }

    return 0;
}
