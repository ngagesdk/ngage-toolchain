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
#include <fcntl.h>
#include <process.h>
#else
#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <signal.h>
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
#define NL_AGENT_VERSION 3           /* agent version shipped with this host tool */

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
#define P_START_DEBUG 4
#define P_EXITED 0x81
#define CH_DEBUG 3                   /* relayed to the debug stub in the program (ngagedbg.h) */
#define D_INFO 0x01
#define D_READ 0x02
#define D_WRITE 0x03
#define D_REGS 0x04
#define D_SET_REGS 0x05
#define D_RESUME 0x06
#define D_SUSPEND 0x07
#define D_STOPPED 0x81
#define D_REASON_START 100
#define D_REASON_INTERRUPT 101

#define CHUNK 8192
#define WINDOW 4
#define MAX_PAYLOAD 0x10000

/* ------------------------------------------------------------------ utilities */

int nl_verbose;                  /* -v: protocol frames and Bluetooth details */
static double now_s(void);
static FILE *dbg_log;            /* ngage-link debug: <program>.debug.log, for IDE sessions */

static void dlog(const char *fmt, ...)
{
    va_list ap;
    if (!dbg_log)
        return;
    {
        static double t0;
        double t = now_s();
        if (!t0)
            t0 = t;
        fprintf(dbg_log, "%9.3f ", t - t0);
    }
    va_start(ap, fmt);
    vfprintf(dbg_log, fmt, ap);
    va_end(ap);
    fputc('\n', dbg_log);
    fflush(dbg_log);
}

