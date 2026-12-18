/*
 * Windows Bluetooth layer: Winsock RFCOMM sockets (AF_BTH) of the Microsoft
 * Bluetooth stack.  Windows does the SDP lookup itself when a socket is
 * connected by service UUID, so no SDP code is needed here.  Pairing uses
 * the system dialog from bthprops.cpl, loaded at run time.
 */
#ifdef _WIN32
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2bth.h>
#include <windows.h>
#include <bluetoothapis.h>
#include <stdio.h>
#include <string.h>

#include "bt.h"

#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif

typedef HBLUETOOTH_RADIO_FIND(WINAPI *find_first_radio_fn)(const BLUETOOTH_FIND_RADIO_PARAMS *, HANDLE *);
typedef BOOL(WINAPI *find_radio_close_fn)(HBLUETOOTH_RADIO_FIND);
typedef DWORD(WINAPI *get_device_info_fn)(HANDLE, BLUETOOTH_DEVICE_INFO *);
/* the last argument is AUTHENTICATION_REQUIREMENTS (named differently in MinGW); 0 = MITM protection not required */
typedef DWORD(WINAPI *authenticate_ex_fn)(HWND, HANDLE, BLUETOOTH_DEVICE_INFO *, PBLUETOOTH_OOB_DATA_INFO, int);
typedef DWORD(WINAPI *authenticate_fn)(HWND, HANDLE, BLUETOOTH_DEVICE_INFO *, PWSTR, ULONG);
typedef void (*any_fn)(void);

static HMODULE bthprops;

static any_fn bth_proc(const char *name)
{
    if (!bthprops)
        bthprops = LoadLibraryA("bthprops.cpl");
    return bthprops ? (any_fn)(void *)GetProcAddress(bthprops, name) : NULL;
}

static BTH_ADDR to_bth(const nl_addr *a)
{
    BTH_ADDR v = 0;
    int i;
    for (i = 0; i < 6; i++)
        v = (v << 8) | a->b[i];
    return v;
}

static void from_bth(BTH_ADDR v, nl_addr *a)
{
    int i;
    for (i = 5; i >= 0; i--) {
        a->b[i] = (unsigned char)(v & 0xFF);
        v >>= 8;
    }
}

static GUID uuid_to_guid(const unsigned char u[16])
{
    GUID g;
    int i;
    g.Data1 = ((unsigned long)u[0] << 24) | ((unsigned long)u[1] << 16) | ((unsigned long)u[2] << 8) | u[3];
    g.Data2 = (unsigned short)((u[4] << 8) | u[5]);
    g.Data3 = (unsigned short)((u[6] << 8) | u[7]);
    for (i = 0; i < 8; i++)
        g.Data4[i] = u[8 + i];
    return g;
}

int bt_init(char *err, size_t errlen)
{
    WSADATA wsa;
    SOCKET s;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        snprintf(err, errlen, "Winsock not available");
        return -1;
    }
    s = socket(AF_BTH, SOCK_STREAM, BTHPROTO_RFCOMM);
    if (s == INVALID_SOCKET) {
        snprintf(err, errlen, "Bluetooth not available (%s): is the Bluetooth adapter on? "
                              "Only the Microsoft Bluetooth stack is supported", sock_error_text());
        return -1;
    }
    closesocket(s);
    return 0;
}

typedef HBLUETOOTH_DEVICE_FIND(WINAPI *find_first_device_fn)(const BLUETOOTH_DEVICE_SEARCH_PARAMS *,
                                                              BLUETOOTH_DEVICE_INFO *);
typedef BOOL(WINAPI *find_next_device_fn)(HBLUETOOTH_DEVICE_FIND, BLUETOOTH_DEVICE_INFO *);
typedef BOOL(WINAPI *find_device_close_fn)(HBLUETOOTH_DEVICE_FIND);

static char scan_errors[512];        /* why a search found nothing, for the error message */

static void scan_error(const char *fmt, unsigned long code)
{
    size_t n = strlen(scan_errors);
    snprintf(scan_errors + n, sizeof scan_errors - n, "%s", n ? "; " : "");
    n = strlen(scan_errors);
    snprintf(scan_errors + n, sizeof scan_errors - n, fmt, code);
    if (nl_verbose)
        fprintf(stderr, "bt: %s\n", scan_errors + n);
}

static HANDLE first_radio(void);

