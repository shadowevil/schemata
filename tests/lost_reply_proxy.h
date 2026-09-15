#pragma once

// A TCP relay between a client and a MySQL-family server that can lose one
// reply on purpose.
//
// A COMMIT whose reply never arrives is the failure a client cannot settle by
// asking: the server ran it, and the connection that could have said so is
// gone. Killing the connection from elsewhere cannot be made to land between
// the commit and its reply, so the test stands in the middle of the
// conversation instead and drops the reply itself. Nothing relayed is parsed
// -- the connection is usually TLS -- so it acts on whole requests: once armed,
// the next request the client sends goes through, and the reply to it does
// not.
//
// One client per relay, which is all a test needs and keeps shutdown simple.

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <netdb.h>
#  include <netinet/in.h>
#  include <sys/socket.h>
#  include <unistd.h>
#endif

#include <atomic>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

namespace sch_test {

class LostReplyProxy {
public:
    /// Listen on a loopback port of its own and relay to `host:port`.
    LostReplyProxy(const std::string& host, std::uint16_t port) {
        start_sockets();

        addrinfo hints{};
        hints.ai_family   = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        // The client reaches the relay over IPv4 loopback, so the server is
        // reached the same way when it is local.
        const std::string upstream_host = host == "localhost" ? "127.0.0.1" : host;
        addrinfo*         found         = nullptr;
        if (::getaddrinfo(upstream_host.c_str(), std::to_string(port).c_str(), &hints, &found) !=
                0 ||
            found == nullptr) {
            throw std::runtime_error("lost-reply proxy: cannot resolve " + host);
        }
        upstream_address_ = *static_cast<sockaddr_in*>(static_cast<void*>(found->ai_addr));
        ::freeaddrinfo(found);

        listener_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in local{};
        local.sin_family      = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        local.sin_port        = 0;
        if (listener_ == invalid_socket ||
            ::bind(listener_, as_address(&local), sizeof(local)) != 0 ||
            ::listen(listener_, 1) != 0) {
            close_socket(listener_);
            throw std::runtime_error("lost-reply proxy: cannot listen on loopback");
        }
        address_length length = sizeof(local);
        ::getsockname(listener_, as_address(&local), &length);
        port_ = ntohs(local.sin_port);

        acceptor_ = std::thread([this] { serve(); });
    }

    LostReplyProxy(const LostReplyProxy&)            = delete;
    LostReplyProxy& operator=(const LostReplyProxy&) = delete;

    ~LostReplyProxy() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            shut(client_);
            shut(upstream_);
        }
        if (!accepted_) {
            // Nobody connected, so the acceptor is still waiting: give it
            // someone to accept, and it sees it is stopping.
            socket_t poke = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            sockaddr_in local{};
            local.sin_family      = AF_INET;
            local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            local.sin_port        = htons(port_);
            (void)::connect(poke, as_address(&local), sizeof(local));
            close_socket(poke);
        }
        if (acceptor_.joinable()) {
            acceptor_.join();
        }
        close_socket(listener_);
        close_socket(client_);
        close_socket(upstream_);
    }

    [[nodiscard]] std::uint16_t port() const noexcept { return port_; }

    /// Let the next request through, lose the reply to it, and hang up.
    void lose_next_reply() noexcept { armed_ = true; }

    /// Whether a reply has been lost.
    [[nodiscard]] bool fired() const noexcept { return fired_; }

private:
#ifdef _WIN32
    using socket_t       = SOCKET;
    using address_length = int;
    static constexpr socket_t invalid_socket = INVALID_SOCKET;
#else
    using socket_t       = int;
    using address_length = socklen_t;
    static constexpr socket_t invalid_socket = -1;