static void die(const char *fmt, ...)
{
    va_list ap;
    fprintf(stderr, "ngage-link: ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
    if (dbg_log) {
        fprintf(dbg_log, "error: ");
        va_start(ap, fmt);
        vfprintf(dbg_log, fmt, ap);
        va_end(ap);
        fprintf(dbg_log, "\n");
        fclose(dbg_log);
    }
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
    if (dbg_log) {
        va_start(ap, fmt);
        vfprintf(dbg_log, fmt, ap);
        va_end(ap);
        fputc('\n', dbg_log);
        fflush(dbg_log);
    }
}

#ifdef _WIN32
/* Started from the Visual Studio debugger (F5), a console program gets a
 * console window of its own.  Send the output to the debugger instead, where
 * it shows in the Output window, and close that window.  A console shared with
 * a shell or a build is left alone. */
static HANDLE dbg_thread;
static int dbg_fd = -1;

static DWORD WINAPI dbg_pump(LPVOID arg)
{
    char buf[1024];
    size_t used = 0;
    int r;
    (void)arg;
    while ((r = _read(dbg_fd, buf + used, (unsigned)(sizeof buf - 1 - used))) > 0) {
        char *nl;
        used += (size_t)r;
        buf[used] = 0;
        while ((nl = strchr(buf, '\n')) != NULL || used == sizeof buf - 1) {
            size_t n = nl ? (size_t)(nl - buf + 1) : used;
            char c = buf[n];
            buf[n] = 0;
            OutputDebugStringA(buf);
            buf[n] = c;
            memmove(buf, buf + n, used - n + 1);
            used -= n;
        }
    }
    if (used) {
        buf[used] = 0;
        OutputDebugStringA(buf);
    }
    return 0;
}

static void dbg_flush(void)
{
    fflush(stdout);
    fflush(stderr);
    _close(1);
    _close(2);
    WaitForSingleObject(dbg_thread, 2000);
}

static void output_to_debugger(void)
{
    DWORD procs[2];
    int fds[2];
    if (!IsDebuggerPresent() || GetConsoleProcessList(procs, 2) != 1)
        return;
    if (_pipe(fds, 4096, _O_BINARY) != 0)
        return;
    fflush(stdout);
    fflush(stderr);
    _dup2(fds[1], 1);
    _dup2(fds[1], 2);
    _close(fds[1]);
    dbg_fd = fds[0];
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    dbg_thread = CreateThread(NULL, 0, dbg_pump, NULL, 0, NULL);
    if (!dbg_thread)
        return;
    atexit(dbg_flush);
    FreeConsole();
}
#endif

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
static int is_sdk_root(const char *dir)
{
    char p[1200];
    snprintf(p, sizeof p, "%s/cmake/ngage-toolchain.cmake", dir);
    return file_exists(p);
}

/* The SDK folder: normally the parent of bin/. A copy of ngage-link inside a project (made by CMake
   for the Visual Studio launch entries) finds it through ngage-link.sdk next to it, which CMake
   writes, or by looking in the folders above it; NGAGESDK comes last. */
static void sdk_root(char *out, size_t n)
{
    char exe[1024], dir[1024];
    size_t len;
    int i;
    const char *env = getenv("NGAGESDK");
    FILE *f;
    exe[0] = 0;
#ifdef _WIN32
    GetModuleFileNameA(NULL, exe, sizeof exe);
#else
    {
        ssize_t r = readlink("/proc/self/exe", exe, sizeof exe - 1);
        exe[r > 0 ? r : 0] = 0;
    }
#endif
    for (i = (int)strlen(exe) - 1; i >= 0 && exe[i] != '/' && exe[i] != '\\'; i--)
        ;
    exe[i > 0 ? i : 0] = 0;                 /* the folder of the program */
    snprintf(dir, sizeof dir, "%s", exe);
    {
        char side[1100], line[900];
        snprintf(side, sizeof side, "%s/ngage-link.sdk", exe);
        if ((f = fopen(side, "r")) != NULL) {
            if (fgets(line, sizeof line, f)) {
                line[strcspn(line, "\r\n")] = 0;
                if (line[0] && is_sdk_root(line)) {
                    fclose(f);
                    snprintf(out, n, "%s", line);
                    return;
                }
            }
            fclose(f);
        }
    }
    while (dir[0]) {                          /* bin/.. first, then further up */
        len = strlen(dir);
        for (i = (int)len - 1; i >= 0 && dir[i] != '/' && dir[i] != '\\'; i--)
            ;
        if (i <= 0)
            break;
        dir[i] = 0;
        if (is_sdk_root(dir)) {
            snprintf(out, n, "%s", dir);
            return;
        }
    }
    if (env && *env) {
        snprintf(out, n, "%s", env);
        return;
    }
    /* not inside an SDK: the parent of the program's folder, as before */
    for (i = (int)strlen(exe) - 1; i >= 0 && exe[i] != '/' && exe[i] != '\\'; i--)
        ;
    if (i > 0)
        exe[i] = 0;
    snprintf(out, n, "%s", exe[0] ? exe : ".");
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
    /* last debug stop reported by the stub */
    int stopped;
    unsigned long stop_tid, stop_reason, stop_pc;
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
    if (nl_verbose)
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
    } else if (ch == CH_DEBUG && type == D_STOPPED) {
        L->stop_tid = r_u32(&r);
        L->stop_reason = r_u32(&r);
        L->stop_pc = r_u32(&r);
        dlog("phone: stopped thread %lu reason %lu pc %08lx%s", L->stop_tid, L->stop_reason, L->stop_pc,
             L->stopped ? " (already stopped)" : "");
        L->stopped = 1;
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
    if (nl_verbose)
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
        if (s != seq) {
            /* a late reply to a request nobody waits for (keep-alive, interrupt) */
            if (nl_verbose)
                fprintf(stderr, "ngage-link: ignoring reply %u while waiting for %u\n", s, seq);
            continue;
        }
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
        if (L->s == NL_BAD_SOCKET && !strcmp(o->transport, "tcp:127.0.0.1:20044"))
            snprintf(e + strlen(e), sizeof e - strlen(e),
                     " (is ngage-emu running? start it with: ngage-emu run <dir>)");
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
                "  and 'My phone's visibility' to 'Shown to all', then run ngage-link setup again.\n"
                "  If you know the phone's address (*#2820# on the phone shows it): ngage-link setup --device ADDR\n"
                "  ngage-link -v setup shows what the search found.");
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

/* Sends the agent SIS over the link of an older agent, opens the installer and
 * stops the old agent so its files can be replaced. */
static void update_agent(link_t *L, const options_t *o, const char *sis)
{
    char remote[64];
    buf_t req = { 0 }, rsp = { 0 };
    rd_t r;
    snprintf(remote, sizeof remote, "%c:\\ngage-link\\ngagelink.sis", pick_drive(L, o));
    info("Updating the agent on the phone from version %d to %d...", L->agent, NL_AGENT_VERSION);
    put_file(L, sis, remote, 1);
    b_str(&req, remote);
    request(L, CH_PROCESS, P_INSTALL, &req, &rsp, &r);
    request(L, CH_CONTROL, C_SHUTDOWN, NULL, &rsp, &r);
    link_close(L);
    info("On the phone: confirm the installation (choose the memory card).");
    free(req.p);
    free(rsp.p);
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
            update_agent(&L, o, sis);
            goto wait_agent;
        }
    }

    /* 4. send the agent by OBEX Object Push */
    data = read_file(sis, &len);
    if (!data)
        die("cannot read %s", sis);
    {
        int nf;
        nl_socket s = bt_connect(&a, NL_SERVICE_OPP, &nf, err, sizeof err);   /* retries by itself */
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
    {
        int hinted = 0, attempt = 0, updated = 0;
        for (;;) {
            options_t o2 = *o;
            o2.device = as;
            attempt++;
            if (link_open(&L, &o2, 1, err, sizeof err) == 0) {
                if (L.agent >= NL_AGENT_VERSION)
                    break;
                /* the old agent still runs (the new package is not installed yet) */
                if (!updated) {
                    update_agent(&L, o, sis);
                    updated = 1;
                } else {
                    link_close(&L);
                }
                snprintf(err, sizeof err, "agent version %d still running", L.agent);
                sleep_ms(8000);
                continue;
            }
            if (nl_verbose)
                fprintf(stderr, "  attempt %d after %.0f s: %s\n", attempt, now_s() - t0, err);
            if (now_s() - t0 > 600)
                die("the agent did not answer within 10 minutes (%s).\n"
                    "  If the installation finished, restart the phone once; the agent then starts by itself.\n"
                    "  E:\\ngage-link\\agent.log on the memory card shows what the agent did.", err);
            if (!hinted && now_s() - t0 > 90) {
                info("  still waiting (%s).\n"
                     "  If the installation has finished and the phone did not show 'ngage-link ready', "
                     "restart the phone.", err);
                hinted = 1;
            }
            sleep_ms(8000);
        }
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

/* A relative path that is not found from the current directory is tried next
 * to ngage-link itself: Visual Studio's launch entries start the copy of
 * ngage-link.exe in the project folder and pass paths relative to it. */
static char *near_exe(const char *argv0, const char *path)
{
    static char buf[8][1024];
    static int n;
    char *b, *slash;
    if (file_exists(path) || path[0] == '/' || path[0] == '\\' || (path[0] && path[1] == ':') || n >= 8)
        return (char *)path;
    b = buf[n];
#ifdef _WIN32
    if (!GetModuleFileNameA(NULL, b, sizeof buf[0]))
        snprintf(b, sizeof buf[0], "%s", argv0);
    slash = strrchr(b, '\\');
    if (!slash || strrchr(b, '/') > slash)
        slash = strrchr(b, '/');
#else
    snprintf(b, sizeof buf[0], "%s", argv0);
    slash = strrchr(b, '/');
#endif
    if (!slash)
        return (char *)path;
    snprintf(slash + 1, sizeof buf[0] - (size_t)(slash + 1 - b), "%s", path);
    n++;
    return b;
}

/* --build: bring the build directory of <file> up to date first, with the
 * CMake that configured it (read from CMakeCache.txt), so an IDE launch entry
 * that only runs ngage-link still deploys fresh files. */
static void build_first(const char *file)
{
    char dir[1024], cache[1100], line[2048], cmake[1024] = "";
    char *slash;
    FILE *f = NULL;
    int rc, up;
    snprintf(dir, sizeof dir, "%s", file);
    for (up = 0; up < 4; up++) {
        slash = strrchr(dir, '/');
#ifdef _WIN32
        {
            char *bs = strrchr(dir, '\\');
            if (bs && (!slash || bs > slash))
                slash = bs;
        }
#endif
        if (slash)
            *slash = 0;
        else
            snprintf(dir, sizeof dir, ".");
        snprintf(cache, sizeof cache, "%s/CMakeCache.txt", dir);
        if ((f = fopen(cache, "r")) != NULL)
            break;
        if (!slash)
            break;
    }
    if (!f)
        die("--build: no CMakeCache.txt above %s (configure the project first)", file);
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "CMAKE_COMMAND:", 14)) {
            char *v = strchr(line, '=');
            if (v) {
                snprintf(cmake, sizeof cmake, "%s", v + 1);
                cmake[strcspn(cmake, "\r\n")] = 0;
            }
            break;
        }
    }
    fclose(f);
    if (!*cmake)
        snprintf(cmake, sizeof cmake, "cmake");
    info("Building %s ...", dir);
