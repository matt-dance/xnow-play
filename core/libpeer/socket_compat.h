// Winsock/BSD differences for libpeer's sockets. Socket handles fit in an int on Windows.
#pragma once
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#define socket_close(fd) closesocket((SOCKET)(fd))
#define SOCKOPT(p) ((const char*)(p))
#define socket_error() WSAGetLastError()
#else
#include <errno.h>
#include <sys/select.h>
#include <unistd.h>
#define socket_close(fd) close(fd)
#define SOCKOPT(p) (p)
#define socket_error() errno
#endif
