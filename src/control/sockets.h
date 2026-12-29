#pragma once
// Det som skiljer nätverk på Windows från andra system, och öppning av en port.
#include "control/control_server.h"
#include <cstdint>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
using Socket = SOCKET;
static const Socket NONE = INVALID_SOCKET;
inline void close_socket(Socket s) { closesocket(s); }
inline bool would_block() { return WSAGetLastError() == WSAEWOULDBLOCK; }
inline bool in_use() { const int e = WSAGetLastError(); return e == WSAEADDRINUSE || e == WSAEACCES; }
inline void non_blocking(Socket s) { u_long on = 1; ioctlsocket(s, FIONBIO, &on); }
static const int SEND_FLAGS = 0;
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netdb.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using Socket = int;
static const Socket NONE = -1;
inline void close_socket(Socket s) { ::close(s); }
inline bool would_block() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
inline bool in_use() { return errno == EADDRINUSE; }
inline void non_blocking(Socket s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK); }
#if defined(MSG_NOSIGNAL)
static const int SEND_FLAGS = MSG_NOSIGNAL;
#else
static const int SEND_FLAGS = 0;
#endif
#endif

namespace control {

#if defined(_WIN32)
inline void init_sockets() {
    static const int started = [] { WSADATA d; return WSAStartup(MAKEWORD(2, 2), &d); }();
    (void)started;
}
#else
inline void init_sockets() {}
#endif

inline Socket open_listener(Access access, int port) {
#if defined(__APPLE__)
    // macOS låter två program ha samma port, om det ena lyssnar på alla adresser och det andra bara på den egna datorn.
    // QLab använder samma port som nedräkningen: svarar någon redan där ska porten räknas som upptagen.
    if (const Socket probe = ::socket(AF_INET, SOCK_STREAM, 0); probe != NONE) {
        sockaddr_in there{};
        there.sin_family = AF_INET;
        there.sin_port = htons(uint16_t(port));
        there.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        const bool answered = ::connect(probe, reinterpret_cast<sockaddr*>(&there), sizeof there) == 0;
        close_socket(probe);
        if (answered) { errno = EADDRINUSE; return NONE; }
    }
#endif
    const Socket s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s == NONE) return NONE;
    const int on = 1;
#if defined(_WIN32)
    // Windows låter annars två program dela porten, och då är det slumpen som avgör vem som får kommandona.
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof on);
#else
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(uint16_t(port));
    a.sin_addr.s_addr = htonl(access == Access::Network ? INADDR_ANY : INADDR_LOOPBACK);
    if (::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(s, 8) != 0) {
        const bool used = in_use();
        close_socket(s);
#if defined(_WIN32)
        WSASetLastError(used ? WSAEADDRINUSE : 0);
#else
        errno = used ? EADDRINUSE : 0;
#endif
        return NONE;
    }
    non_blocking(s);
    return s;
}

}