#ifdef _WIN32
    {
        char qc[1100], qd[1100];
        snprintf(qc, sizeof qc, "\"%s\"", cmake);
        snprintf(qd, sizeof qd, "\"%s\"", dir);
        rc = (int)_spawnl(_P_WAIT, cmake, qc, "--build", qd, NULL);
    }
#else
    {
        pid_t pid = fork();
        int ws = 0;
        if (pid == 0) {
            execlp(cmake, cmake, "--build", dir, (char *)NULL);
            _exit(127);
        }
        rc = pid < 0 || waitpid(pid, &ws, 0) < 0 ? -1 : WIFEXITED(ws) ? WEXITSTATUS(ws) : -1;
    }
#endif
    if (rc != 0)
        die("the build failed, nothing was sent to the phone");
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
        b_u32(&req, CHUNK);   /* a 32 KB reply brings the phone down */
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

/* ------------------------------------------------------------------ debugging (gdb server) */

/* ngage-link debug <file.exe>: deploys and starts the program with its debug
 * stub attached (Debug builds link it in), then serves the GDB remote
 * protocol on localhost so that gdb, VS Code and Visual Studio can debug it.
 * Breakpoints, memory and registers go to the stub over the debug channel;
 * stepping is left to gdb, which plants temporary breakpoints. */

typedef struct {
    link_t *L;
    nl_socket gdb;
    int noack;
    unsigned long code_new, code_link, code_size, data_run, data_link, data_size, pid, tid;
    int regs_valid;
    unsigned long regs[17];
    struct {
        unsigned long addr;
        int kind;
        unsigned char orig[4];
    } bp[64];
    int nbp;
    struct {
        unsigned long addr;
        int valid;
        unsigned char b[256];
    } cache[32];
    int next_cache;
    int exited;
} gdbs_t;

static const char TARGET_XML[] =
    "<?xml version=\"1.0\"?>\n<!DOCTYPE target SYSTEM \"gdb-target.dtd\">\n"
    "<target><architecture>arm</architecture><feature name=\"org.gnu.gdb.arm.core\">"
    "<reg name=\"r0\" bitsize=\"32\"/><reg name=\"r1\" bitsize=\"32\"/><reg name=\"r2\" bitsize=\"32\"/>"
    "<reg name=\"r3\" bitsize=\"32\"/><reg name=\"r4\" bitsize=\"32\"/><reg name=\"r5\" bitsize=\"32\"/>"
    "<reg name=\"r6\" bitsize=\"32\"/><reg name=\"r7\" bitsize=\"32\"/><reg name=\"r8\" bitsize=\"32\"/>"
    "<reg name=\"r9\" bitsize=\"32\"/><reg name=\"r10\" bitsize=\"32\"/><reg name=\"r11\" bitsize=\"32\"/>"
    "<reg name=\"r12\" bitsize=\"32\"/><reg name=\"sp\" bitsize=\"32\" type=\"data_ptr\"/>"
    "<reg name=\"lr\" bitsize=\"32\"/><reg name=\"pc\" bitsize=\"32\" type=\"code_ptr\"/>"
    "<reg name=\"cpsr\" bitsize=\"32\"/></feature></target>\n";

static int hexval(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static void hex_bytes(buf_t *b, const unsigned char *p, size_t n)
{
    static const char d[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < n; i++) {
        b_u8(b, d[p[i] >> 4]);
        b_u8(b, d[p[i] & 15]);
    }
}

static void hex_u32le(buf_t *b, unsigned long v)
{
    unsigned char w[4];
    w[0] = (unsigned char)v;
    w[1] = (unsigned char)(v >> 8);
    w[2] = (unsigned char)(v >> 16);
    w[3] = (unsigned char)(v >> 24);
    hex_bytes(b, w, 4);
}

static size_t unhex(const char *s, unsigned char *out, size_t max)
{
    size_t n = 0;
    while (n < max && hexval(s[0]) >= 0 && hexval(s[1]) >= 0) {
        out[n++] = (unsigned char)(hexval(s[0]) * 16 + hexval(s[1]));
        s += 2;
    }
    return n;
}

static unsigned long u32le(const unsigned char *p)
{
    return p[0] | (p[1] << 8) | ((unsigned long)p[2] << 16) | ((unsigned long)p[3] << 24);
}

static void gdb_send(gdbs_t *G, const char *data, size_t len)
{
    buf_t b = { 0 };
    size_t i;
    unsigned sum = 0;
    char tail[4];
    b_u8(&b, '$');
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)data[i];
        if (c == '$' || c == '#' || c == '}' || c == '*') {
            b_u8(&b, '}');
            c ^= 0x20;
            sum += '}';
        }
        b_u8(&b, c);
        sum += c;
    }
    snprintf(tail, sizeof tail, "#%02x", sum & 0xFF);
    b_bytes(&b, tail, 3);
    if (nl_verbose)
        fprintf(stderr, "gdb < %.*s\n", (int)(len > 200 ? 200 : len), data);
    dlog("gdb < %.*s", (int)(len > 120 ? 120 : len), data);
    sock_send_all(G->gdb, b.p, b.len);
    free(b.p);
}

static void gdb_reply(gdbs_t *G, const char *s)
{
    gdb_send(G, s, strlen(s));
}

static void gdb_reply_buf(gdbs_t *G, buf_t *b)
{
    gdb_send(G, b->len ? (const char *)b->p : "", b->len);
}

/* Reads one packet from gdb into pkt (unescaped, zero terminated).  Returns
 * 1 for a packet, 2 for an interrupt (Ctrl-C), 0 when gdb went away. */
