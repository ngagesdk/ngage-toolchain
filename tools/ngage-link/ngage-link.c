/*
 * ngage-link: deploy to and run programs on a real Nokia N-Gage over
 * Bluetooth.  Talks to the ngage-link agent (device/ngagelink) through one
 * RFCOMM connection; see PROTOCOL.md for the wire format.
 *
 *   ngage-link setup                      find the phone, pair, install the agent
 *   ngage-link run   <file.app|.exe> ...  copy changed files, start, report the exit
 *   ngage-link install <file.sis>         copy a SIS and open the installer
 *   ngage-link help                       all commands
 *
 * Plain C99, no third-party libraries.  Build:
 *   Linux:   cc -O2 -o ngage-link ngage-link.c bt_common.c bt_linux.c
 *   Windows: gcc -O2 -o ngage-link.exe ngage-link.c bt_common.c bt_windows.c -lws2_32
 */
#ifndef _WIN32
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifdef _WIN32
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <direct.h>
#include <io.h>
#else
#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#endif
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bt.h"

#define NL_VERSION "0.1.0"
#define NL_PROTOCOL 1
#define NL_AGENT_VERSION 1           /* agent version shipped with this host tool */

/* protocol constants, as in device/ngagelink/src/ngagelink.h */
#define HDR 10
#define REPLY 0x80
#define CH_CONTROL 0
#define CH_FILES 1
#define CH_PROCESS 2
#define C_HELLO 1
#define C_PING 2
#define C_SHUTDOWN 3
#define F_STAT 1
#define F_PUT_BEGIN 2
#define F_PUT_DATA 3
#define F_PUT_END 4
#define F_DELETE 5
#define F_MKDIR 6
#define F_LIST 7
#define F_GET 8
#define P_START 1
#define P_KILL 2
#define P_INSTALL 3
#define P_EXITED 0x81

#define CHUNK 8192
#define WINDOW 4
#define MAX_PAYLOAD 0x10000

/* ------------------------------------------------------------------ utilities */

static int verbose;

static void die(const char *fmt, ...)
{
    va_list ap;
    fprintf(stderr, "ngage-link: ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
    exit(1);
}

static void info(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

static double now_s(void)
{
#ifdef _WIN32
    return GetTickCount64() / 1000.0;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
#endif
}

static void sleep_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

static unsigned long crc_table[256];

static unsigned long crc32_update(unsigned long crc, const unsigned char *p, size_t n)
{
    size_t i;
    if (!crc_table[1]) {
        unsigned long c, k;
        for (i = 0; i < 256; i++) {
            c = (unsigned long)i;
            for (k = 0; k < 8; k++)
                c = (c & 1) ? (0xEDB88320UL ^ (c >> 1)) : (c >> 1);
            crc_table[i] = c;
        }
    }
    crc = crc ^ 0xFFFFFFFFUL;
    for (i = 0; i < n; i++)
        crc = crc_table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return (crc ^ 0xFFFFFFFFUL) & 0xFFFFFFFFUL;
}

static unsigned char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    unsigned char *data;
    long n;
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) {
        fclose(f);
        return NULL;
    }
    data = (unsigned char *)malloc((size_t)n + 1);
    if (!data || fread(data, 1, (size_t)n, f) != (size_t)n) {
        free(data);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *len = (size_t)n;
    return data;
}

static int file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f)
        fclose(f);
    return f != NULL;
}

static const char *base_name(const char *path)
{
    const char *b = path, *p;
    for (p = path; *p; p++)
        if (*p == '/' || *p == '\\')
            b = p + 1;
    return b;
}

static const char *ext_of(const char *path)
{
    const char *b = base_name(path), *dot = strrchr(b, '.');
    return dot ? dot : "";
}

static int ieq(const char *a, const char *b)
{
    while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b))
        a++, b++;
    return *a == 0 && *b == 0;
}

static int icontains(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; *hay; hay++) {
        size_t i;
        for (i = 0; i < n && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i]); i++)
            ;
        if (i == n)
            return 1;
    }
    return 0;
}

/* phone paths: backslashes, drive letter upper case */
static void phone_path(char *out, size_t outlen, const char *in)
{
    size_t i;
    snprintf(out, outlen, "%s", in);
    for (i = 0; out[i]; i++)
        if (out[i] == '/')
            out[i] = '\\';
    if (out[0] && out[1] == ':')
        out[0] = (char)toupper((unsigned char)out[0]);
}

static void human_size(char *out, size_t n, double bytes)
{
    if (bytes >= 1024.0 * 1024.0)
        snprintf(out, n, "%.1f MB", bytes / (1024.0 * 1024.0));
    else if (bytes >= 1024.0)
        snprintf(out, n, "%.0f KB", bytes / 1024.0);
    else
        snprintf(out, n, "%.0f bytes", bytes);
}

/* Symbian error codes, with the fix where there is one */
static const char *sym_error(int e)
{
    static char buf[64];
    switch (e) {
    case 0: return "no error";
    case -1: return "not found";
    case -2: return "general error";
    case -3: return "cancelled";
    case -4: return "out of memory on the phone";
    case -5: return "not supported by this agent (update it: ngage-link setup)";
    case -6: return "bad argument";
    case -9: return "more data than announced";
    case -11: return "already exists";
    case -12: return "path not found";
    case -14: return "in use: close the program on the phone";
    case -18: return "drive not ready: is the memory card inserted?";
    case -20: return "file corrupted on the way (CRC mismatch), try again";
    case -21: return "access denied (read-only file or ROM drive?)";
    case -25: return "end of file";
    case -26: return "not enough free space on the phone";
    case -28: return "bad file name";
    case -36: return "disconnected";
    }
    snprintf(buf, sizeof buf, "Symbian error %d", e);
    return buf;
}

/* ------------------------------------------------------------------ byte buffers */

typedef struct {
    unsigned char *p;
    size_t len, cap;
} buf_t;

static void b_reserve(buf_t *b, size_t n)
{
    if (b->len + n > b->cap) {
        b->cap = (b->len + n) * 2 + 64;
        b->p = (unsigned char *)realloc(b->p, b->cap);
        if (!b->p)
            die("out of memory");
    }
}

static void b_u8(buf_t *b, unsigned v)
{
    b_reserve(b, 1);
    b->p[b->len++] = (unsigned char)v;
}

static void b_u16(buf_t *b, unsigned v)
{
    b_u8(b, v & 0xFF);
    b_u8(b, (v >> 8) & 0xFF);
}

static void b_u32(buf_t *b, unsigned long v)
{
    b_u16(b, (unsigned)(v & 0xFFFF));
    b_u16(b, (unsigned)((v >> 16) & 0xFFFF));
}

