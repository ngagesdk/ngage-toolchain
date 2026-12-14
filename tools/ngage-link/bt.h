/*
 * Bluetooth and socket layer of ngage-link: one implementation for Linux
 * (BlueZ kernel sockets, no libbluetooth) and one for Windows (Winsock
 * AF_BTH, Microsoft Bluetooth stack).  TCP is shared, for tests.
 */
#ifndef NGAGE_LINK_BT_H
#define NGAGE_LINK_BT_H

#include <stddef.h>

#ifdef _WIN32
#include <winsock2.h>
typedef SOCKET nl_socket;
#define NL_BAD_SOCKET INVALID_SOCKET
#else
typedef int nl_socket;
#define NL_BAD_SOCKET (-1)
#endif

/* Bluetooth address, b[0] is the most significant byte (as printed). */
typedef struct {
    unsigned char b[6];
} nl_addr;

typedef struct {
    nl_addr addr;
    char name[128];
    unsigned int cod;      /* class of device, 0 if unknown */
} nl_device;

enum nl_service {
    NL_SERVICE_AGENT,      /* the ngage-link agent's RFCOMM channel (SDP lookup) */
    NL_SERVICE_OPP         /* OBEX Object Push, used once to send the agent */
};

/* ngage-link service UUID 7d4e47a1-5c2b-4c1e-9a6f-0e4e4c000001, as in device/ngagelink/src/ngagelink.h */
extern const unsigned char NL_AGENT_UUID[16];

extern int nl_verbose;          /* set by -v */

int bt_init(char *err, size_t errlen);
int bt_parse_addr(const char *s, nl_addr *out);
void bt_format_addr(const nl_addr *a, char out[18]);

/* Inquiry (about 10 s), plus devices the system already knows (paired or
 * remembered) even when they do not answer the inquiry.  Returns the number of devices or -1 with err set. */
int bt_scan(nl_device *out, int max, char *err, size_t errlen);

/* Connects to a service of the phone.  On failure returns NL_BAD_SOCKET with err
 * set; *not_found is set to 1 if the phone answered but has no such service. */
nl_socket bt_connect(const nl_addr *a, enum nl_service svc, int *not_found, char *err, size_t errlen);

/* 1 paired, 0 not paired, -1 unknown */
int bt_is_paired(const nl_addr *a);

/* Starts pairing through the system (Windows dialog / bluetoothctl).  0 on success. */
int bt_pair(const nl_addr *a, const char *name, char *err, size_t errlen);

/* shared socket helpers (bt_common.c) */
nl_socket tcp_connect(const char *host, int port, char *err, size_t errlen);
int sock_send_all(nl_socket s, const void *buf, size_t len);
/* 0 ok, -1 error or closed, -2 timeout (timeout_ms < 0: wait forever) */
int sock_recv_all(nl_socket s, void *buf, size_t len, int timeout_ms);
/* reads what is available, at most len bytes; same results, >0 = bytes */
int sock_recv_some(nl_socket s, void *buf, size_t len, int timeout_ms);
void sock_close(nl_socket s);
/* gdb server side: listen on 127.0.0.1:port, accept one client (NL_BAD_SOCKET on timeout) */
nl_socket tcp_listen_local(int port, char *err, size_t errlen);
nl_socket tcp_accept(nl_socket listener, int timeout_ms);
/* waits until a and/or b are readable: bit 0 = a, bit 1 = b, 0 = timeout, -1 = error */
int sock_wait2(nl_socket a, nl_socket b, int timeout_ms);
const char *sock_error_text(void);

#endif
