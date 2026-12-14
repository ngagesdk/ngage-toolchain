/*
 * Linux Bluetooth layer: BlueZ kernel sockets only, so no libbluetooth or
 * D-Bus is needed to build or run ngage-link.  The few BlueZ structures and
 * constants used are declared here.
 */
#ifndef _WIN32
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "bt.h"

#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif
#define BTPROTO_L2CAP 0
#define BTPROTO_HCI 1
#define BTPROTO_RFCOMM 3
#define SOL_HCI 0
#define HCI_FILTER 2
#define HCI_CHANNEL_RAW 0
#define HCIINQUIRY _IOR('H', 240, int)
#define IREQ_CACHE_FLUSH 0x0001

typedef struct {
    uint8_t b[6];          /* least significant byte first */
} __attribute__((packed)) bdaddr_le;

struct sockaddr_rc {
    sa_family_t rc_family;
    bdaddr_le rc_bdaddr;
    uint8_t rc_channel;
};

struct sockaddr_l2 {
    sa_family_t l2_family;
    unsigned short l2_psm;
    bdaddr_le l2_bdaddr;
    unsigned short l2_cid;
    uint8_t l2_bdaddr_type;
};

struct sockaddr_hci {
    sa_family_t hci_family;
    unsigned short hci_dev;
    unsigned short hci_channel;
};

struct hci_filter {
    uint32_t type_mask;
    uint32_t event_mask[2];
    uint16_t opcode;
};

struct inquiry_info {
    bdaddr_le bdaddr;
    uint8_t pscan_rep_mode;
    uint8_t pscan_period_mode;
    uint8_t pscan_mode;
    uint8_t dev_class[3];
    uint16_t clock_offset;
} __attribute__((packed));

struct hci_inquiry_req {
    uint16_t dev_id;
    uint16_t flags;
    uint8_t lap[3];
    uint8_t length;
    uint8_t num_rsp;
};

static void to_le(const nl_addr *a, bdaddr_le *out)
{
    int i;
    for (i = 0; i < 6; i++)
        out->b[i] = a->b[5 - i];
}

static void from_le(const bdaddr_le *in, nl_addr *a)
{
    int i;
    for (i = 0; i < 6; i++)
        a->b[i] = in->b[5 - i];
}

int bt_init(char *err, size_t errlen)
{
    int s = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
    if (s < 0) {
        if (errno == EAFNOSUPPORT)
            snprintf(err, errlen, "this Linux kernel has no Bluetooth support (or it is blocked)");
        else
            snprintf(err, errlen, "Bluetooth not available: %s", strerror(errno));
        return -1;
    }
    close(s);
    return 0;
}

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* HCI Remote Name Request on adapter dev; returns 0 and the UTF-8 name */
static int remote_name(int dev, const struct inquiry_info *ii, char *name, size_t namelen)
{
    struct sockaddr_hci sa;
    struct hci_filter f;
    unsigned char cmd[14], buf[260];
    long long deadline;
    int s = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
    if (s < 0)
        return -1;
    memset(&sa, 0, sizeof sa);
    sa.hci_family = AF_BLUETOOTH;
    sa.hci_dev = (unsigned short)dev;
    sa.hci_channel = HCI_CHANNEL_RAW;
    if (bind(s, (struct sockaddr *)&sa, sizeof sa) < 0) {
        close(s);
        return -1;
    }
    memset(&f, 0, sizeof f);
    f.type_mask = 1u << 4;                     /* HCI_EVENT_PKT */
    f.event_mask[0] = (1u << 0x07) | (1u << 0x0F);  /* name complete, command status */
    setsockopt(s, SOL_HCI, HCI_FILTER, &f, sizeof f);
    cmd[0] = 0x01;                             /* HCI_COMMAND_PKT */
    cmd[1] = 0x19;                             /* Remote_Name_Request, OGF 1 OCF 0x19 */
    cmd[2] = 0x04;
    cmd[3] = 10;
    memcpy(cmd + 4, ii->bdaddr.b, 6);
    cmd[10] = ii->pscan_rep_mode;
    cmd[11] = 0;
    cmd[12] = (unsigned char)(ii->clock_offset & 0xFF);
    cmd[13] = (unsigned char)((ii->clock_offset >> 8) | 0x80);
    if (write(s, cmd, sizeof cmd) != (ssize_t)sizeof cmd) {
        close(s);
        return -1;
    }
    deadline = now_ms() + 8000;
    for (;;) {
        struct pollfd p;
        long long left = deadline - now_ms();
        ssize_t n;
        if (left <= 0)
            break;
        p.fd = s;
        p.events = POLLIN;
        if (poll(&p, 1, (int)left) <= 0)
            break;
        n = read(s, buf, sizeof buf);
        if (n < 3 || buf[0] != 0x04)
            continue;
        if (buf[1] == 0x0F && n >= 7 && buf[5] == 0x19 && buf[6] == 0x04 && buf[3] != 0)
            break;                             /* command failed */
        if (buf[1] == 0x07 && n >= 10 && memcmp(buf + 4, ii->bdaddr.b, 6) == 0) {
            size_t len;
            if (buf[3] != 0)
                break;
            len = strnlen((const char *)buf + 10, (size_t)n - 10);
            if (len >= namelen)
                len = namelen - 1;
            memcpy(name, buf + 10, len);
            name[len] = 0;
            close(s);
            return 0;
        }
    }
    close(s);
    return -1;
}

