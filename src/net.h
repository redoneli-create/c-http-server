#ifndef NET_H
#define NET_H

#include <stddef.h>

#ifdef _WIN32
#ifndef FD_SETSIZE
#define FD_SETSIZE 512
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET socket_t;
#define NET_INVALID_SOCKET INVALID_SOCKET
#define net_close closesocket
#define net_would_block() (WSAGetLastError() == WSAEWOULDBLOCK)
#define net_interrupted() (WSAGetLastError() == WSAEINTR)
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
typedef int socket_t;
#define NET_INVALID_SOCKET (-1)
#define net_close close
#define net_would_block() (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS)
#define net_interrupted() (errno == EINTR)
#endif

int net_init(void);
void net_cleanup(void);
int net_set_nonblocking(socket_t fd);
socket_t net_listen(int port);
socket_t net_accept(socket_t listen_fd, char *peer, size_t peer_cap);

#endif