static void b_bytes(buf_t *b, const void *p, size_t n)
{
    b_reserve(b, n);
    memcpy(b->p + b->len, p, n);
    b->len += n;
}

/* UTF-8 -> UTF-16LE with a 16-bit length in characters */
static void b_str(buf_t *b, const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t at = b->len;
    unsigned n = 0;
    b_u16(b, 0);
    while (*p) {
        unsigned c = *p++;
        if (c >= 0xC0 && (*p & 0xC0) == 0x80) {
            if (c >= 0xE0 && (p[1] & 0xC0) == 0x80) {
                c = ((c & 0x0F) << 12) | ((p[0] & 0x3F) << 6) | (p[1] & 0x3F);
                p += 2;
            } else {
                c = ((c & 0x1F) << 6) | (p[0] & 0x3F);
                p += 1;
            }
        }
        b_u16(b, c & 0xFFFF);
        n++;
    }
    b->p[at] = (unsigned char)(n & 0xFF);
    b->p[at + 1] = (unsigned char)(n >> 8);
}

typedef struct {
    const unsigned char *p;
    size_t len, pos;
    int bad;
} rd_t;

static unsigned r_u8(rd_t *r)
{
    if (r->pos + 1 > r->len) {
        r->bad = 1;
        return 0;
    }
    return r->p[r->pos++];
}

static unsigned r_u16(rd_t *r)
{
    unsigned lo = r_u8(r);
    return lo | (r_u8(r) << 8);
}

static unsigned long r_u32(rd_t *r)
{
    unsigned long lo = r_u16(r);
    return lo | ((unsigned long)r_u16(r) << 16);
}

static void r_str(rd_t *r, char *out, size_t outlen)
{
    unsigned n = r_u16(r), i;
    size_t o = 0;
    for (i = 0; i < n && !r->bad; i++) {
        unsigned c = r_u16(r);
        if (o + 4 >= outlen)
            continue;
        if (c < 0x80) {
            out[o++] = (char)c;
        } else if (c < 0x800) {
            out[o++] = (char)(0xC0 | (c >> 6));
            out[o++] = (char)(0x80 | (c & 0x3F));
        } else {
            out[o++] = (char)(0xE0 | (c >> 12));
            out[o++] = (char)(0x80 | ((c >> 6) & 0x3F));
            out[o++] = (char)(0x80 | (c & 0x3F));
        }
    }
    if (outlen)
        out[o] = 0;
}

/* ------------------------------------------------------------------ configuration */

typedef struct {
    const char *device;      /* --device or NGAGE_DEVICE */
    const char *transport;   /* --transport tcp:HOST:PORT (tests, emulators) */
    char drive;              /* target drive, default E */
    int drive_given;
} options_t;

static void config_path(char *out, size_t n)
{
#ifdef _WIN32
    const char *base = getenv("APPDATA");
    snprintf(out, n, "%s\\ngage-link", base ? base : ".");
#else
    const char *x = getenv("XDG_CONFIG_HOME"), *h = getenv("HOME");
    if (x && *x)
        snprintf(out, n, "%s/ngage-link", x);
    else
        snprintf(out, n, "%s/.config/ngage-link", h ? h : ".");
#endif
}

static void make_dirs(const char *path)
{
    char tmp[1024];
    size_t i;
    snprintf(tmp, sizeof tmp, "%s", path);
    for (i = 1; tmp[i]; i++) {
        if (tmp[i] == '/' || tmp[i] == '\\') {
            char c = tmp[i];
            tmp[i] = 0;
#ifdef _WIN32
            _mkdir(tmp);
#else
            mkdir(tmp, 0755);
#endif
            tmp[i] = c;
        }
    }
#ifdef _WIN32
    _mkdir(tmp);
#else
    mkdir(tmp, 0755);
#endif
}

static int load_device(char *addr, size_t alen, char *name, size_t nlen)
{
    char dir[1024], path[1100], line[256];
    FILE *f;
    int ok = 0;
    config_path(dir, sizeof dir);
    snprintf(path, sizeof path, "%s/device", dir);
    f = fopen(path, "r");
    if (!f)
        return 0;
    name[0] = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "address=", 8)) {
            snprintf(addr, alen, "%.*s", (int)(alen - 1), line + 8);
            ok = 1;
        } else if (!strncmp(line, "name=", 5)) {
            snprintf(name, nlen, "%.*s", (int)(nlen - 1), line + 5);
        }
    }
    fclose(f);
    return ok;
}

static void save_device(const nl_addr *a, const char *name)
{
    char dir[1024], path[1100], as[18];
    FILE *f;
    config_path(dir, sizeof dir);
    make_dirs(dir);
    snprintf(path, sizeof path, "%s/device", dir);
    f = fopen(path, "w");
    if (!f) {
        fprintf(stderr, "ngage-link: warning: cannot write %s\n", path);
        return;
    }
    bt_format_addr(a, as);
    fprintf(f, "# written by ngage-link setup\naddress=%s\nname=%s\n", as, name ? name : "");
    fclose(f);
}

/* the SDK root: the directory above bin/ that holds this program */
static void sdk_root(char *out, size_t n)
{
    char exe[1024];
    size_t len;
    int i, up;
    const char *env = getenv("NGAGESDK");
    exe[0] = 0;
#ifdef _WIN32
    GetModuleFileNameA(NULL, exe, sizeof exe);
#else
    {
        ssize_t r = readlink("/proc/self/exe", exe, sizeof exe - 1);
        exe[r > 0 ? r : 0] = 0;
    }
#endif
    len = strlen(exe);
    for (up = 0; up < 2; up++) {          /* strip file name, then bin/ */
        for (i = (int)len - 1; i >= 0 && exe[i] != '/' && exe[i] != '\\'; i--)
            ;
        if (i < 0)
            break;
        exe[i] = 0;
        len = (size_t)i;
    }
    if (exe[0])
        snprintf(out, n, "%s", exe);
    else
        snprintf(out, n, "%s", env ? env : ".");
}