int bt_scan(nl_device *out, int max, char *err, size_t errlen)
{
    unsigned char buf[sizeof(struct hci_inquiry_req) + 32 * sizeof(struct inquiry_info)];
    struct hci_inquiry_req *req = (struct hci_inquiry_req *)buf;
    struct inquiry_info *info = (struct inquiry_info *)(buf + sizeof *req);
    int s, dev, i, n = 0, found_dev = -1, last_errno = ENODEV;
    s = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
    if (s < 0) {
        snprintf(err, errlen, "Bluetooth not available: %s", strerror(errno));
        return -1;
    }
    for (dev = 0; dev < 8; dev++) {
        memset(buf, 0, sizeof buf);
        req->dev_id = (uint16_t)dev;
        req->flags = IREQ_CACHE_FLUSH;
        req->lap[0] = 0x33;                    /* general inquiry access code 0x9E8B33 */
        req->lap[1] = 0x8b;
        req->lap[2] = 0x9e;
        req->length = 8;                       /* 8 * 1.28 s */
        req->num_rsp = 32;
        if (ioctl(s, HCIINQUIRY, buf) == 0) {
            found_dev = dev;
            break;
        }
        last_errno = errno;
        if (errno != ENODEV && errno != ENETDOWN)
            break;
    }
    close(s);
    if (found_dev < 0) {
        if (last_errno == ENODEV)
            snprintf(err, errlen, "no Bluetooth adapter found");
        else if (last_errno == ENETDOWN)
            snprintf(err, errlen, "the Bluetooth adapter is switched off (try: bluetoothctl power on)");
        else if (last_errno == EPERM || last_errno == EACCES)
            snprintf(err, errlen, "no permission to search for devices: %s", strerror(last_errno));
        else
            snprintf(err, errlen, "device search failed: %s", strerror(last_errno));
        return -1;
    }
    for (i = 0; i < req->num_rsp && n < max; i++) {
        int j, dup = 0;
        nl_device *d = &out[n];
        from_le(&info[i].bdaddr, &d->addr);
        for (j = 0; j < n; j++)
            if (memcmp(&out[j].addr, &d->addr, sizeof d->addr) == 0)
                dup = 1;
        if (dup)
            continue;
        d->cod = info[i].dev_class[0] | (info[i].dev_class[1] << 8) | ((unsigned)info[i].dev_class[2] << 16);
        d->name[0] = 0;
        remote_name(found_dev, &info[i], d->name, sizeof d->name);
        n++;
    }
    return n;
}

/* ------------------------------------------------------------------ SDP client */

static int put_uuid(unsigned char *p, enum nl_service svc)
{
    if (svc == NL_SERVICE_AGENT) {
        p[0] = 0x1C;                           /* UUID, 16 bytes */
        memcpy(p + 1, NL_AGENT_UUID, 16);
        return 17;
    }
    p[0] = 0x19;                               /* UUID, 2 bytes */
    p[1] = 0x11;
    p[2] = 0x05;                               /* OBEX Object Push */
    return 3;
}