static int gdb_read(gdbs_t *G, buf_t *pkt)
{
    unsigned char c;
    for (;;) {
        if (sock_recv_all(G->gdb, &c, 1, -1))
            return 0;
        if (c == 0x03)
            return 2;
        if (c != '$')
            continue;                     /* acks and noise */
        pkt->len = 0;
        for (;;) {
            if (sock_recv_all(G->gdb, &c, 1, -1))
                return 0;
            if (c == '#')
                break;
            if (c == '}') {
                if (sock_recv_all(G->gdb, &c, 1, -1))
                    return 0;
                c ^= 0x20;
            }
            b_u8(pkt, c);
        }
        {
            unsigned char cs[2];
            if (sock_recv_all(G->gdb, cs, 2, -1))
                return 0;
        }
        if (!G->noack)
            sock_send_all(G->gdb, "+", 1);
        b_u8(pkt, 0);
        pkt->len--;
        if (nl_verbose)
            fprintf(stderr, "gdb > %.*s\n", (int)(pkt->len > 200 ? 200 : pkt->len), (const char *)pkt->p);
        dlog("gdb > %.*s", (int)(pkt->len > 120 ? 120 : pkt->len), (const char *)pkt->p);
        return 1;
    }
}

static int dbg_request(gdbs_t *G, int type, const buf_t *req, buf_t *rsp, rd_t *r)
{
    return request(G->L, CH_DEBUG, type, req, rsp, r);
}

static void cache_clear(gdbs_t *G)
{
    int i;
    for (i = 0; i < 32; i++)
        G->cache[i].valid = 0;
    G->regs_valid = 0;
}

/* Reads target memory through a cache of 256-byte blocks (gdb reads a lot of
 * small pieces while unwinding; every request is a Bluetooth round trip). */
static int mem_read(gdbs_t *G, unsigned long addr, unsigned char *out, size_t len)
{
    while (len) {
        unsigned long blk = addr & ~255UL;
        size_t off = (size_t)(addr - blk), n = 256 - off;
        int i, hit = -1;
        if (n > len)
            n = len;
        for (i = 0; i < 32; i++)
            if (G->cache[i].valid && G->cache[i].addr == blk)
                hit = i;
        if (hit < 0) {
            buf_t req = { 0 }, rsp = { 0 };
            rd_t r;
            int st;
            b_u32(&req, blk);
            b_u32(&req, 256);
            st = dbg_request(G, D_READ, &req, &rsp, &r);
            free(req.p);
            if (st || r.len - r.pos < 256) {
                /* the block crosses into unmapped memory: read just what was asked */
                req.p = NULL;
                req.len = req.cap = 0;
                b_u32(&req, addr);
                b_u32(&req, (unsigned long)n);
                st = dbg_request(G, D_READ, &req, &rsp, &r);
                free(req.p);
                if (st || r.len - r.pos < n) {
                    free(rsp.p);
                    return -1;
                }
                memcpy(out, r.p + r.pos, n);
                free(rsp.p);
                out += n;
                addr += n;
                len -= n;
                continue;
            }
            hit = G->next_cache;
            G->next_cache = (G->next_cache + 1) % 32;
            G->cache[hit].addr = blk;
            G->cache[hit].valid = 1;
            memcpy(G->cache[hit].b, r.p + r.pos, 256);
            free(rsp.p);
        }
        memcpy(out, G->cache[hit].b + off, n);
        out += n;
        addr += n;
        len -= n;
    }
    return 0;
}

static int mem_write(gdbs_t *G, unsigned long addr, const unsigned char *p, size_t len)
{
    buf_t req = { 0 }, rsp = { 0 };
    rd_t r;
    int st;
    b_u32(&req, addr);
    b_bytes(&req, p, len);
    st = dbg_request(G, D_WRITE, &req, &rsp, &r);
    free(req.p);
    free(rsp.p);
    cache_clear(G);
    return st;
}

static int regs_fetch(gdbs_t *G)
{
    buf_t req = { 0 }, rsp = { 0 };
    rd_t r;
    int st, i;
    if (G->regs_valid)
        return 0;
    b_u32(&req, G->L->stop_tid);
    st = dbg_request(G, D_REGS, &req, &rsp, &r);
    free(req.p);
    if (st == 0) {
        for (i = 0; i < 17; i++)
            G->regs[i] = r_u32(&r);
        G->regs_valid = !r.bad;
    }
    free(rsp.p);
    return G->regs_valid ? 0 : -1;
}

static int regs_store(gdbs_t *G)
{
    buf_t req = { 0 }, rsp = { 0 };
    rd_t r;
    int st, i;
    b_u32(&req, G->L->stop_tid);
    for (i = 0; i < 17; i++)
        b_u32(&req, G->regs[i]);
    st = dbg_request(G, D_SET_REGS, &req, &rsp, &r);
    free(req.p);
    free(rsp.p);
    return st;
}

static int bp_find(gdbs_t *G, unsigned long addr)
{
    int i;
    for (i = 0; i < G->nbp; i++)
        if (G->bp[i].addr == addr)
            return i;
    return -1;
}

static void stop_reply(gdbs_t *G)
{
    char s[64];
    int sig;
    unsigned long reason = G->L->stop_reason;
    if (reason == D_REASON_START || reason == 3 || reason == 2)
        sig = 5;                                   /* SIGTRAP */
    else if (reason == D_REASON_INTERRUPT)
        sig = 2;                                   /* SIGINT */
    else if (reason == 6) {                        /* undefined instruction */
        /* A breakpoint, unless the instruction there is a real undefined one. The program can hit
           a breakpoint just as gdb removes it (pause, stepping), or one that gdb wrote with M/X,
           so the breakpoint table alone is not enough: look at what is there now. */
        unsigned long pc = G->L->stop_pc & ~1UL;
        unsigned char w[4];
        sig = 5;
        if (bp_find(G, pc) < 0 && bp_find(G, G->L->stop_pc) < 0 && mem_read(G, pc, w, 4) == 0) {
            unsigned long arm = w[0] | (unsigned long)w[1] << 8 | (unsigned long)w[2] << 16 |
                                (unsigned long)w[3] << 24;
            unsigned thumb = w[0] | (unsigned)w[1] << 8;
            int ours = (G->L->stop_pc & 1) ? thumb == 0xDE01 || thumb == 0xBE00 :
                       arm == 0xE7F001F0UL || arm == 0xE7FFDEFEUL;    /* ours and gdb's own */
            /* ARMv4T undefined space: cond 0111 xxx1 (the one gdb and we use) */
            int undef = (G->L->stop_pc & 1) ? (thumb & 0xFF00) == 0xDE00 :
                        ((arm >> 25) & 7) == 3 && (arm & 0x10) && (arm >> 28) != 0xF;
            if (undef && !ours)
                sig = 4;                           /* SIGILL: a real one */
            dlog("stop at %08lx: instruction %08lx, no breakpoint there -> signal %d", pc, arm, sig);
        }
    }
    else if (reason == 1 || reason == 13 || reason == 14 || reason == 15 || reason == 16 || reason == 17 ||
             reason == 19)
        sig = 8;                                   /* SIGFPE */
    else
        sig = 11;                                  /* SIGSEGV: aborts, access violations */
    snprintf(s, sizeof s, "T%02xthread:1;", sig);
    gdb_reply(G, s);
}

