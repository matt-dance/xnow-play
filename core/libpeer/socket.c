#include <string.h>

#include "socket.h"
#include "utils.h"
#include "socket_compat.h"

int udp_socket_add_multicast_group(UdpSocket* udp_socket, Address* mcast_addr) {
  int ret = 0;
  struct ip_mreq imreq = {0};
  struct in_addr iaddr = {0};

  imreq.imr_interface.s_addr = INADDR_ANY;
  // IPV4 only
  imreq.imr_multiaddr.s_addr = mcast_addr->sin.sin_addr.s_addr;

  if ((ret = setsockopt(udp_socket->fd, IPPROTO_IP, IP_MULTICAST_IF, SOCKOPT(&iaddr), sizeof(struct in_addr))) < 0) {
    LOGE("Failed to set IP_MULTICAST_IF: %d", ret);
    return ret;
  }

  if ((ret = setsockopt(udp_socket->fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, SOCKOPT(&imreq), sizeof(struct ip_mreq))) < 0) {
    LOGE("Failed to set IP_ADD_MEMBERSHIP: %d", ret);
    return ret;
  }

  return 0;
}

int udp_socket_open(UdpSocket* udp_socket, int family, int port) {
  int ret;
  int reuse = 1;
  int receive_buffer = 2 * 1024 * 1024;
  int send_buffer = 512 * 1024;
  struct sockaddr* sa;
  socklen_t sock_len;

#ifdef _WIN32
  // Winsock counts calls, so this is safe next to libcurl's own startup. Never undone: sockets may outlive any one owner.
  static volatile LONG started;
  WSADATA winsock;
  if (InterlockedCompareExchange(&started, 1, 0) == 0 && WSAStartup(MAKEWORD(2, 2), &winsock) != 0) {
    started = 0;
    LOGE("WSAStartup failed");
    return -1;
  }
#endif

  udp_socket->bind_addr.family = family;
  switch (family) {
    case AF_INET6:
      udp_socket->fd = socket(AF_INET6, SOCK_DGRAM, 0);
      udp_socket->bind_addr.sin6.sin6_family = AF_INET6;
      udp_socket->bind_addr.sin6.sin6_port = htons(port);
      udp_socket->bind_addr.sin6.sin6_addr = in6addr_any;
      udp_socket->bind_addr.port = ntohs(udp_socket->bind_addr.sin6.sin6_port);
      sa = (struct sockaddr*)&udp_socket->bind_addr.sin6;
      sock_len = sizeof(struct sockaddr_in6);
      break;
    case AF_INET:
    default:
      udp_socket->fd = socket(AF_INET, SOCK_DGRAM, 0);
      udp_socket->bind_addr.sin.sin_family = AF_INET;
      udp_socket->bind_addr.sin.sin_port = htons(port);
      udp_socket->bind_addr.sin.sin_addr.s_addr = htonl(INADDR_ANY);
      sa = (struct sockaddr*)&udp_socket->bind_addr.sin;
      sock_len = sizeof(struct sockaddr_in);
      break;
  }

  if (udp_socket->fd < 0) {
    LOGE("Failed to create socket");
    return -1;
  }

#ifdef _WIN32
  {
    // Without this, one ICMP reply makes later receives fail with WSAECONNRESET.
    BOOL report = FALSE;
    DWORD unused = 0;
    WSAIoctl((SOCKET)udp_socket->fd, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &report, sizeof(report),
             NULL, 0, &unused, NULL, NULL);
  }
#endif

  do {
    if (setsockopt(udp_socket->fd, SOL_SOCKET, SO_RCVBUF,
                   SOCKOPT(&receive_buffer), sizeof(receive_buffer)) < 0) {
      LOGW("Failed to enlarge UDP receive buffer: %d", socket_error());
    } else {
      socklen_t option_size = sizeof(receive_buffer);
      if (getsockopt(udp_socket->fd, SOL_SOCKET, SO_RCVBUF,
                     (void*)&receive_buffer, &option_size) == 0) {
        LOGI("UDP receive buffer: %d bytes", receive_buffer);
      }
    }

    if (setsockopt(udp_socket->fd, SOL_SOCKET, SO_SNDBUF,
                   SOCKOPT(&send_buffer), sizeof(send_buffer)) < 0) {
      LOGW("Failed to enlarge UDP send buffer: %d", socket_error());
    }

    if ((ret = setsockopt(udp_socket->fd, SOL_SOCKET, SO_REUSEADDR, SOCKOPT(&reuse), sizeof(reuse))) < 0) {
      LOGW("reuse failed. ignore");
    }

    if ((ret = bind(udp_socket->fd, sa, sock_len)) < 0) {
      LOGE("Failed to bind socket: %d", ret);
      break;
    }

    if (getsockname(udp_socket->fd, sa, &sock_len) < 0) {
      LOGE("Get socket info failed");
      break;
    }
  } while (0);

  if (ret < 0) {
    udp_socket_close(udp_socket);
    return -1;
  }

  switch (udp_socket->bind_addr.family) {
    case AF_INET6:
      udp_socket->bind_addr.port = ntohs(udp_socket->bind_addr.sin6.sin6_port);
      break;
    case AF_INET:
    default:
      udp_socket->bind_addr.port = ntohs(udp_socket->bind_addr.sin.sin_port);
      break;
  }

  return 0;
}