static int add_device(nl_device *out, int n, int max, const nl_addr *a, const wchar_t *name, unsigned cod)
{
    int i;
    for (i = 0; i < n; i++) {
        if (memcmp(&out[i].addr, a, sizeof *a) == 0) {
            if (!out[i].name[0] && name && name[0])
                WideCharToMultiByte(CP_UTF8, 0, name, -1, out[i].name, (int)sizeof out[i].name, NULL, NULL);
            if (!out[i].cod)
                out[i].cod = cod;
            return n;
        }
    }
    if (n >= max)
        return n;
    out[n].addr = *a;
    out[n].cod = cod;
    out[n].name[0] = 0;
    if (name && name[0])
        WideCharToMultiByte(CP_UTF8, 0, name, -1, out[n].name, (int)sizeof out[n].name, NULL, NULL);
    return n + 1;
}

/* Bluetooth API (bthprops.cpl): inquiry plus paired, remembered and connected devices */
static int scan_bthprops(nl_device *out, int n, int max)
{
    find_first_device_fn first = (find_first_device_fn)bth_proc("BluetoothFindFirstDevice");
    find_next_device_fn next = (find_next_device_fn)bth_proc("BluetoothFindNextDevice");
    find_device_close_fn done = (find_device_close_fn)bth_proc("BluetoothFindDeviceClose");
    BLUETOOTH_DEVICE_SEARCH_PARAMS p;
    BLUETOOTH_DEVICE_INFO info;
    HBLUETOOTH_DEVICE_FIND f;
    if (!first || !next || !done) {
        scan_error("bthprops.cpl not available (%lu)", 0);
        return n;
    }
    memset(&p, 0, sizeof p);
    p.dwSize = sizeof p;
    p.fReturnAuthenticated = TRUE;
    p.fReturnRemembered = TRUE;
    p.fReturnUnknown = TRUE;
    p.fReturnConnected = TRUE;
    p.fIssueInquiry = TRUE;
    p.cTimeoutMultiplier = 8;                /* 8 x 1.28 s */
    p.hRadio = NULL;                         /* all radios */
    memset(&info, 0, sizeof info);
    info.dwSize = sizeof info;
    f = first(&p, &info);
    if (!f) {
        DWORD e = GetLastError();
        if (e == ERROR_INVALID_HANDLE)          /* 6: Windows has no usable radio */
            scan_error("the PC's Bluetooth is off or not available (error %lu): switch it on in Windows "
                       "Settings > Bluetooth & devices; a Bluetooth dongle needs the Microsoft driver", 6);
        else if (e != ERROR_NO_MORE_ITEMS)
            scan_error("Bluetooth device search failed (error %lu)", (unsigned long)e);
        else if (nl_verbose)
            fprintf(stderr, "bt: Bluetooth device search: nothing found\n");
        return n;
    }
    do {
        nl_addr a;
        from_bth(info.Address.ullLong, &a);
        if (nl_verbose) {
            char as[18], name[128];
            bt_format_addr(&a, as);
            name[0] = 0;
            WideCharToMultiByte(CP_UTF8, 0, info.szName, -1, name, (int)sizeof name, NULL, NULL);
            fprintf(stderr, "bt: found %s \"%s\" class 0x%06lx%s%s\n", as, name, (unsigned long)info.ulClassofDevice,
                    info.fAuthenticated ? " paired" : "", info.fRemembered ? " remembered" : "");
        }
        n = add_device(out, n, max, &a, info.szName, (unsigned)info.ulClassofDevice);
        info.dwSize = sizeof info;
    } while (n < max && next(f, &info));
    done(f);
    return n;
}

/* Winsock inquiry, as a second source (some stacks answer only here) */
static int scan_winsock(nl_device *out, int n, int max)
{
    WSAQUERYSETW qs;
    HANDLE h;
    union {
        WSAQUERYSETW q;
        char raw[8192];
    } buf;
    DWORD flags = LUP_CONTAINERS | LUP_RETURN_NAME | LUP_RETURN_ADDR;
    memset(&qs, 0, sizeof qs);
    qs.dwSize = sizeof qs;
    qs.dwNameSpace = NS_BTH;
    if (WSALookupServiceBeginW(&qs, flags, &h) != 0) {
        int e = WSAGetLastError();
        if (e != WSASERVICE_NOT_FOUND)
            scan_error("Winsock device search failed (error %lu)", (unsigned long)e);
        return n;
    }
    while (n < max) {
        DWORD len = sizeof buf;
        SOCKADDR_BTH *sa;
        nl_addr a;
        if (WSALookupServiceNextW(h, flags, &len, &buf.q) != 0)
            break;
        if (!buf.q.lpcsaBuffer)
            continue;
        sa = (SOCKADDR_BTH *)buf.q.lpcsaBuffer->RemoteAddr.lpSockaddr;
        from_bth(sa->btAddr, &a);
        if (nl_verbose) {
            char as[18];
            bt_format_addr(&a, as);
            fprintf(stderr, "bt: winsock found %s\n", as);
        }
        n = add_device(out, n, max, &a, buf.q.lpszServiceInstanceName, 0);
    }
    WSALookupServiceEnd(h);
    return n;
}