/* Lets the program run until it stops or exits; gdb may interrupt it. */
static void run_until_stop(gdbs_t *G)
{
    link_t *L = G->L;
    buf_t rsp = { 0 }, req = { 0 };
    rd_t r;
    int st;
    cache_clear(G);
    st = dbg_request(G, D_RESUME, NULL, &rsp, &r);
    /* a stop reported before the program resumed is old news: a pause that crossed a breakpoint
       reports the same stop twice, and the second report arrives while waiting for this reply */
    L->stopped = 0;
    if (st) {
        info("ngage-link: cannot resume the program: %s", sym_error(st));
        L->stopped = 1;
    }
    while (!L->stopped && !(L->exited && L->exit_id == G->pid)) {
        int w = sock_wait2(L->s, G->gdb, 30000), ch, type;
        unsigned seq;
        if (w < 0)
            die("connection lost");
        if (w == 0) {
            send_request(L, CH_CONTROL, C_PING, NULL);    /* keep-alive; its reply is ignored below */
            continue;
        }
        if (w & 2) {
            unsigned char c;
            if (sock_recv_all(G->gdb, &c, 1, 1000))
                return;                                    /* gdb went away */
            if (c == 0x03) {
                dlog("gdb > interrupt");
                send_request(L, CH_DEBUG, D_SUSPEND, NULL); /* the stop arrives as an event */
            }
        }
        if (w & 1) {
            if (recv_frame(L, &ch, &type, &seq, &rsp, 60000))
                die("the connection to the phone was lost");
        }
    }
    free(rsp.p);
    free(req.p);
    if (L->exited && L->exit_id == G->pid) {
        char s[200], what[128];
        int code;
        buf_t o = { 0 };
        describe_exit(L, what, sizeof what, &code);
        snprintf(s, sizeof s, "The program %s.\n", what);
        info("%s", s);
        b_u8(&o, 'O');
        hex_bytes(&o, (const unsigned char *)s, strlen(s));
        gdb_reply_buf(G, &o);
        free(o.p);
        if (L->exit_type == 2)
            gdb_reply(G, "X06");
        else {
            snprintf(s, sizeof s, "W%02lx", (unsigned long)L->exit_reason & 0xFF);
            gdb_reply(G, s);
        }
        G->exited = 1;
        return;
    }
    stop_reply(G);
}

static void kill_program(gdbs_t *G)
{
    buf_t rsp = { 0 };
    rd_t r;
    request(G->L, CH_PROCESS, P_KILL, NULL, &rsp, &r);
    free(rsp.p);
}

