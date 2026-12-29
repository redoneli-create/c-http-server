#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#endif

#include "net.h"

#include <stdio.h>
#include <string.h>

int net_init(void) {
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        fprintf(stderr, "WSAStartup failed: %d\n", WSAGetLastError());
        return -1;
    }
#endif
    return 0;
}

void net_cleanup(void) {
#ifdef _WIN32
    WSACleanup();
#endif
}

int net_set_nonblocking(socket_t fd) {
#ifdef _WIN32
    u_long on = 1;
    return ioctlsocket(fd, FIONBIO, &on) == 0 ? 0 : -1;
#else
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0 ? 0 : -1;
#endif
}

socket_t net_listen(int port) {
    socket_t fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == NET_INVALID_SOCKET) {
        fprintf(stderr, "socket() failed\n");
        return NET_INVALID_SOCKET;
    }

    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((unsigned short)port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        fprintf(stderr, "bind() failed\n");
        net_close(fd);
        return NET_INVALID_SOCKET;
    }
    if (listen(fd, 128) != 0) {
        fprintf(stderr, "listen() failed\n");
        net_close(fd);
        return NET_INVALID_SOCKET;
    }
    if (net_set_nonblocking(fd) != 0) {
        fprintf(stderr, "set nonblocking failed\n");
        net_close(fd);
        return NET_INVALID_SOCKET;
    }
    return fd;
}

socket_t net_accept(socket_t listen_fd, char *peer, size_t peer_cap) {
    struct sockaddr_in addr;
#ifdef _WIN32
    int len = (int)sizeof(addr);
#else
    socklen_t len = sizeof(addr);
#endif
    socket_t fd = accept(listen_fd, (struct sockaddr *)&addr, &len);
    if (fd == NET_INVALID_SOCKET) return NET_INVALID_SOCKET;

    if (net_set_nonblocking(fd) != 0) {
        net_close(fd);
        return NET_INVALID_SOCKET;
    }
    if (peer && peer_cap) {
        const char *ip = inet_ntoa(addr.sin_addr);
        snprintf(peer, peer_cap, "%s", ip ? ip : "?");
    }
    return fd;
}