int udp_socket_wait_wake(UdpSocket* udp_socket, int timeout_ms, void* wake_handle) {
  if (!udp_socket || udp_socket->fd < 0)
    return -1;
  if (timeout_ms < 0)
    timeout_ms = 0;
#ifdef _WIN32
  if (timeout_ms <= 0 && !wake_handle) {
    // Immediate poll: never sleeps, so avoid WSAEventSelect + waitable timer overhead per packet.
    fd_set readable;
    struct timeval tv = {0, 0};
    FD_ZERO(&readable);
    FD_SET((SOCKET)udp_socket->fd, &readable);
    const int ret = select(0, &readable, NULL, NULL, &tv);
    return ret > 0 ? 1 : ret;
  }
  // select() rounds short timeouts up to the 15.6 ms system tick, which would add that much input
  // lag whenever no packet is due. A high resolution timer keeps sub-millisecond waits accurate.
  static _Thread_local HANDLE timer;
  static _Thread_local WSAEVENT ready;
  if (!ready)
    ready = WSACreateEvent();
  if (!timer)
    timer = CreateWaitableTimerExW(NULL, NULL, 2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
  if (!ready || !timer) {
    fd_set readable;
    struct timeval tv = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
    FD_ZERO(&readable);
    FD_SET((SOCKET)udp_socket->fd, &readable);
    return select(0, &readable, NULL, NULL, &tv);
  }
  WSAResetEvent(ready);
  // Re-arming reports data that is already waiting, so no datagram can be missed.
  if (WSAEventSelect((SOCKET)udp_socket->fd, ready, FD_READ) != 0)
    return -1;
  LARGE_INTEGER due;
  due.QuadPart = -10000LL * (timeout_ms > 0 ? timeout_ms : 0);
  if (!SetWaitableTimerEx(timer, &due, 0, NULL, NULL, NULL, 0))
    return -1;
  HANDLE handles[3] = {ready, timer, (HANDLE)wake_handle};
  const DWORD count = wake_handle ? 3 : 2;
  const DWORD result = WaitForMultipleObjectsEx(count, handles, FALSE, 100, FALSE);
  if (result == WAIT_OBJECT_0)
    return 1;
  if (wake_handle && result == WAIT_OBJECT_0 + 2)
    return 2;
  return result == WAIT_FAILED ? -1 : 0;
#else
  fd_set readable;
  struct timeval tv = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
  FD_ZERO(&readable);
  FD_SET(udp_socket->fd, &readable);
  int max_fd = udp_socket->fd;
  int wake_fd = -1;
  if (wake_handle) {
    wake_fd = *(const int*)wake_handle;
    if (wake_fd >= 0) {
      FD_SET(wake_fd, &readable);
      if (wake_fd > max_fd)
        max_fd = wake_fd;
    }
  }
  const int ret = select(max_fd + 1, &readable, NULL, NULL, &tv);
  if (ret <= 0)
    return ret;
  if (FD_ISSET(udp_socket->fd, &readable))
    return 1;
  if (wake_fd >= 0 && FD_ISSET(wake_fd, &readable))
    return 2;
  return 0;
#endif
}

int udp_socket_wait(UdpSocket* udp_socket, int timeout_ms) {
  return udp_socket_wait_wake(udp_socket, timeout_ms, NULL);
}

void udp_socket_close(UdpSocket* udp_socket) {
  if (udp_socket->fd > 0) {
    socket_close(udp_socket->fd);
  }
}

int udp_socket_sendto(UdpSocket* udp_socket, Address* addr, const uint8_t* buf, int len) {
  struct sockaddr* sa;
  socklen_t sock_len;
  int ret = -1;

  if (udp_socket->fd < 0) {
    LOGE("sendto before socket init");
    return -1;
  }

  switch (addr->family) {
    case AF_INET6:
      addr->sin6.sin6_family = AF_INET6;
      sa = (struct sockaddr*)&addr->sin6;
      sock_len = sizeof(struct sockaddr_in6);
      break;
    case AF_INET:
    default:
      addr->sin.sin_family = AF_INET;
      sa = (struct sockaddr*)&addr->sin;
      sock_len = sizeof(struct sockaddr_in);
      break;
  }

  if ((ret = sendto(udp_socket->fd, (const char*)buf, len, 0, sa, sock_len)) < 0) {
    LOGE("Failed to sendto: %d", socket_error());
    return -1;
  }

  return ret;
}

int udp_socket_recvfrom(UdpSocket* udp_socket, Address* addr, uint8_t* buf, int len) {
  struct sockaddr_in6 sin6;
  struct sockaddr_in sin;
  struct sockaddr* sa;
  socklen_t sock_len;
  int ret;

  if (udp_socket->fd < 0) {
    LOGE("recvfrom before socket init");
    return -1;
  }

  switch (udp_socket->bind_addr.family) {
    case AF_INET6:
      sin6.sin6_family = AF_INET6;
      sa = (struct sockaddr*)&sin6;
      sock_len = sizeof(struct sockaddr_in6);
      break;
    case AF_INET:
    default:
      sin.sin_family = AF_INET;
      sa = (struct sockaddr*)&sin;
      sock_len = sizeof(struct sockaddr_in);
      break;
  }

  if ((ret = recvfrom(udp_socket->fd, (char*)buf, len, 0, sa, &sock_len)) < 0) {
#ifdef _WIN32
    // An ICMP "port unreachable" for an earlier send, an oversized datagram, or a spurious wake:
    // nothing to read, and not a socket failure.
    const int error = socket_error();
    if (error == WSAECONNRESET || error == WSAEMSGSIZE || error == WSAEWOULDBLOCK)
      return 0;
#endif
    LOGE("Failed to recvfrom: %d", socket_error());
    return -1;
  }

  if (addr) {
    switch (udp_socket->bind_addr.family) {
      case AF_INET6:
        addr->family = AF_INET6;
        addr->port = htons(sin6.sin6_port);
        memcpy(&addr->sin6, &sin6, sizeof(struct sockaddr_in6));
        break;
      case AF_INET:
      default:
        addr->family = AF_INET;
        addr->port = htons(sin.sin_port);
        memcpy(&addr->sin, &sin, sizeof(struct sockaddr_in));
        break;
    }
  }

  return ret;
}

int tcp_socket_open(TcpSocket* tcp_socket, int family) {
  tcp_socket->bind_addr.family = family;
  switch (family) {
    case AF_INET6:
      tcp_socket->fd = socket(AF_INET6, SOCK_STREAM, 0);
      break;
    case AF_INET:
    default:
      tcp_socket->fd = socket(AF_INET, SOCK_STREAM, 0);
      break;
  }

  if (tcp_socket->fd < 0) {
    LOGE("Failed to create socket");
    return -1;
  }
  return 0;
}

int tcp_socket_connect(TcpSocket* tcp_socket, Address* addr) {
  char addr_string[ADDRSTRLEN];
  int ret;
  struct sockaddr* sa;
  socklen_t sock_len;

  if (tcp_socket->fd < 0) {
    LOGE("Connect before socket init");
    return -1;
  }

  switch (addr->family) {
    case AF_INET6:
      addr->sin6.sin6_family = AF_INET6;
      sa = (struct sockaddr*)&addr->sin6;
      sock_len = sizeof(struct sockaddr_in6);
      break;
    case AF_INET:
    default:
      addr->sin.sin_family = AF_INET;
      sa = (struct sockaddr*)&addr->sin;
      sock_len = sizeof(struct sockaddr_in);
      break;
  }

  addr_to_string(addr, addr_string, sizeof(addr_string));
  LOGI("Connecting to server: %s:%d", addr_string, addr->port);
  if ((ret = connect(tcp_socket->fd, sa, sock_len)) < 0) {
    LOGE("Failed to connect to server");
    return -1;
  }

  LOGI("Server is connected");
  return 0;
}

void tcp_socket_close(TcpSocket* tcp_socket) {
  if (tcp_socket->fd > 0) {
    socket_close(tcp_socket->fd);
  }
}

int tcp_socket_send(TcpSocket* tcp_socket, const uint8_t* buf, int len) {
  int ret;

  if (tcp_socket->fd < 0) {
    LOGE("sendto before socket init");
    return -1;
  }

  ret = send(tcp_socket->fd, (const char*)buf, len, 0);
  if (ret < 0) {
    LOGE("Failed to send: %d", socket_error());
    return -1;
  }
  return ret;
}

int tcp_socket_recv(TcpSocket* tcp_socket, uint8_t* buf, int len) {
  int ret;

  if (tcp_socket->fd < 0) {
    LOGE("recvfrom before socket init");
    return -1;
  }

  ret = recv(tcp_socket->fd, (char*)buf, len, 0);
  if (ret < 0) {
    LOGE("Failed to recv: %d", socket_error());
    return -1;
  }
  return ret;
}