/* Serves one gdb connection; returns when gdb detaches, kills or goes away. */
static void gdb_session(gdbs_t *G)
{
    buf_t pkt = { 0 }, out = { 0 };
    for (;;) {
        int k = gdb_read(G, &pkt);
        char *p;
        if (k == 0)
            break;
        if (k == 2) {
            if (G->L->stopped)
                stop_reply(G);
            continue;
        }
        p = (char *)pkt.p;
        out.len = 0;
        if (!strncmp(p, "qSupported", 10)) {
            gdb_reply(G, "PacketSize=4000;qXfer:features:read+;QStartNoAckMode+;vContSupported+");
        } else if (!strcmp(p, "QStartNoAckMode")) {
            gdb_reply(G, "OK");
            G->noack = 1;
        } else if (!strncmp(p, "qXfer:features:read:target.xml:", 31)) {
            unsigned long off = 0, len = 0;
            size_t total = strlen(TARGET_XML);
            sscanf(p + 31, "%lx,%lx", &off, &len);
            if (off >= total) {
                gdb_reply(G, "l");
            } else {
                size_t n = total - off < len ? total - off : len;
                b_u8(&out, n < total - off ? 'm' : 'l');
                b_bytes(&out, TARGET_XML + off, n);
                gdb_reply_buf(G, &out);
            }
        } else if (!strcmp(p, "qAttached")) {
            gdb_reply(G, "1");
        } else if (!strcmp(p, "qOffsets")) {
            char s[96];
            snprintf(s, sizeof s, "Text=%lx;Data=%lx;Bss=%lx", (G->code_new - G->code_link) & 0xFFFFFFFFUL,
                     (G->data_run - G->data_link) & 0xFFFFFFFFUL, (G->data_run - G->data_link) & 0xFFFFFFFFUL);
            gdb_reply(G, s);
        } else if (!strcmp(p, "?")) {
            stop_reply(G);
        } else if (!strcmp(p, "qfThreadInfo")) {
            gdb_reply(G, "m1");
        } else if (!strcmp(p, "qsThreadInfo")) {
            gdb_reply(G, "l");
        } else if (!strcmp(p, "qC")) {
            gdb_reply(G, "QC1");
        } else if (p[0] == 'H' || p[0] == 'T' || !strcmp(p, "qSymbol::")) {
            gdb_reply(G, "OK");
        } else if (!strcmp(p, "g")) {
            int i;
            if (regs_fetch(G)) {
                gdb_reply(G, "E01");
                continue;
            }
            for (i = 0; i < 17; i++)
                hex_u32le(&out, G->regs[i]);
            gdb_reply_buf(G, &out);
        } else if (p[0] == 'G') {
            unsigned char raw[68];
            int i;
            if (unhex(p + 1, raw, 68) < 68 || regs_fetch(G)) {
                gdb_reply(G, "E01");
                continue;
            }
            for (i = 0; i < 17; i++)
                G->regs[i] = u32le(raw + 4 * i);
            gdb_reply(G, regs_store(G) ? "E01" : "OK");
        } else if (p[0] == 'p') {
            unsigned long n = strtoul(p + 1, NULL, 16);
            if (n > 16 || regs_fetch(G)) {
                gdb_reply(G, n > 16 ? "xxxxxxxx" : "E01");
                continue;
            }
            hex_u32le(&out, G->regs[n]);
            gdb_reply_buf(G, &out);
        } else if (p[0] == 'P') {
            unsigned long n = strtoul(p + 1, NULL, 16);
            unsigned char raw[4];
            char *eq = strchr(p, '=');
            if (n > 16 || !eq || unhex(eq + 1, raw, 4) < 4 || regs_fetch(G)) {
                gdb_reply(G, "E01");
                continue;
            }
            G->regs[n] = u32le(raw);
            gdb_reply(G, regs_store(G) ? "E01" : "OK");
        } else if (p[0] == 'm') {
            unsigned long addr = 0, len = 0;
            unsigned char *tmp;
            sscanf(p + 1, "%lx,%lx", &addr, &len);
            if (len > 0x1000)
                len = 0x1000;
            tmp = (unsigned char *)malloc(len ? len : 1);
            if (mem_read(G, addr, tmp, len))
                gdb_reply(G, "E14");
            else {
                hex_bytes(&out, tmp, len);
                gdb_reply_buf(G, &out);
            }
            free(tmp);
        } else if (p[0] == 'M' || p[0] == 'X') {
            unsigned long addr = 0, len = 0;
            char *colon = strchr(p, ':');
            unsigned char *tmp;
            sscanf(p + 1, "%lx,%lx", &addr, &len);
            if (!colon || len > 0x4000) {
                gdb_reply(G, "E01");
                continue;
            }
            tmp = (unsigned char *)malloc(len ? len : 1);
            if (p[0] == 'M')
                unhex(colon + 1, tmp, len);
            else
                memcpy(tmp, colon + 1, len);     /* already unescaped by gdb_read */
            gdb_reply(G, len == 0 || mem_write(G, addr, tmp, len) == 0 ? "OK" : "E14");
            free(tmp);
        } else if (p[0] == 'Z' && p[1] == '0') {
            unsigned long addr = 0, kind = 4;
            static const unsigned char arm_bp[4] = { 0xF0, 0x01, 0xF0, 0xE7 };   /* 0xE7F001F0 */
            static const unsigned char thumb_bp[2] = { 0x01, 0xDE };            /* 0xDE01 */
            sscanf(p + 3, "%lx,%lx", &addr, &kind);
            if (bp_find(G, addr) >= 0) {
                gdb_reply(G, "OK");
                continue;
            }
            if (G->nbp >= 64 || (kind != 2 && kind != 4) || addr < G->code_new ||
                addr + kind > G->code_new + G->code_size) {
                gdb_reply(G, "E01");               /* outside the program's own code */
                continue;
            }
            if (mem_read(G, addr, G->bp[G->nbp].orig, kind) ||
                mem_write(G, addr, kind == 2 ? thumb_bp : arm_bp, kind)) {
                gdb_reply(G, "E01");
                continue;
            }
            G->bp[G->nbp].addr = addr;
            G->bp[G->nbp].kind = (int)kind;
            G->nbp++;
            gdb_reply(G, "OK");
        } else if (p[0] == 'z' && p[1] == '0') {
            unsigned long addr = 0, kind = 4;
            int i;
            sscanf(p + 3, "%lx,%lx", &addr, &kind);
            i = bp_find(G, addr);
            if (i >= 0) {
                mem_write(G, addr, G->bp[i].orig, (size_t)G->bp[i].kind);
                G->bp[i] = G->bp[--G->nbp];
            }
            gdb_reply(G, "OK");
        } else if (!strcmp(p, "vCont?")) {
            gdb_reply(G, "vCont;c;C");             /* no s: gdb steps with temporary breakpoints */
        } else if (!strncmp(p, "vCont;c", 7) || !strncmp(p, "vCont;C", 7) || p[0] == 'c' || p[0] == 'C') {
            run_until_stop(G);
            if (G->exited)
                break;
        } else if (!strcmp(p, "vKill;1") || !strncmp(p, "vKill", 5) || !strcmp(p, "k")) {
            kill_program(G);
            G->exited = 1;
            if (p[0] == 'v')
                gdb_reply(G, "OK");
            break;
        } else if (p[0] == 'D') {
            int i;
            for (i = 0; i < G->nbp; i++)
                mem_write(G, G->bp[i].addr, G->bp[i].orig, (size_t)G->bp[i].kind);
            G->nbp = 0;
            {
                buf_t rsp = { 0 };
                rd_t r;
                dbg_request(G, D_RESUME, NULL, &rsp, &r);
                free(rsp.p);
            }
            gdb_reply(G, "OK");
            break;
        } else if (!strncmp(p, "qRcmd,", 6)) {
            unsigned char cmd[256];
            size_t n = unhex(p + 6, cmd, sizeof cmd - 1);
            cmd[n] = 0;
            if (!strcmp((char *)cmd, "info")) {
                char s[256];
                snprintf(s, sizeof s, "code %08lx (linked at %08lx, %lu bytes), data %08lx (linked at %08lx)\n",
                         G->code_new, G->code_link, G->code_size, G->data_run, G->data_link);
                hex_bytes(&out, (const unsigned char *)s, strlen(s));
                gdb_reply_buf(G, &out);
            } else {
                gdb_reply(G, "");
            }
        } else {
            gdb_reply(G, "");                    /* not supported */
        }
    }
    free(pkt.p);
    free(out.p);
}

