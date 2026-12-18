/* Parts of the socket layer shared by Linux and Windows. */
#ifndef _WIN32
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifdef _WIN32
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif
#include <stdio.h>
#include <string.h>

#include "bt.h"

const unsigned char NL_AGENT_UUID[16] = {
    0x7d, 0x4e, 0x47, 0xa1, 0x5c, 0x2b, 0x4c, 0x1e, 0x9a, 0x6f, 0x0e, 0x4e, 0x4c, 0x00, 0x00, 0x01
};

int bt_parse_addr(const char *s, nl_addr *out)
{
    unsigned int v[6];
    int i;
    char tail;
    if (sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x%c", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &tail) != 6 &&
        sscanf(s, "%2x-%2x-%2x-%2x-%2x-%2x%c", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &tail) != 6)
        return -1;
    for (i = 0; i < 6; i++)
        out->b[i] = (unsigned char)v[i];
    return 0;
}

void bt_format_addr(const nl_addr *a, char out[18])
{
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", a->b[0], a->b[1], a->b[2], a->b[3], a->b[4], a->b[5]);
}

nl_socket tcp_connect(const char *host, int port, char *err, size_t errlen)
{
    struct addrinfo hints, *res = NULL, *ai;
    char ports[16];
    nl_socket s = NL_BAD_SOCKET;
    char why[256] = "no address";
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(ports, sizeof ports, "%d", port);
    if (getaddrinfo(host, ports, &hints, &res) != 0 || !res) {
        snprintf(err, errlen, "cannot resolve %s", host);
        return NL_BAD_SOCKET;
    }
    for (ai = res; ai; ai = ai->ai_next) {
        s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == NL_BAD_SOCKET)
            continue;
        if (connect(s, ai->ai_addr, (int)ai->ai_addrlen) == 0) {
            int one = 1;   /* small request/reply frames: no Nagle delay */
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
            break;
        }
        /* read the reason now: closing the socket clears it on Windows */
        snprintf(why, sizeof why, "%s", sock_error_text());
        sock_close(s);
        s = NL_BAD_SOCKET;
    }
    freeaddrinfo(res);
    if (s == NL_BAD_SOCKET)
        snprintf(err, errlen, "cannot connect to %s:%d (%s)", host, port, why);
    return s;
}

int sock_send_all(nl_socket s, const void *buf, size_t len)
{
    const char *p = (const char *)buf;
    while (len > 0) {
        int n = send(s, p, (int)(len > 65536 ? 65536 : len), 0);
        if (n <= 0) {
#ifndef _WIN32
            if (n < 0 && errno == EINTR)
                continue;
#endif
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int wait_readable(nl_socket s, int timeout_ms)
{
    fd_set rf;
    struct timeval tv;
    int r;
    if (timeout_ms < 0)
        return 1;
    for (;;) {
        FD_ZERO(&rf);
        FD_SET(s, &rf);
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        r = select((int)s + 1, &rf, NULL, NULL, &tv);
#ifndef _WIN32
        if (r < 0 && errno == EINTR)
            continue;
#endif
        return r;
    }
}

int sock_recv_some(nl_socket s, void *buf, size_t len, int timeout_ms)
{
    int r = wait_readable(s, timeout_ms);
    int n;
    if (r == 0)
        return -2;
    if (r < 0)
        return -1;
    for (;;) {
        n = recv(s, (char *)buf, (int)len, 0);
#ifndef _WIN32
        if (n < 0 && errno == EINTR)
            continue;
#endif
        return n > 0 ? n : -1;
    }
}

int sock_recv_all(nl_socket s, void *buf, size_t len, int timeout_ms)
{
    char *p = (char *)buf;
    while (len > 0) {
        int n = sock_recv_some(s, p, len, timeout_ms);
        if (n < 0)
            return n;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

void sock_close(nl_socket s)
{
    if (s == NL_BAD_SOCKET)
        return;
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}

const char *sock_error_text(void)
{
#ifdef _WIN32
    static char buf[256];
    int e = WSAGetLastError();
    buf[0] = 0;
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, (DWORD)e, 0, buf,
                   sizeof buf, NULL);
    {
        size_t n = strlen(buf);
        while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == '.'))
            buf[--n] = 0;
    }
    if (!buf[0])
        snprintf(buf, sizeof buf, "error %d", e);
    return buf;
#else
    return strerror(errno);
#endif
}

nl_socket tcp_listen_local(int port, char *err, size_t errlen)
{
    struct sockaddr_in a;
    int one = 1;
    nl_socket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == NL_BAD_SOCKET) {
        snprintf(err, errlen, "cannot create a socket (%s)", sock_error_text());
        return NL_BAD_SOCKET;
    }
#ifdef _WIN32
    /* Windows' SO_REUSEADDR would let a second session listen on the same port, and gdb would
       reach whichever one Windows picks: insist on having the port alone */
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&one, sizeof one);
#else
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
#endif
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)port);
    a.sin_addr.s_addr = htonl(0x7F000001);      /* localhost only: gdb runs on this computer */
    if (bind(s, (struct sockaddr *)&a, sizeof a) != 0 || listen(s, 1) != 0) {
        snprintf(err, errlen, "cannot listen on localhost:%d (%s)", port, sock_error_text());
        sock_close(s);
        return NL_BAD_SOCKET;
    }
    return s;
}

nl_socket tcp_accept(nl_socket listener, int timeout_ms)
{
    nl_socket s;
    int one = 1;
    if (wait_readable(listener, timeout_ms) <= 0)
        return NL_BAD_SOCKET;
    s = accept(listener, NULL, NULL);
    if (s != NL_BAD_SOCKET)
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
    return s;
}

int sock_wait2(nl_socket a, nl_socket b, int timeout_ms)
{
    fd_set rf;
    struct timeval tv;
    int r, out = 0;
    for (;;) {
        FD_ZERO(&rf);
        FD_SET(a, &rf);
        FD_SET(b, &rf);
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        r = select((int)(a > b ? a : b) + 1, &rf, NULL, NULL, timeout_ms < 0 ? NULL : &tv);
#ifndef _WIN32
        if (r < 0 && errno == EINTR)
            continue;
#endif
        break;
    }
    if (r < 0)
        return -1;
    if (FD_ISSET(a, &rf))
        out |= 1;
    if (FD_ISSET(b, &rf))
        out |= 2;
    return out;
}