static int find_agent_sis(char *out, size_t n)
{
    char root[900];
    const char *env = getenv("NGAGESDK");
    sdk_root(root, sizeof root);
    snprintf(out, n, "%s/lib/ngagelink/ngagelink.sis", root);
    if (file_exists(out))
        return 1;
    if (env) {
        snprintf(out, n, "%s/lib/ngagelink/ngagelink.sis", env);
        if (file_exists(out))
            return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ the link */

typedef struct {
    nl_socket s;
    unsigned seq;
    int proto, agent;
    int ndrives;
    struct {
        char letter;
        unsigned long free_kb, size_kb;
    } drives[8];
    char agent_path[256];
    /* last program exit seen */
    int exited;
    unsigned long exit_id;
    int exit_type;
    long exit_reason;
    char exit_cat[64];
} link_t;

static int send_frame(link_t *L, int ch, int type, unsigned seq, const unsigned char *data, size_t len)
{
    unsigned char h[HDR];
    h[0] = 'N';
    h[1] = 'L';
    h[2] = (unsigned char)ch;
    h[3] = (unsigned char)type;
    h[4] = (unsigned char)(seq & 0xFF);
    h[5] = (unsigned char)(seq >> 8);
    h[6] = (unsigned char)(len & 0xFF);
    h[7] = (unsigned char)((len >> 8) & 0xFF);
    h[8] = (unsigned char)((len >> 16) & 0xFF);
    h[9] = (unsigned char)((len >> 24) & 0xFF);
    if (verbose)
        fprintf(stderr, "> ch %d type %02x seq %u len %u\n", ch, type, seq, (unsigned)len);
    if (sock_send_all(L->s, h, HDR) || (len && sock_send_all(L->s, data, len)))
        return -1;
    return 0;
}

static void handle_event(link_t *L, int ch, int type, buf_t *p)
{
    rd_t r = { p->p, p->len, 0, 0 };
    if (ch == CH_PROCESS && type == P_EXITED) {
        L->exit_id = r_u32(&r);
        L->exit_type = (int)r_u8(&r);
        L->exit_reason = (long)(int)r_u32(&r);
        r_str(&r, L->exit_cat, sizeof L->exit_cat);
        L->exited = 1;
    }
}

/* Receives one frame; events are handled and returned too (seq 0).
 * Returns 0, -1 (link lost) or -2 (timeout). */
static int recv_frame(link_t *L, int *ch, int *type, unsigned *seq, buf_t *payload, int timeout_ms)
{
    unsigned char h[HDR];
    unsigned long len;
    int r = sock_recv_all(L->s, h, HDR, timeout_ms);
    if (r)
        return r;
    if (h[0] != 'N' || h[1] != 'L')
        return -1;
    *ch = h[2];
    *type = h[3];
    *seq = h[4] | (h[5] << 8);
    len = h[6] | (h[7] << 8) | ((unsigned long)h[8] << 16) | ((unsigned long)h[9] << 24);
    if (len > MAX_PAYLOAD + 16)
        return -1;
    payload->len = 0;
    b_reserve(payload, len);
    if (len && sock_recv_all(L->s, payload->p, len, 60000))
        return -1;
    payload->len = len;
    if (verbose)
        fprintf(stderr, "< ch %d type %02x seq %u len %lu\n", *ch, *type, *seq, len);
    if ((*type & REPLY) && *seq == 0)
        handle_event(L, *ch, *type, payload);
    return 0;
}

static unsigned send_request(link_t *L, int ch, int type, const buf_t *req)
{
    unsigned seq;
    L->seq = (L->seq % 0xFFFF) + 1;
    seq = L->seq;
    if (send_frame(L, ch, type, seq, req ? req->p : NULL, req ? req->len : 0))
        die("the connection to the phone was lost");
    return seq;
}

/* Waits for the reply to seq; returns the Symbian status and leaves the data in rd. */
static int wait_reply(link_t *L, unsigned seq, buf_t *rsp, rd_t *rd, int timeout_ms)
{
    for (;;) {
        int ch, type, r;
        unsigned s;
        r = recv_frame(L, &ch, &type, &s, rsp, timeout_ms);
        if (r == -2)
            die("the phone stopped answering (is it still in range?)");
        if (r)
            die("the connection to the phone was lost");
        if (s == 0)
            continue;                     /* event */
        if (s != seq)
            die("protocol error: reply %u while waiting for %u", s, seq);
        rd->p = rsp->p;
        rd->len = rsp->len;
        rd->pos = 0;
        rd->bad = 0;
        return (int)(long)(int)r_u32(rd);
    }
}

static int request(link_t *L, int ch, int type, const buf_t *req, buf_t *rsp, rd_t *rd)
{
    unsigned seq = send_request(L, ch, type, req);
    return wait_reply(L, seq, rsp, rd, 120000);
}

static void target_addr(const options_t *o, nl_addr *a, char *name, size_t nlen)
{
    char saved[64];
    const char *dev = o->device ? o->device : getenv("NGAGE_DEVICE");
    name[0] = 0;
    if (!dev || !*dev) {
        if (!load_device(saved, sizeof saved, name, nlen))
            die("no N-Gage set up yet: run 'ngage-link setup' first");
        dev = saved;
    }
    if (bt_parse_addr(dev, a))
        die("'%s' is not a Bluetooth address (expected 00:11:22:33:44:55)", dev);
}

static int hello(link_t *L)
{
    buf_t req = { 0 }, rsp = { 0 };
    rd_t r;
    int st, i;
    b_u16(&req, NL_PROTOCOL);
    st = request(L, CH_CONTROL, C_HELLO, &req, &rsp, &r);
    if (st)
        die("the agent refused to talk: %s", sym_error(st));
    L->proto = (int)r_u16(&r);
    L->agent = (int)r_u16(&r);
    L->ndrives = (int)r_u8(&r);
    if (L->ndrives > 8)
        L->ndrives = 8;
    for (i = 0; i < L->ndrives; i++) {
        L->drives[i].letter = (char)r_u8(&r);
        L->drives[i].free_kb = r_u32(&r);
        L->drives[i].size_kb = r_u32(&r);
    }
    r_str(&r, L->agent_path, sizeof L->agent_path);
    free(req.p);
    free(rsp.p);
    return 0;
}

/* Opens the link; with quiet_fail returns -1 instead of exiting when the
 * agent cannot be reached. */
static int link_open(link_t *L, const options_t *o, int quiet_fail, char *err, size_t errlen)
{
    char e[256], name[128];
    memset(L, 0, sizeof *L);
    if (o->transport) {
        char host[256];
        int port;
        if (sscanf(o->transport, "tcp:%255[^:]:%d", host, &port) != 2)
            die("--transport must look like tcp:HOST:PORT");
        L->s = tcp_connect(host, port, e, sizeof e);
    } else {
        nl_addr a;
        int nf;
        target_addr(o, &a, name, sizeof name);
        if (bt_init(e, sizeof e))
            die("%s", e);
        L->s = bt_connect(&a, NL_SERVICE_AGENT, &nf, e, sizeof e);
        if (L->s == NL_BAD_SOCKET && nf && !quiet_fail)
            snprintf(e + strlen(e), sizeof e - strlen(e),
                     " (switch Bluetooth off and on, restart the phone, or run 'ngage-link setup' again)");
    }
    if (L->s == NL_BAD_SOCKET) {
        if (quiet_fail) {
            if (err)
                snprintf(err, errlen, "%s", e);
            return -1;
        }
        die("%s", e);
    }
    hello(L);
    if (L->proto != NL_PROTOCOL)
        die("the agent on the phone speaks protocol %d, this ngage-link speaks %d: run 'ngage-link setup' to update it",
            L->proto, NL_PROTOCOL);
    return 0;
}

static void link_close(link_t *L)
{
    sock_close(L->s);
    L->s = NL_BAD_SOCKET;
}

static char pick_drive(link_t *L, const options_t *o)
{
    int i;
    char want = o->drive ? (char)toupper((unsigned char)o->drive) : 'E';
    for (i = 0; i < L->ndrives; i++)
        if (L->drives[i].letter == want)
            return want;
    if (!o->drive_given && want == 'E') {
        fprintf(stderr, "ngage-link: warning: no memory card (E:), using C: within its free-space reserve\n");
        return 'C';
    }
    die("drive %c: is not available on the phone", want);
    return 0;
}

static unsigned long drive_free_kb(link_t *L, char letter)
{
    int i;
    for (i = 0; i < L->ndrives; i++)
        if (L->drives[i].letter == letter)
            return L->drives[i].free_kb;
    return 0;
}

/* ------------------------------------------------------------------ file transfer */

/* Copies one file; returns 1 if it was sent, 0 if unchanged. */
static int put_file(link_t *L, const char *local, const char *remote_in, int force)
{
    char remote[512], sz[32], rate[32];
    size_t len, off;
    unsigned char *data = read_file(local, &len);
    unsigned long crc;
    buf_t req = { 0 }, rsp = { 0 };
    rd_t r;
    int st, inflight = 0;
    unsigned seqs[WINDOW + 1];
    double t0;
    if (!data)
        die("cannot read %s", local);
    phone_path(remote, sizeof remote, remote_in);
    crc = crc32_update(0, data, len);
    if (!force) {
        b_str(&req, remote);
        st = request(L, CH_FILES, F_STAT, &req, &rsp, &r);
        if (st == 0) {
            unsigned long rsize = r_u32(&r), rcrc = r_u32(&r);
            if (rsize == len && rcrc == crc) {
                info("  unchanged  %s", remote);
                free(data);
                free(req.p);
                free(rsp.p);
                return 0;
            }
        }
        req.len = 0;
    }
    t0 = now_s();
    b_str(&req, remote);
    b_u32(&req, (unsigned long)len);
    b_u32(&req, crc);
    st = request(L, CH_FILES, F_PUT_BEGIN, &req, &rsp, &r);
    if (st == -26) {
        char need[32], have[32];
        human_size(need, sizeof need, (double)len);
        human_size(have, sizeof have, drive_free_kb(L, remote[0]) * 1024.0);
        die("%s: not enough space on %c: (%s free, %s needed%s)", remote, remote[0], have, need,
            remote[0] == 'C' ? ", and C: keeps 512 KB free so the phone keeps working" : "");
    }
    if (st)
        die("%s: %s", remote, sym_error(st));
    /* data: up to WINDOW requests in flight, so the link stays busy while the phone writes */
    for (off = 0; off < len || inflight;) {
        if (off < len && inflight < WINDOW) {
            size_t n = len - off > CHUNK ? CHUNK : len - off;
            req.len = 0;
            b_bytes(&req, data + off, n);
            seqs[inflight++] = send_request(L, CH_FILES, F_PUT_DATA, &req);
            off += n;
            continue;
        }
        st = wait_reply(L, seqs[0], &rsp, &r, 60000);
        if (st)
            die("%s: %s", remote, sym_error(st));
        memmove(seqs, seqs + 1, sizeof seqs[0] * (size_t)(--inflight));
    }
    st = request(L, CH_FILES, F_PUT_END, NULL, &rsp, &r);
    if (st)
        die("%s: %s", remote, sym_error(st));
    {
        double dt = now_s() - t0;
        human_size(sz, sizeof sz, (double)len);
        if (len >= 16384 && dt > 0.05) {
            human_size(rate, sizeof rate, len / dt);
            info("  copied     %s  (%s, %.1f s, %s/s)", remote, sz, dt, rate);
        } else {
            info("  copied     %s  (%s)", remote, sz);
        }
    }
    free(data);
    free(req.p);
    free(rsp.p);
    return 1;
}

static int simple_path_request(link_t *L, int ch, int type, const char *path)
{
    buf_t req = { 0 }, rsp = { 0 };
    rd_t r;
    char p[512];
    int st;
    phone_path(p, sizeof p, path);
    b_str(&req, p);
    st = request(L, ch, type, &req, &rsp, &r);
    free(req.p);
    free(rsp.p);
    return st;
}

/* ------------------------------------------------------------------ OBEX push (agent install) */

static int obex_read(nl_socket s, unsigned char *buf, size_t cap, int timeout_ms)
{
    int r = sock_recv_all(s, buf, 3, timeout_ms);
    size_t len;
    if (r)
        return r;
    len = ((size_t)buf[1] << 8) | buf[2];
    if (len < 3 || len > cap)
        return -1;
    if (len > 3 && sock_recv_all(s, buf + 3, len - 3, 30000))
        return -1;
    return 0;
}

static int obex_push(nl_socket s, const char *name, const unsigned char *data, size_t len, char *err,
                     size_t errlen)
{
    unsigned char pkt[8192 + 64], rsp[1024];
    size_t maxpkt = 4096, off = 0, nlen = strlen(name), i, p;
    int first = 1;
    /* CONNECT: version 1.0, flags 0, our maximum packet length */
    pkt[0] = 0x80;
    pkt[1] = 0;
    pkt[2] = 7;
    pkt[3] = 0x10;
    pkt[4] = 0;
    pkt[5] = (unsigned char)(maxpkt >> 8);
    pkt[6] = (unsigned char)(maxpkt & 0xFF);
    if (sock_send_all(s, pkt, 7) || obex_read(s, rsp, sizeof rsp, 180000)) {
        snprintf(err, errlen, "the phone did not accept the transfer");
        return -1;
    }
    if (rsp[0] != 0xA0) {
        snprintf(err, errlen, "the phone declined the transfer (OBEX 0x%02X)", rsp[0]);
        return -1;
    }
    if (rsp[1] * 256 + rsp[2] >= 7) {
        size_t peer = ((size_t)rsp[5] << 8) | rsp[6];
        if (peer >= 255 && peer < maxpkt)
            maxpkt = peer;
    }
    while (first || off < len) {
        size_t room, n;
        int final;
        p = 3;
        if (first) {
            size_t hl = 3 + (nlen + 1) * 2;
            pkt[p++] = 0x01;               /* Name, UTF-16BE, NUL-terminated */
            pkt[p++] = (unsigned char)(hl >> 8);
            pkt[p++] = (unsigned char)(hl & 0xFF);
            for (i = 0; i <= nlen; i++) {
                pkt[p++] = 0;
                pkt[p++] = (unsigned char)name[i];
            }
            pkt[p++] = 0xC3;               /* Length */
            pkt[p++] = (unsigned char)(len >> 24);
            pkt[p++] = (unsigned char)(len >> 16);
            pkt[p++] = (unsigned char)(len >> 8);
            pkt[p++] = (unsigned char)len;
            first = 0;
        }
        room = maxpkt - p - 3;
        n = len - off < room ? len - off : room;
        final = off + n == len;
        pkt[p++] = final ? 0x49 : 0x48;    /* End of Body / Body */
        pkt[p++] = (unsigned char)((n + 3) >> 8);
        pkt[p++] = (unsigned char)((n + 3) & 0xFF);
        memcpy(pkt + p, data + off, n);
        p += n;
        off += n;
        pkt[0] = final ? 0x82 : 0x02;      /* PUT (final) */
        pkt[1] = (unsigned char)(p >> 8);
        pkt[2] = (unsigned char)(p & 0xFF);
        if (sock_send_all(s, pkt, p) || obex_read(s, rsp, sizeof rsp, 180000)) {
            snprintf(err, errlen, "the transfer was interrupted");
            return -1;
        }
        if (rsp[0] != (final ? 0xA0 : 0x90)) {
            snprintf(err, errlen, "the phone declined the file (OBEX 0x%02X)", rsp[0]);
            return -1;
        }
    }
    pkt[0] = 0x81;                         /* DISCONNECT */
    pkt[1] = 0;
    pkt[2] = 3;
    if (sock_send_all(s, pkt, 3) == 0)
        obex_read(s, rsp, sizeof rsp, 5000);
    return 0;
}

/* ------------------------------------------------------------------ commands */

static void print_drives(link_t *L)
{
    int i;
    for (i = 0; i < L->ndrives; i++) {
        char fr[32], sz[32];
        human_size(fr, sizeof fr, L->drives[i].free_kb * 1024.0);
        human_size(sz, sizeof sz, L->drives[i].size_kb * 1024.0);
        info("  %c:  %s free of %s%s", L->drives[i].letter, fr, sz,
             L->drives[i].letter == 'E' ? "  (memory card, default)" : "");
    }
}

static int cmd_info(const options_t *o)
{
    link_t L;
    link_open(&L, o, 0, NULL, 0);
    info("agent:    version %d, protocol %d (%s)", L.agent, L.proto, L.agent_path);
    print_drives(&L);
    if (L.agent < NL_AGENT_VERSION)
        info("note: a newer agent comes with this SDK: run 'ngage-link setup' to update it");
    link_close(&L);
    return 0;
}

static int scan_and_pick(nl_addr *a, char *name, size_t nlen)
{
    nl_device devs[32];
    char err[256], as[18];
    int n, i, pick = -1, ngage = 0;
    info("Searching for Bluetooth devices (about 10 s)...");
    n = bt_scan(devs, 32, err, sizeof err);
    if (n < 0)
        die("%s", err);
    for (i = 0; i < n; i++)
        if (icontains(devs[i].name, "n-gage") || icontains(devs[i].name, "ngage")) {
            ngage++;
            pick = i;
        }
    if (ngage != 1) {
        if (n == 0)
            die("no Bluetooth device found.\n"
                "  On the N-Gage: Menu > Connectivity > Bluetooth (or Menu > Bluetooth): set Bluetooth to On\n"
                "  and 'My phone's visibility' to 'Shown to all', then run ngage-link setup again.");
        info("%s Pick the phone:", ngage ? "Several N-Gages found." : "No device is called N-Gage.");
        for (i = 0; i < n; i++) {
            bt_format_addr(&devs[i].addr, as);
            info("  %d) %s  %s", i + 1, as, devs[i].name[0] ? devs[i].name : "(no name)");
        }
        printf("Number (or Enter to cancel): ");
        fflush(stdout);
        {
            char line[32];
            if (!fgets(line, sizeof line, stdin) || atoi(line) < 1 || atoi(line) > n)
                die("cancelled");
            pick = atoi(line) - 1;
        }
    }
    *a = devs[pick].addr;
    snprintf(name, nlen, "%s", devs[pick].name[0] ? devs[pick].name : "N-Gage");
    return 0;
}

static int cmd_devices(void)
{
    nl_device devs[32];
    char err[256], as[18];
    int n, i;
    if (bt_init(err, sizeof err))
        die("%s", err);
    info("Searching for Bluetooth devices (about 10 s)...");
    n = bt_scan(devs, 32, err, sizeof err);
    if (n < 0)
        die("%s", err);
    for (i = 0; i < n; i++) {
        bt_format_addr(&devs[i].addr, as);
        info("  %s  %s", as, devs[i].name[0] ? devs[i].name : "(no name)");
    }
    if (n == 0)
        info("  none found: is Bluetooth on and the device visible?");
    return 0;
}

static int cmd_setup(options_t *o, int force_push)
{
    nl_addr a;
    char name[128], as[18], err[256], sis[1024];
    link_t L;
    int paired;
    size_t len;
    unsigned char *data;
    double t0;

    if (o->transport)
        die("setup works over Bluetooth only");
    if (!find_agent_sis(sis, sizeof sis))
        die("the agent package lib/ngagelink/ngagelink.sis is missing from the SDK: run ngage-setup");
    if (bt_init(err, sizeof err))
        die("%s", err);

    /* 1. which phone */
    if (o->device || getenv("NGAGE_DEVICE")) {
        target_addr(o, &a, name, sizeof name);
        if (!name[0])
            snprintf(name, sizeof name, "N-Gage");
    } else {
        scan_and_pick(&a, name, sizeof name);
    }
    bt_format_addr(&a, as);
    info("Phone: %s (%s)", name, as);

    /* 2. pairing: the agent only talks to paired computers */
    paired = bt_is_paired(&a);
    if (paired != 1) {
        info("Pairing: choose a passcode (for example 1234) and enter it on the PC and on the phone.");
        if (bt_pair(&a, name, err, sizeof err))
            die("%s", err);
        info("Paired.");
    }

    /* 3. agent already there and current? */
    {
        options_t o2 = *o;
        o2.device = as;
        if (!force_push && link_open(&L, &o2, 1, err, sizeof err) == 0) {
            if (L.agent >= NL_AGENT_VERSION) {
                save_device(&a, name);
                info("The agent is running (version %d). Setup is complete.", L.agent);
                print_drives(&L);
                link_close(&L);
                return 0;
            }
            /* older agent: send the new SIS over the link and let the installer replace it */
            {
                char remote[64];
                buf_t req = { 0 }, rsp = { 0 };
                rd_t r;
                char drive = pick_drive(&L, o);
                snprintf(remote, sizeof remote, "%c:\\ngage-link\\ngagelink.sis", drive);
                info("Updating the agent from version %d to %d...", L.agent, NL_AGENT_VERSION);
                put_file(&L, sis, remote, 1);
                b_str(&req, remote);
                request(&L, CH_PROCESS, P_INSTALL, &req, &rsp, &r);
                request(&L, CH_CONTROL, C_SHUTDOWN, NULL, &rsp, &r);
                link_close(&L);
                info("On the phone: confirm the installation (choose the memory card).");
                free(req.p);
                free(rsp.p);
            }
            goto wait_agent;
        }
    }

    /* 4. send the agent by OBEX Object Push */
    data = read_file(sis, &len);
    if (!data)
        die("cannot read %s", sis);
    {
        int nf;
        nl_socket s = bt_connect(&a, NL_SERVICE_OPP, &nf, err, sizeof err);
        if (s == NL_BAD_SOCKET)
            die("%s", err);
        info("Sending the ngage-link agent to the phone. On the phone: accept the message.");
        if (obex_push(s, "ngagelink.sis", data, len, err, sizeof err))
            die("%s", err);
        sock_close(s);
        free(data);
    }
    info("Sent. On the phone: open the message (Menu > Messaging > Inbox), install ngage-link and choose the "
         "memory card.");

wait_agent:
    /* 5. wait until the agent answers */
    info("Waiting for the agent to start on the phone...");
    t0 = now_s();
    for (;;) {
        options_t o2 = *o;
        o2.device = as;
        if (link_open(&L, &o2, 1, err, sizeof err) == 0)
            break;
        if (now_s() - t0 > 600)
            die("the agent did not answer within 10 minutes (%s).\n"
                "  If the installation finished, restart the phone once; the agent then starts by itself.", err);
        if (now_s() - t0 > 90 && now_s() - t0 < 106)
            info("  still waiting. If the installation has finished and the phone did not show "
                 "'ngage-link ready', restart the phone.");
        sleep_ms(8000);
    }
    save_device(&a, name);
    info("Setup complete: agent version %d is running on %s.", L.agent, name);
    print_drives(&L);
    info("Try: ngage-link run path/to/your.app");
    link_close(&L);
    return 0;
}

/* Files the build puts next to an .app that the phone needs too: <name>.rsc,
 * <name>_caption.rsc, <name>.aif, <name>.mbm (name compared without case,
 * because resource files are often named in lower case). */
static int is_app_companion(const char *file, const char *stem)
{
    static const char *exts[] = { ".rsc", ".aif", ".mbm", NULL };
    size_t n = strlen(stem), fl = strlen(file);
    int i;
    for (i = 0; exts[i]; i++) {
        size_t el = strlen(exts[i]);
        char head[300];
        if (fl <= el || fl - el >= sizeof head || !ieq(file + fl - el, exts[i]))
            continue;
        memcpy(head, file, fl - el);
        head[fl - el] = 0;
        if (ieq(head, stem))
            return 1;
        if (fl - el == n + 8 && ieq(head + n, "_caption")) {
            head[n] = 0;
            if (ieq(head, stem))
                return 1;
        }
    }
    return 0;
}

/* calls fn for every regular file in dir */
static void for_each_file(const char *dir, void (*fn)(const char *path, const char *name, void *ctx), void *ctx)
{
    char path[1400];
#ifdef _WIN32
    WIN32_FIND_DATAA fd;
    HANDLE h;
    snprintf(path, sizeof path, "%s\\*", dir);
    h = FindFirstFileA(path, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            snprintf(path, sizeof path, "%s\\%s", dir, fd.cFileName);
            fn(path, fd.cFileName, ctx);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    struct dirent *e;
    struct stat st;
    if (!d)
        return;
    while ((e = readdir(d)) != NULL) {
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode))
            fn(path, e->d_name, ctx);
    }
    closedir(d);
#endif
}

typedef struct {
    link_t *L;
    const char *stem, *dir;
    int force, sent;
} companion_ctx;

static void put_companion(const char *path, const char *name, void *p)
{
    companion_ctx *c = (companion_ctx *)p;
    char remote[512];
    if (!is_app_companion(name, c->stem))
        return;
    snprintf(remote, sizeof remote, "%s%s", c->dir, name);
    c->sent += put_file(c->L, path, remote, c->force);
}

static int deploy(link_t *L, const options_t *o, int argc, char **argv, const char *dirname, char *main_remote,
                  size_t mrlen, int force)
{
    char drive = pick_drive(L, o), dir[256], remote[512], name[256];
    const char *main_file = argv[0];
    int i, sent = 0;
    if (!file_exists(main_file))
        die("%s not found", main_file);
    snprintf(name, sizeof name, "%s", base_name(main_file));
    name[strlen(name) - strlen(ext_of(name))] = 0;
    snprintf(dir, sizeof dir, "%c:\\system\\apps\\%s\\", drive, dirname ? dirname : name);
    info("Deploying to %s", dir);
    snprintf(main_remote, mrlen, "%s%s", dir, base_name(main_file));
    sent += put_file(L, main_file, main_remote, force);
    /* the resource, icon and caption files the build put next to an .app */
    if (ieq(ext_of(main_file), ".app")) {
        char local_dir[1024];
        companion_ctx c;
        size_t dl = (size_t)(base_name(main_file) - main_file);
        if (dl == 0)
            snprintf(local_dir, sizeof local_dir, ".");
        else
            snprintf(local_dir, sizeof local_dir, "%.*s", (int)(dl - 1), main_file);
        c.L = L;
        c.stem = name;
        c.dir = dir;
        c.force = force;
        c.sent = 0;
        for_each_file(local_dir, put_companion, &c);
        sent += c.sent;
    }
    for (i = 1; i < argc; i++) {
        if (!file_exists(argv[i]))
            die("%s not found", argv[i]);
        snprintf(remote, sizeof remote, "%s%s", dir, base_name(argv[i]));
        sent += put_file(L, argv[i], remote, force);
    }
    return sent;
}

static void describe_exit(link_t *L, char *out, size_t n, int *code)
{
    static const char *types[] = { "Kill", "Terminate", "Panic", "Pending" };
    const char *t = (L->exit_type >= 0 && L->exit_type < 4) ? types[L->exit_type] : "?";
    if (L->exit_type == 2) {
        snprintf(out, n, "panicked: %s %ld", L->exit_cat, L->exit_reason);
        *code = 3;
    } else {
        snprintf(out, n, "exited (%s %ld)", t, L->exit_reason);
        *code = L->exit_reason == 0 ? 0 : 1;
    }
}

static int cmd_run(const options_t *o, int argc, char **argv, const char *args, const char *dirname, int wait,
                   int start, int force)
{
    link_t L;
    char main_remote[512];
    buf_t req = { 0 }, rsp = { 0 };
    rd_t r;
    int st;
    unsigned long id;
    double t0 = now_s();
    if (argc < 1)
        die("which file? usage: ngage-link %s <file.app|file.exe> [more files]", start ? "run" : "deploy");
    link_open(&L, o, 0, NULL, 0);
    if (start)
        request(&L, CH_PROCESS, P_KILL, NULL, &rsp, &r);   /* frees files of the last run */
    deploy(&L, o, argc, argv, dirname, main_remote, sizeof main_remote, force);
    if (!start) {
        info("Done in %.1f s.", now_s() - t0);
        link_close(&L);
        return 0;
    }
    b_str(&req, main_remote);
    b_str(&req, args ? args : "");
    L.exited = 0;
    st = request(&L, CH_PROCESS, P_START, &req, &rsp, &r);
    if (st)
        die("cannot start %s: %s", main_remote, sym_error(st));
    id = r_u32(&r);
    info("Started %s (%.1f s).", main_remote, now_s() - t0);
    if (!wait) {
        link_close(&L);
        return 0;
    }
    info("Waiting for it to exit (Ctrl+C stops waiting, the program keeps running).");
    for (;;) {
        int ch, type, rr;
        unsigned seq;
        if (L.exited && L.exit_id == id) {
            char what[128];
            int code;
            describe_exit(&L, what, sizeof what, &code);
            info("%s %s", base_name(main_remote), what);
            link_close(&L);
            return code;
        }
        rr = recv_frame(&L, &ch, &type, &seq, &rsp, 30000);
        if (rr == -2) {
            /* keep-alive, so a phone that left the room is noticed */
            send_request(&L, CH_CONTROL, C_PING, NULL);
            continue;
        }
        if (rr)
            die("the connection to the phone was lost (the program may still be running)");
    }
}

static int cmd_install(const options_t *o, const char *sis)
{
    link_t L;
    char remote[256];
    int st;
    if (!sis)
        die("usage: ngage-link install <file.sis>");
    if (!ieq(ext_of(sis), ".sis"))
        die("%s is not a .sis file (use 'ngage-link run' for .app and .exe files)", sis);
    link_open(&L, o, 0, NULL, 0);
    snprintf(remote, sizeof remote, "%c:\\ngage-link\\%s", pick_drive(&L, o), base_name(sis));
    put_file(&L, sis, remote, 1);
    st = simple_path_request(&L, CH_PROCESS, P_INSTALL, remote);
    if (st)
        die("cannot open the installer: %s", sym_error(st));
    info("The installer is open on the phone: follow it there.");
    link_close(&L);
    return 0;
}

static int cmd_ls(const options_t *o, const char *path)
{
    link_t L;
    buf_t req = { 0 }, rsp = { 0 };
    rd_t r;
    char p[512];
    int st;
    unsigned long n, i;
    link_open(&L, o, 0, NULL, 0);
    if (!path) {
        snprintf(p, sizeof p, "%c:\\", pick_drive(&L, o));
        path = p;
    }
    phone_path(p, sizeof p, path);
    b_str(&req, p);
    st = request(&L, CH_FILES, F_LIST, &req, &rsp, &r);
    if (st)
        die("%s: %s", p, sym_error(st));
    n = r_u32(&r);
    for (i = 0; i < n && !r.bad; i++) {
        char name[512];
        int isdir = (int)r_u8(&r);
        unsigned long size = r_u32(&r);
        r_str(&r, name, sizeof name);
        if (isdir)
            info("  %10s  %s\\", "<dir>", name);
        else
            info("  %10lu  %s", size, name);
    }
    link_close(&L);
    return 0;
}

static int cmd_get(const options_t *o, const char *path, const char *local)
{
    link_t L;
    buf_t req = { 0 }, rsp = { 0 };
    rd_t r;
    char p[512];
    unsigned long off = 0, total = 1;
    FILE *f;
    if (!path)
        die("usage: ngage-link get <phone path> [local file]");
    phone_path(p, sizeof p, path);
    if (!local)
        local = base_name(p);
    link_open(&L, o, 0, NULL, 0);
    f = fopen(local, "wb");
    if (!f)
        die("cannot write %s", local);
    while (off < total) {
        int st;
        size_t n;
        req.len = 0;
        b_str(&req, p);
        b_u32(&req, off);
        b_u32(&req, 32768);
        st = request(&L, CH_FILES, F_GET, &req, &rsp, &r);
        if (st)
            die("%s: %s", p, sym_error(st));
        total = r_u32(&r);
        n = r.len - r.pos;
        if (n == 0)
            break;
        fwrite(r.p + r.pos, 1, n, f);
        off += (unsigned long)n;
    }
    fclose(f);
    info("  %s -> %s (%lu bytes)", p, local, off);
    link_close(&L);
    return 0;
}

static int cmd_path_op(const options_t *o, int ch, int type, const char *path, const char *what)
{
    link_t L;
    int st;
    if (!path)
        die("usage: ngage-link %s <phone path>", what);
    link_open(&L, o, 0, NULL, 0);
    st = simple_path_request(&L, ch, type, path);
    if (st)
        die("%s: %s", path, sym_error(st));
    link_close(&L);
    return 0;
}

static int cmd_simple(const options_t *o, int ch, int type, const char *done)
{
    link_t L;
    buf_t rsp = { 0 };
    rd_t r;
    int st;
    link_open(&L, o, 0, NULL, 0);
    st = request(&L, ch, type, NULL, &rsp, &r);
    if (st)
        die("%s", sym_error(st));
    if (done)
        info("%s", done);
    link_close(&L);
    return 0;
}

static void usage(void)
{
    printf("ngage-link %s: deploy to and run programs on a Nokia N-Gage over Bluetooth\n"
           "\n"
           "First time:\n"
           "  ngage-link setup               find the phone, pair, install the agent on it\n"
           "\n"
           "Every day:\n"
           "  ngage-link run <file.app|.exe> [more files]\n"
           "                                 copy changed files to E:\\system\\apps\\<name>\\, start\n"
           "                                 the program and report how it exits (panics too)\n"
           "  ngage-link deploy <file> [more files]   the same without starting\n"
           "  ngage-link install <file.sis>  copy a SIS package and open the installer\n"
           "\n"
           "Troubleshooting:\n"
           "  ngage-link info                agent version, drives and free space\n"
           "  ngage-link devices             list nearby Bluetooth devices\n"
           "  ngage-link ls [dir]            list a directory on the phone (default E:\\)\n"
           "  ngage-link put <file> <phone path> | get <phone path> [file] | rm <phone path>\n"
           "  ngage-link start <phone path>  start a program already on the phone\n"
           "  ngage-link kill                stop the program started last\n"
           "  ngage-link stop-agent          stop the agent (it starts again at the next boot)\n"
           "\n"
           "Options:\n"
           "  --drive C|E      target drive (default E, the memory card)\n"
           "  --dir NAME       folder under \\system\\apps\\ (default: the file's name)\n"
           "  --args TEXT      command line for the program (run, start)\n"
           "  --no-wait        run: do not wait for the program to exit\n"
           "  --force          copy files even if unchanged\n"
           "  --device ADDR    use this phone (default: the one from setup; env NGAGE_DEVICE)\n"
           "  --transport tcp:HOST:PORT   talk to an agent over TCP (tests)\n"
           "  -v               show every protocol frame\n",
           NL_VERSION);
}

int main(int argc, char **argv)
{
    options_t o;
    const char *args = NULL, *dirname = NULL;
    char *pos[64];
    int npos = 0, i, wait = 1, force = 0;
    const char *cmd;
    memset(&o, 0, sizeof o);
#ifndef _WIN32
    /* line-buffered output when piped (IDE consoles).  Not on Windows: the MSVC
     * runtime rejects _IOLBF with size 0 as an invalid parameter and terminates
     * the program (0xC0000409); info() flushes after every line anyway. */
    setvbuf(stdout, NULL, _IOLBF, 0);
#endif
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--drive") && i + 1 < argc) {
            o.drive = argv[++i][0];
            o.drive_given = 1;
        } else if (!strcmp(a, "--device") && i + 1 < argc) {
            o.device = argv[++i];
        } else if (!strcmp(a, "--transport") && i + 1 < argc) {
            o.transport = argv[++i];
        } else if (!strcmp(a, "--args") && i + 1 < argc) {
            args = argv[++i];
        } else if (!strcmp(a, "--dir") && i + 1 < argc) {
            dirname = argv[++i];
        } else if (!strcmp(a, "--no-wait")) {
            wait = 0;
        } else if (!strcmp(a, "--force")) {
            force = 1;
        } else if (!strcmp(a, "-v") || !strcmp(a, "--verbose")) {
            verbose = 1;
        } else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage();
            return 0;
        } else if (!strcmp(a, "--version")) {
            printf("ngage-link %s (protocol %d, agent %d)\n", NL_VERSION, NL_PROTOCOL, NL_AGENT_VERSION);
            return 0;
        } else if (a[0] == '-' && a[1] == '-') {
            die("unknown option %s (see ngage-link help)", a);
        } else if (npos < 64) {
            pos[npos++] = argv[i];
        }
    }
    if (o.drive && !strchr("CDEcde", o.drive))
        die("--drive must be C or E");
    if (!o.transport)
        o.transport = getenv("NGAGE_LINK_TRANSPORT");
    if (o.transport && !*o.transport)
        o.transport = NULL;