static int cmd_debug(const options_t *o, int argc, char **argv, const char *args, const char *dirname, int force,
                     int port)
{
    link_t L;
    gdbs_t G;
    char main_remote[512], err[256];
    buf_t req = { 0 }, rsp = { 0 };
    rd_t r;
    int st;
    double t0;
    nl_socket lsock;
    if (argc < 1)
        die("which program? usage: ngage-link debug <file.exe>");
    if (ieq(ext_of(argv[0]), ".app"))
        die("debugging .app programs is not supported yet; debug an .exe (projects with E32Main)");
    {
        char lp[1100];
        snprintf(lp, sizeof lp, "%s.debug.log", argv[0]);
        dbg_log = fopen(lp, "a");          /* the IDE may start several sessions: keep them all */
        if (dbg_log && fseek(dbg_log, 0, SEEK_END) == 0 && ftell(dbg_log) > 4L * 1024 * 1024) {
            fclose(dbg_log);
            dbg_log = fopen(lp, "w");
        }
        if (dbg_log)
            fprintf(dbg_log, "\n");
        dlog("ngage-link %s debug %s", NL_VERSION, argv[0]);
    }
    /* listen first: the IDE connects as soon as it sees the ready line */
    lsock = tcp_listen_local(port, err, sizeof err);
    if (lsock == NL_BAD_SOCKET) {
        /* most likely an earlier session that the IDE left waiting for gdb: connect as gdb and
           tell it to stop its program and end, then take the port over */
        char e2[256];
        nl_socket old = tcp_connect("127.0.0.1", port, e2, sizeof e2);
        if (old != NL_BAD_SOCKET) {
            static const char kill_pkt[] = "$vKill;1#6e";
            unsigned char c;
            dlog("port %d busy: asking the earlier session to end", port);
            sock_send_all(old, kill_pkt, sizeof kill_pkt - 1);
            while (sock_recv_all(old, &c, 1, 8000) == 0)
                ;                                      /* until it closes the connection */
            sock_close(old);
            {
                double t1 = now_s();
                while ((lsock = tcp_listen_local(port, err, sizeof err)) == NL_BAD_SOCKET && now_s() - t1 < 5)
                    sleep_ms(200);
            }
        }
        if (lsock == NL_BAD_SOCKET)
            die("%s (is another debug session still running?)", err);
    }
    link_open(&L, o, 0, NULL, 0);
    if (L.agent < 3)
        die("the agent on the phone is too old to debug: run 'ngage-link setup' to update it");
    request(&L, CH_PROCESS, P_KILL, NULL, &rsp, &r);
    deploy(&L, o, argc, argv, dirname, main_remote, sizeof main_remote, force);
    b_str(&req, main_remote);
    b_str(&req, args ? args : "");
    L.exited = 0;
    L.stopped = 0;
    st = request(&L, CH_PROCESS, P_START_DEBUG, &req, &rsp, &r);
    if (st)
        die("cannot start %s: %s", main_remote, sym_error(st));
    memset(&G, 0, sizeof G);
    G.L = &L;
    G.pid = r_u32(&r);
    info("Started %s, waiting for its debug stub ...", main_remote);
    t0 = now_s();
    while (!L.stopped) {
        int ch, type;
        unsigned seq;
        if (L.exited && L.exit_id == G.pid) {
            char what[128];
            int code;
            describe_exit(&L, what, sizeof what, &code);
            die("%s %s before the debugger could attach. Is it a Debug build "
                "(cmake --preset ngage-debug)?", base_name(main_remote), what);
        }
        if (now_s() - t0 > 20) {
            request(&L, CH_PROCESS, P_KILL, NULL, &rsp, &r);
            die("%s has no debug stub: build it as Debug (cmake --preset ngage-debug) and try again",
                base_name(main_remote));
        }
        if (recv_frame(&L, &ch, &type, &seq, &rsp, 2000) == -1)
            die("the connection to the phone was lost");
    }
    G.tid = L.stop_tid;
    st = request(&L, CH_DEBUG, D_INFO, NULL, &rsp, &r);
    if (st)
        die("the debug stub does not answer: %s", sym_error(st));
    G.code_new = r_u32(&r);
    G.code_link = r_u32(&r);
    G.code_size = r_u32(&r);
    G.data_run = r_u32(&r);
    G.data_link = r_u32(&r);
    G.data_size = r_u32(&r);
    info("Stopped at the start (code at %08lx). ngage-link: listening on port %d", G.code_new, port);
    fflush(stdout);
    G.gdb = tcp_accept(lsock, 120000);
    if (G.gdb == NL_BAD_SOCKET) {
        kill_program(&G);
        die("no debugger connected within 2 minutes; the program was stopped");
    }
    info("Debugger connected.");
    gdb_session(&G);
    sock_close(G.gdb);
    sock_close(lsock);
    if (!G.exited)
        info("The debugger has detached; the program keeps running.");
    link_close(&L);
    free(req.p);
    free(rsp.p);
    return 0;
}

/* ------------------------------------------------------------------ ngage-gdb */

/* The same program installed as ngage-gdb: starts the ARM gdb that is
 * available here, with the arguments it was given, so IDE files can name one
 * fixed debugger path.  Looks in the SDK (libexec/gdb), on PATH and in the
 * usual install folders of the Arm GNU Toolchain. */
static int try_gdb(char *out, size_t n, const char *path)
{
    if (!file_exists(path))
        return 0;
    snprintf(out, n, "%s", path);
    return 1;
}

static int on_path(char *out, size_t n, const char *name)
{
    const char *path = getenv("PATH");
    char dir[1024], cand[1200];
    size_t i = 0;
#ifdef _WIN32
    const char sep = ';';
    const char *ext = ".exe";
#else
    const char sep = ':';
    const char *ext = "";
#endif
    while (path && *path) {
        i = strcspn(path, (char[]){ sep, 0 });
        snprintf(dir, sizeof dir, "%.*s", (int)i, path);
        snprintf(cand, sizeof cand, "%s/%s%s", dir[0] ? dir : ".", name, ext);
        if (try_gdb(out, n, cand))
            return 1;
        path += i;
        if (*path)
            path++;
    }
    return 0;
}