#endif

    static void start_sockets() {
#ifdef _WIN32
        static std::once_flag once;
        std::call_once(once, [] {
            WSADATA data;
            (void)WSAStartup(MAKEWORD(2, 2), &data);
        });
#endif
    }

    static sockaddr* as_address(sockaddr_in* address) noexcept {
        return static_cast<sockaddr*>(static_cast<void*>(address));
    }

    static void shut(socket_t socket) noexcept {
        if (socket == invalid_socket) {
            return;
        }
#ifdef _WIN32
        (void)::shutdown(socket, SD_BOTH);
#else
        (void)::shutdown(socket, SHUT_RDWR);
#endif
    }

    static void close_socket(socket_t& socket) noexcept {
        if (socket == invalid_socket) {
            return;
        }
#ifdef _WIN32
        (void)::closesocket(socket);
#else
        (void)::close(socket);
#endif
        socket = invalid_socket;
    }

    static long receive(socket_t socket, char* buffer, int size) noexcept {
#ifdef _WIN32
        return ::recv(socket, buffer, size, 0);
#else
        return static_cast<long>(::recv(socket, buffer, static_cast<std::size_t>(size), 0));
#endif
    }

    static bool send_all(socket_t socket, const char* data, long size) noexcept {
        // Not SIGPIPE: a peer that has gone would otherwise end the whole test
        // run rather than this relay.
#if defined(MSG_NOSIGNAL)
        constexpr int flags = MSG_NOSIGNAL;
#else
        constexpr int flags = 0;
#endif
        while (size > 0) {
#ifdef _WIN32
            const long sent = ::send(socket, data, static_cast<int>(size), flags);
#else
            const long sent =
                static_cast<long>(::send(socket, data, static_cast<std::size_t>(size), flags));
#endif
            if (sent <= 0) {
                return false;
            }
            data += sent;
            size -= sent;
        }
        return true;
    }

    void serve() {
        socket_t client = ::accept(listener_, nullptr, nullptr);
        accepted_       = true;
        socket_t upstream = invalid_socket;
        if (client != invalid_socket) {
            upstream = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
#if defined(SO_NOSIGPIPE)
            const int on = 1;
            (void)::setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
            (void)::setsockopt(upstream, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
            if (upstream != invalid_socket &&
                ::connect(upstream, as_address(&upstream_address_), sizeof(upstream_address_)) !=
                    0) {
                close_socket(upstream);
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            client_   = client;
            upstream_ = upstream;
            if (stopping_ || client_ == invalid_socket || upstream_ == invalid_socket) {
                shut(client_);
                shut(upstream_);
                return;
            }
        }

        std::thread replies([this] { relay_replies(); });
        relay_requests();
        replies.join();
    }

    void relay_requests() {
        char buffer[16384];
        for (;;) {
            const long received = receive(client_, buffer, sizeof(buffer));
            if (received <= 0) {
                break;
            }
            // Marked before the request goes, so its reply is the first thing
            // the other direction sees afterwards. Everything before it has
            // already been relayed: the client does not send a request until
            // it has read the reply to the last one.
            if (armed_.exchange(false)) {
                losing_ = true;
            }
            if (!send_all(upstream_, buffer, received)) {
                break;
            }
        }
        std::lock_guard<std::mutex> lock(mutex_);
        shut(upstream_);
    }

    void relay_replies() {
        char buffer[16384];
        for (;;) {
            const long received = receive(upstream_, buffer, sizeof(buffer));
            if (received <= 0) {
                break;
            }
            if (losing_) {
                // The server has answered, so whatever the request was has
                // run. The client never hears it: the connection simply ends.
                fired_ = true;
                break;
            }
            if (!send_all(client_, buffer, received)) {
                break;
            }
        }
        std::lock_guard<std::mutex> lock(mutex_);
        shut(client_);
        shut(upstream_);
    }

    std::uint16_t     port_ = 0;
    sockaddr_in       upstream_address_{};
    socket_t          listener_ = invalid_socket;
    socket_t          client_   = invalid_socket;
    socket_t          upstream_ = invalid_socket;
    std::thread       acceptor_;
    std::mutex        mutex_;
    bool              stopping_ = false;
    std::atomic<bool> accepted_{false};
    std::atomic<bool> armed_{false};
    std::atomic<bool> losing_{false};
    std::atomic<bool> fired_{false};
};

} // namespace sch_test