int bt_scan(nl_device *out, int max, char *err, size_t errlen)
{
    HANDLE radio = first_radio();
    double t0 = (double)GetTickCount64();
    int n;
    scan_errors[0] = 0;
    if (!radio) {
        snprintf(err, errlen, "no Bluetooth adapter found, or it is switched off: switch Bluetooth on in "
                              "Windows Settings > Bluetooth & devices");
        return -1;
    }
    CloseHandle(radio);
    n = scan_bthprops(out, 0, max);
    n = scan_winsock(out, n, max);
    if (nl_verbose)
        fprintf(stderr, "bt: search took %.1f s, %d device(s)\n", ((double)GetTickCount64() - t0) / 1000.0, n);
    if (n == 0 && scan_errors[0]) {
        snprintf(err, errlen, "%s", scan_errors);
        return -1;
    }
    return n;
}

static nl_socket connect_once(const nl_addr *a, enum nl_service svc, int *not_found, int *wsa, char *err,
                              size_t errlen)
{
    static const unsigned char opp[16] = { 0x00, 0x00, 0x11, 0x05, 0x00, 0x00, 0x10, 0x00,
                                           0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB };
    SOCKADDR_BTH sa;
    SOCKET s;
    *not_found = 0;
    s = socket(AF_BTH, SOCK_STREAM, BTHPROTO_RFCOMM);
    if (s == INVALID_SOCKET) {
        snprintf(err, errlen, "Bluetooth not available: %s", sock_error_text());
        return NL_BAD_SOCKET;
    }
    memset(&sa, 0, sizeof sa);
    sa.addressFamily = AF_BTH;
    sa.btAddr = to_bth(a);
    sa.serviceClassId = uuid_to_guid(svc == NL_SERVICE_AGENT ? NL_AGENT_UUID : opp);
    sa.port = 0;                            /* Windows looks the channel up by SDP */
    if (connect(s, (struct sockaddr *)&sa, sizeof sa) != 0) {
        int e = WSAGetLastError();
        *wsa = e;
        if (e == WSASERVICE_NOT_FOUND || e == WSAECONNREFUSED) {
            *not_found = 1;
            snprintf(err, errlen, svc == NL_SERVICE_AGENT ? "the ngage-link agent is not running on the phone"
                                                          : "the phone offers no OBEX Object Push service");
            snprintf(err + strlen(err), errlen - strlen(err), " [Windows error %d]", e);
        } else if (e == WSAETIMEDOUT || e == WSAEHOSTDOWN || e == WSAEHOSTUNREACH || e == WSAENETUNREACH) {
            snprintf(err, errlen, "N-Gage not reachable: is Bluetooth on and the phone within 10 m? "
                                  "[Windows error %d]", e);
        } else if (e == WSAEACCES) {
            snprintf(err, errlen, "the phone refused the connection: pair it first (ngage-link setup) "
                                  "[Windows error %d]", e);
        } else {
            snprintf(err, errlen, "cannot connect to the phone: %s [Windows error %d]", sock_error_text(), e);
        }
        if (nl_verbose)
            fprintf(stderr, "bt: connect to %s service failed, Winsock error %d\n",
                    svc == NL_SERVICE_AGENT ? "ngage-link" : "OBEX Object Push", e);
        closesocket(s);
        return NL_BAD_SOCKET;
    }
    return s;
}

/* The first connection after a pause often fails with "network unreachable"
 * (10051) or a timeout while the phone's or the PC's radio wakes up; a second
 * try a moment later goes through. */