/* Returns the RFCOMM channel, 0 if the phone has no such service, -1 on error. */
static int sdp_channel(const nl_addr *a, enum nl_service svc, char *err, size_t errlen)
{
    struct sockaddr_l2 sa;
    unsigned char req[64], rsp[1024], *all = NULL;
    size_t all_len = 0, k;
    unsigned char cont[17];
    int cont_len = 0, tid = 1, s, result = 0;
    s = socket(AF_BLUETOOTH, SOCK_SEQPACKET | SOCK_CLOEXEC, BTPROTO_L2CAP);
    if (s < 0) {
        snprintf(err, errlen, "Bluetooth not available: %s", strerror(errno));
        return -1;
    }
    memset(&sa, 0, sizeof sa);
    sa.l2_family = AF_BLUETOOTH;
    sa.l2_psm = 1;                             /* SDP, little endian on the wire = host on x86/ARM */
    to_le(a, &sa.l2_bdaddr);
    if (connect(s, (struct sockaddr *)&sa, sizeof sa) < 0) {
        int e = errno;
        if (e == EHOSTDOWN || e == ETIMEDOUT || e == EHOSTUNREACH || e == ECONNREFUSED)
            snprintf(err, errlen, "N-Gage not reachable: is Bluetooth on and the phone within 10 m? [%s]",
                     strerror(e));
        else
            snprintf(err, errlen, "cannot reach the phone: %s", strerror(e));
        close(s);
        return -1;
    }
    for (;;) {
        int n, plen, p = 5, rlen;
        unsigned char pat[20];
        int ulen = put_uuid(pat, svc);
        req[p++] = 0x35;                       /* DES, 1-byte length: search pattern */
        req[p++] = (unsigned char)ulen;
        memcpy(req + p, pat, (size_t)ulen);
        p += ulen;
        req[p++] = 0xFF;                       /* maximum attribute byte count */
        req[p++] = 0xFF;
        req[p++] = 0x35;                       /* attribute IDs: 0x0004 ProtocolDescriptorList */
        req[p++] = 3;
        req[p++] = 0x09;
        req[p++] = 0x00;
        req[p++] = 0x04;
        req[p++] = (unsigned char)cont_len;
        memcpy(req + p, cont, (size_t)cont_len);
        p += cont_len;
        plen = p - 5;
        req[0] = 0x06;                         /* ServiceSearchAttributeRequest */
        req[1] = (unsigned char)(tid >> 8);
        req[2] = (unsigned char)tid;
        req[3] = (unsigned char)(plen >> 8);
        req[4] = (unsigned char)plen;
        tid++;
        if (send(s, req, (size_t)p, 0) != p) {
            snprintf(err, errlen, "SDP request failed: %s", strerror(errno));
            result = -1;
            break;
        }
        {
            struct pollfd pf;
            pf.fd = s;
            pf.events = POLLIN;
            if (poll(&pf, 1, 15000) <= 0) {
                snprintf(err, errlen, "the phone did not answer the service search");
                result = -1;
                break;
            }
        }
        n = (int)recv(s, rsp, sizeof rsp, 0);
        if (n < 7 || rsp[0] != 0x07) {
            snprintf(err, errlen, "the phone rejected the service search");
            result = -1;
            break;
        }
        rlen = (rsp[5] << 8) | rsp[6];
        if (7 + rlen + 1 > n) {
            snprintf(err, errlen, "malformed SDP answer");
            result = -1;
            break;
        }
        all = (unsigned char *)realloc(all, all_len + (size_t)rlen);
        memcpy(all + all_len, rsp + 7, (size_t)rlen);
        all_len += (size_t)rlen;
        cont_len = rsp[7 + rlen];
        if (cont_len == 0 || cont_len > 16 || 8 + rlen + cont_len > n)
            break;
        memcpy(cont, rsp + 8 + rlen, (size_t)cont_len);
    }
    close(s);
    if (result < 0) {
        free(all);
        return -1;
    }
    /* RFCOMM UUID (0x0003) followed by the channel as uint8 */
    for (k = 0; k + 5 <= all_len; k++) {
        if (all[k] == 0x19 && all[k + 1] == 0x00 && all[k + 2] == 0x03 && all[k + 3] == 0x08) {
            result = all[k + 4];
            break;
        }
    }
    free(all);
    return result;
}

static nl_socket connect_once(const nl_addr *a, enum nl_service svc, int *not_found, char *err, size_t errlen);