static int find_gdb(char *out, size_t n)
{
    char root[900], cand[1200];
    sdk_root(root, sizeof root);
#ifdef _WIN32
    snprintf(cand, sizeof cand, "%s\\libexec\\gdb\\bin\\arm-none-eabi-gdb.exe", root);
    if (try_gdb(out, n, cand))
        return 1;
    if (on_path(out, n, "arm-none-eabi-gdb") || on_path(out, n, "gdb-multiarch"))
        return 1;
    {
        /* newest first among C:\Program Files*\Arm GNU Toolchain arm-none-eabi\<version>\bin */
        static const char *bases[] = { "ProgramFiles", "ProgramFiles(x86)" };
        static const char *subs[] = { "Arm GNU Toolchain arm-none-eabi", "GNU Arm Embedded Toolchain" };
        int b, s;
        for (b = 0; b < 2; b++)
            for (s = 0; s < 2; s++) {
                const char *pf = getenv(bases[b]);
                char pat[1100], best[1200] = "";
                WIN32_FIND_DATAA fd;
                HANDLE h;
                if (!pf)
                    continue;
                snprintf(pat, sizeof pat, "%s\\%s\\*", pf, subs[s]);
                h = FindFirstFileA(pat, &fd);
                if (h == INVALID_HANDLE_VALUE)
                    continue;
                do {
                    if (fd.cFileName[0] == '.' || !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                        continue;
                    snprintf(cand, sizeof cand, "%s\\%s\\%s\\bin\\arm-none-eabi-gdb.exe", pf, subs[s], fd.cFileName);
                    if (file_exists(cand) && strcmp(cand, best) > 0)
                        snprintf(best, sizeof best, "%s", cand);
                } while (FindNextFileA(h, &fd));
                FindClose(h);
                if (best[0])
                    return try_gdb(out, n, best);
            }
    }
    return try_gdb(out, n, "C:\\devkitPro\\devkitARM\\bin\\arm-none-eabi-gdb.exe");
#else
    snprintf(cand, sizeof cand, "%s/libexec/gdb/bin/arm-none-eabi-gdb", root);
    if (try_gdb(out, n, cand))
        return 1;
    return on_path(out, n, "arm-none-eabi-gdb") || on_path(out, n, "gdb-multiarch");
#endif
}

#ifdef _WIN32
/* one argument for CreateProcess' command line, quoted the way the C runtime splits it again */
static void quote_arg(buf_t *b, const char *a)
{
    size_t bs = 0;
    if (*a && !strpbrk(a, " \t\"")) {
        b_bytes(b, a, strlen(a));
        return;
    }
    b_u8(b, '"');
    for (; *a; a++) {
        if (*a == '\\') {
            bs++;
            continue;
        }
        while (bs) {
            b_bytes(b, *a == '"' ? "\\\\" : "\\", *a == '"' ? 2 : 1);
            bs--;
        }
        if (*a == '"')
            b_bytes(b, "\\\"", 2);
        else
            b_u8(b, (unsigned)*a);
    }
    while (bs--)
        b_bytes(b, "\\\\", 2);
    b_u8(b, '"');
}
#endif

static int gdb_main(int argc, char **argv)
{
    char gdb[1200];
    if (!find_gdb(gdb, sizeof gdb)) {
        fprintf(stderr,
                "ngage-gdb: no ARM gdb found.\n"
#ifdef _WIN32
                "Run bin\\ngage-setup --ngage-link-only (it downloads one), or install the Arm GNU\n"
                "Toolchain (arm-none-eabi) from https://developer.arm.com/downloads/-/arm-gnu-toolchain-downloads\n"
#else
                "Run bin/ngage-setup --ngage-link-only (it downloads one), or install gdb-multiarch\n"
                "(Debian/Ubuntu: sudo apt install gdb-multiarch).\n"
#endif
        );
        return 1;
    }
#ifdef _WIN32
    {
        buf_t cmd = { 0 };
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        DWORD code = 1;
        int i;
        quote_arg(&cmd, gdb);
        for (i = 1; i < argc; i++) {
            b_u8(&cmd, ' ');
            quote_arg(&cmd, argv[i]);
        }
        b_u8(&cmd, 0);
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        if (!CreateProcessA(gdb, (char *)cmd.p, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
            fprintf(stderr, "ngage-gdb: cannot start %s (Windows error %lu)\n", gdb, GetLastError());
            return 1;
        }
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        return (int)code;
    }
#else
    (void)argc;
    argv[0] = gdb;
    execv(gdb, argv);
    fprintf(stderr, "ngage-gdb: cannot start %s (%s)\n", gdb, strerror(errno));
    return 1;
#endif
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
           "  ngage-link debug <file.exe>    run a Debug build stopped at its start and serve gdb\n"
           "                                 on localhost:2345 (IDEs start this themselves);\n"
           "                                 ngage-gdb, next to ngage-link, starts the ARM gdb\n"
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
           "  --build          run, deploy, debug: build the file's CMake build directory first\n"
           "  --port N         debug: gdb port (default 2345)\n"
           "  --device ADDR    use this phone (default: the one from setup; env NGAGE_DEVICE)\n"
           "  --emulator       use the ngage-emu emulator on this PC instead of the phone\n"
           "                   (its link port, default 20044; env NGAGE_LINK_TRANSPORT=emulator)\n"
           "  --transport tcp:HOST:PORT   talk to an agent over TCP (tests, emulators)\n"
           "  -v               show every protocol frame\n",
           NL_VERSION);
}

int main(int argc, char **argv)
{
    options_t o;
    const char *args = NULL, *dirname = NULL;
    char *pos[64];
    int npos = 0, i, wait = 1, force = 0, build = 0, port = 2345;
    const char *cmd;
    memset(&o, 0, sizeof o);
    {
        const char *me = base_name(argv[0]);
        if (!strncmp(me, "ngage-gdb", 9))
            return gdb_main(argc, argv);
    }
#ifndef _WIN32
    /* line-buffered output when piped (IDE consoles).  Not on Windows: the MSVC
     * runtime rejects _IOLBF with size 0 as an invalid parameter and terminates
     * the program (0xC0000409); info() flushes after every line anyway. */
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);       /* a closed gdb or phone socket is an error, not the end */
#else
    output_to_debugger();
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
        } else if (!strcmp(a, "--emulator")) {
            o.transport = "emulator";
        } else if (!strcmp(a, "--args") && i + 1 < argc) {
            args = argv[++i];
        } else if (!strcmp(a, "--dir") && i + 1 < argc) {
            dirname = argv[++i];
        } else if (!strcmp(a, "--no-wait")) {
            wait = 0;
        } else if (!strcmp(a, "--force")) {
            force = 1;
        } else if (!strcmp(a, "--build")) {
            build = 1;
        } else if (!strcmp(a, "--port") && i + 1 < argc) {
            port = atoi(argv[++i]);
        } else if (!strcmp(a, "-v") || !strcmp(a, "--verbose")) {
            nl_verbose = 1;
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
    /* ngage-emu listens for ngage-link on this local port and hands the
     * connection to the emulated phone's Bluetooth. */
    if (o.transport && !strcmp(o.transport, "emulator"))
        o.transport = "tcp:127.0.0.1:20044";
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
    if (!strcmp(cmd, "run") || !strcmp(cmd, "deploy") || !strcmp(cmd, "debug")) {
        for (i = 1; i < npos; i++)
            pos[i] = near_exe(argv[0], pos[i]);
        if (build && npos > 1)
            build_first(pos[1]);
    }
    if (!strcmp(cmd, "run"))
        return cmd_run(&o, npos - 1, pos + 1, args, dirname, wait, 1, force);
    if (!strcmp(cmd, "debug"))
        return cmd_debug(&o, npos - 1, pos + 1, args, dirname, force, port);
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