nl_socket bt_connect(const nl_addr *a, enum nl_service svc, int *not_found, char *err, size_t errlen)
{
    int attempt;
    for (attempt = 1;; attempt++) {
        int wsa = 0;
        nl_socket s = connect_once(a, svc, not_found, &wsa, err, errlen);
        if (s != NL_BAD_SOCKET || *not_found || attempt == 4 ||
            (wsa != WSAENETUNREACH && wsa != WSAETIMEDOUT && wsa != WSAEHOSTDOWN && wsa != WSAEHOSTUNREACH))
            return s;
        if (nl_verbose)
            fprintf(stderr, "bt: attempt %d failed (Winsock error %d), trying again\n", attempt, wsa);
        Sleep(1500);
    }
}

static HANDLE first_radio(void)
{
    find_first_radio_fn find_first = (find_first_radio_fn)bth_proc("BluetoothFindFirstRadio");
    find_radio_close_fn find_close = (find_radio_close_fn)bth_proc("BluetoothFindRadioClose");
    BLUETOOTH_FIND_RADIO_PARAMS p;
    HANDLE radio = NULL;
    HBLUETOOTH_RADIO_FIND f;
    if (!find_first || !find_close)
        return NULL;
    p.dwSize = sizeof p;
    f = find_first(&p, &radio);
    if (f)
        find_close(f);
    return radio;
}

int bt_is_paired(const nl_addr *a)
{
    get_device_info_fn get_info = (get_device_info_fn)bth_proc("BluetoothGetDeviceInfo");
    BLUETOOTH_DEVICE_INFO info;
    HANDLE radio;
    int r = -1;
    if (!get_info)
        return -1;
    radio = first_radio();
    if (!radio)
        return -1;
    memset(&info, 0, sizeof info);
    info.dwSize = sizeof info;
    info.Address.ullLong = to_bth(a);
    if (get_info(radio, &info) == ERROR_SUCCESS)
        r = info.fAuthenticated ? 1 : 0;
    CloseHandle(radio);
    return r;
}

int bt_pair(const nl_addr *a, const char *name, char *err, size_t errlen)
{
    get_device_info_fn get_info = (get_device_info_fn)bth_proc("BluetoothGetDeviceInfo");
    authenticate_fn auth_pin = (authenticate_fn)bth_proc("BluetoothAuthenticateDevice");
    authenticate_ex_fn auth = (authenticate_ex_fn)bth_proc("BluetoothAuthenticateDeviceEx");
    BLUETOOTH_DEVICE_INFO info;
    HANDLE radio;
    DWORD r = ERROR_NOT_SUPPORTED;
    (void)name;
    if (!get_info || (!auth && !auth_pin) || !(radio = first_radio())) {
        snprintf(err, errlen, "cannot start pairing: add the N-Gage in Windows Settings > Bluetooth & devices, "
                              "then run ngage-link setup again");
        return -1;
    }
    memset(&info, 0, sizeof info);
    info.dwSize = sizeof info;
    info.Address.ullLong = to_bth(a);
    get_info(radio, &info);
    if (auth_pin) {
        /* The N-Gage pairs with a passcode (Bluetooth 1.1).  ngage-link picks it, so it is only
         * typed once, on the phone; no Windows dialog. */
        wchar_t pin[8];
        unsigned code = 1000 + (unsigned)((GetTickCount64() ^ (ULONGLONG)GetCurrentProcessId() * 7919u) % 9000u);
        swprintf(pin, 8, L"%u", code);
        printf("Pairing: when the N-Gage asks for a passcode, enter %u and press OK.\n", code);
        fflush(stdout);
        r = auth_pin(NULL, radio, &info, pin, (ULONG)wcslen(pin));
        if (nl_verbose)
            fprintf(stderr, "bt: BluetoothAuthenticateDevice: %lu\n", (unsigned long)r);
    }
    if (r != ERROR_SUCCESS && bt_is_paired(a) != 1 && auth) {
        /* fallback: the Windows pairing dialog; the phone asks for the same passcode */
        printf("Pairing: Windows asks for a passcode now; enter the same number on the PC and the phone.\n");
        fflush(stdout);
        info.dwSize = sizeof info;
        r = auth(NULL, radio, &info, NULL, 0);
    }
    CloseHandle(radio);
    if (r != ERROR_SUCCESS && bt_is_paired(a) != 1) {
        snprintf(err, errlen, "pairing did not complete (error %lu): add the N-Gage in Windows Settings > "
                              "Bluetooth & devices, then run ngage-link setup again", (unsigned long)r);
        return -1;
    }
    return 0;
}
#endif