/* the first connection after a pause can fail while the phone's radio wakes up: try again */
nl_socket bt_connect(const nl_addr *a, enum nl_service svc, int *not_found, char *err, size_t errlen)
{
    int attempt;
    for (attempt = 1;; attempt++) {
        nl_socket s = connect_once(a, svc, not_found, err, errlen);
        if (s != NL_BAD_SOCKET || *not_found || attempt == 4 || !strstr(err, "not reachable"))
            return s;
        if (nl_verbose)
            fprintf(stderr, "bt: attempt %d failed (%s), trying again\n", attempt, err);
        sleep(1);
        usleep(500000);
    }
}

static nl_socket connect_once(const nl_addr *a, enum nl_service svc, int *not_found, char *err, size_t errlen)
{
    struct sockaddr_rc sa;
    int s, ch;
    *not_found = 0;
    ch = sdp_channel(a, svc, err, errlen);
    if (ch < 0)
        return NL_BAD_SOCKET;
    if (ch == 0) {
        *not_found = 1;
        snprintf(err, errlen, svc == NL_SERVICE_AGENT ? "the ngage-link agent is not running on the phone"
                                                      : "the phone offers no OBEX Object Push service");
        return NL_BAD_SOCKET;
    }
    s = socket(AF_BLUETOOTH, SOCK_STREAM | SOCK_CLOEXEC, BTPROTO_RFCOMM);
    if (s < 0) {
        snprintf(err, errlen, "Bluetooth not available: %s", strerror(errno));
        return NL_BAD_SOCKET;
    }
    memset(&sa, 0, sizeof sa);
    sa.rc_family = AF_BLUETOOTH;
    to_le(a, &sa.rc_bdaddr);
    sa.rc_channel = (uint8_t)ch;
    if (connect(s, (struct sockaddr *)&sa, sizeof sa) < 0) {
        int e = errno;
        if (e == EACCES || e == EPERM || e == ECONNRESET)
            snprintf(err, errlen, "the phone refused the connection: pair it first (ngage-link setup)");
        else if (e == EHOSTDOWN || e == ETIMEDOUT || e == EHOSTUNREACH)
            snprintf(err, errlen, "N-Gage not reachable: is Bluetooth on and the phone within 10 m?");
        else
            snprintf(err, errlen, "cannot connect to the phone: %s", strerror(e));
        close(s);
        return NL_BAD_SOCKET;
    }
    return s;
}

/* ------------------------------------------------------------------ pairing (bluetoothctl) */

static int have_bluetoothctl(void)
{
    return system("bluetoothctl --version >/dev/null 2>&1") == 0;
}

int bt_is_paired(const nl_addr *a)
{
    char cmd[64], line[256], as[18];
    FILE *f;
    int r = -1;
    if (!have_bluetoothctl())
        return -1;
    bt_format_addr(a, as);
    snprintf(cmd, sizeof cmd, "bluetoothctl info %s 2>/dev/null", as);
    f = popen(cmd, "r");
    if (!f)
        return -1;
    while (fgets(line, sizeof line, f)) {
        if (strstr(line, "Paired: yes"))
            r = 1;
        else if (strstr(line, "Paired: no") && r < 0)
            r = 0;
    }
    pclose(f);
    return r;
}

int bt_pair(const nl_addr *a, const char *name, char *err, size_t errlen)
{
    char cmd[96], as[18];
    (void)name;
    bt_format_addr(a, as);
    if (!have_bluetoothctl()) {
        snprintf(err, errlen, "bluetoothctl not found: pair the N-Gage in your system's Bluetooth settings, "
                              "then run ngage-link setup again");
        return -1;
    }
    /* interactive: bluetoothctl's agent asks for the passcode in this terminal */
    printf("Pairing: when asked, type the same passcode (for example 1234) here and on the phone.\n");
    fflush(stdout);
    snprintf(cmd, sizeof cmd, "bluetoothctl pair %s", as);
    if (system(cmd) != 0 || bt_is_paired(a) != 1) {
        snprintf(err, errlen, "pairing did not complete: pair the N-Gage in your system's Bluetooth settings, "
                              "then run ngage-link setup again");
        return -1;
    }
    snprintf(cmd, sizeof cmd, "bluetoothctl trust %s >/dev/null 2>&1", as);
    if (system(cmd) != 0) {
        /* not fatal: trust only skips authorisation prompts on the PC */
    }
    return 0;
}
#endif