#ifdef _WIN32
    {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
    }
#endif
    if (npos == 0 || !strcmp(pos[0], "help")) {
        usage();
        return npos == 0 ? 1 : 0;
    }
    cmd = pos[0];
    if (!strcmp(cmd, "setup"))
        return cmd_setup(&o, force);
    if (!strcmp(cmd, "devices"))
        return cmd_devices();
    if (!strcmp(cmd, "info"))
        return cmd_info(&o);
    if (!strcmp(cmd, "run"))
        return cmd_run(&o, npos - 1, pos + 1, args, dirname, wait, 1, force);
    if (!strcmp(cmd, "deploy"))
        return cmd_run(&o, npos - 1, pos + 1, args, dirname, 0, 0, force);
    if (!strcmp(cmd, "install"))
        return cmd_install(&o, npos > 1 ? pos[1] : NULL);
    if (!strcmp(cmd, "ls"))
        return cmd_ls(&o, npos > 1 ? pos[1] : NULL);
    if (!strcmp(cmd, "put")) {
        link_t L;
        if (npos < 3)
            die("usage: ngage-link put <file> <phone path>");
        link_open(&L, &o, 0, NULL, 0);
        put_file(&L, pos[1], pos[2], 1);
        link_close(&L);
        return 0;
    }
    if (!strcmp(cmd, "get"))
        return cmd_get(&o, npos > 1 ? pos[1] : NULL, npos > 2 ? pos[2] : NULL);
    if (!strcmp(cmd, "rm"))
        return cmd_path_op(&o, CH_FILES, F_DELETE, npos > 1 ? pos[1] : NULL, "rm");
    if (!strcmp(cmd, "mkdir"))
        return cmd_path_op(&o, CH_FILES, F_MKDIR, npos > 1 ? pos[1] : NULL, "mkdir");
    if (!strcmp(cmd, "start")) {
        link_t L;
        buf_t req = { 0 }, rsp = { 0 };
        rd_t r;
        char p[512];
        int st;
        if (npos < 2)
            die("usage: ngage-link start <phone path>");
        phone_path(p, sizeof p, pos[1]);
        link_open(&L, &o, 0, NULL, 0);
        b_str(&req, p);
        b_str(&req, args ? args : "");
        st = request(&L, CH_PROCESS, P_START, &req, &rsp, &r);
        if (st)
            die("cannot start %s: %s", p, sym_error(st));
        info("Started %s.", p);
        link_close(&L);
        return 0;
    }
    if (!strcmp(cmd, "kill"))
        return cmd_simple(&o, CH_PROCESS, P_KILL, "Stopped.");
    if (!strcmp(cmd, "ping"))
        return cmd_simple(&o, CH_CONTROL, C_PING, "The agent answers.");
    if (!strcmp(cmd, "stop-agent"))
        return cmd_simple(&o, CH_CONTROL, C_SHUTDOWN, "The agent has stopped. It starts again when the phone "
                                                       "restarts.");
    die("unknown command '%s' (see ngage-link help)", cmd);
    return 1;
}
