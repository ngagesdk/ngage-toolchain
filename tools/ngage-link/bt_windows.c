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

int bt_scan(nl_device *out, int max, char *err, size_t errlen)
{
    WSAQUERYSETW qs;
    HANDLE h;
    union {
        WSAQUERYSETW q;
        char raw[8192];
    } buf;
    int n = 0;
    DWORD flags = LUP_CONTAINERS | LUP_FLUSHCACHE | LUP_RETURN_NAME | LUP_RETURN_ADDR;
    memset(&qs, 0, sizeof qs);
    qs.dwSize = sizeof qs;
    qs.dwNameSpace = NS_BTH;
    if (WSALookupServiceBeginW(&qs, flags, &h) != 0) {
        int e = WSAGetLastError();
        if (e == WSASERVICE_NOT_FOUND)
            return 0;                       /* nothing found */
        snprintf(err, errlen, "device search failed: %s", sock_error_text());
        return -1;
    }
    while (n < max) {
        DWORD len = sizeof buf;
        SOCKADDR_BTH *sa;
        if (WSALookupServiceNextW(h, flags, &len, &buf.q) != 0)
            break;
        if (!buf.q.lpcsaBuffer)
            continue;
        sa = (SOCKADDR_BTH *)buf.q.lpcsaBuffer->RemoteAddr.lpSockaddr;
        from_bth(sa->btAddr, &out[n].addr);
        out[n].cod = 0;
        out[n].name[0] = 0;
        if (buf.q.lpszServiceInstanceName)
            WideCharToMultiByte(CP_UTF8, 0, buf.q.lpszServiceInstanceName, -1, out[n].name,
                                (int)sizeof out[n].name, NULL, NULL);
        n++;
    }
    WSALookupServiceEnd(h);
    return n;
}

nl_socket bt_connect(const nl_addr *a, enum nl_service svc, int *not_found, char *err, size_t errlen)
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
        if (e == WSASERVICE_NOT_FOUND || e == WSAECONNREFUSED) {
            *not_found = 1;
            snprintf(err, errlen, svc == NL_SERVICE_AGENT ? "the ngage-link agent is not running on the phone"
                                                          : "the phone offers no OBEX Object Push service");
        } else if (e == WSAETIMEDOUT || e == WSAEHOSTDOWN || e == WSAEHOSTUNREACH || e == WSAENETUNREACH) {
            snprintf(err, errlen, "N-Gage not reachable: is Bluetooth on and the phone within 10 m?");
        } else if (e == WSAEACCES) {
            snprintf(err, errlen, "the phone refused the connection: pair it first (ngage-link setup)");
        } else {
            snprintf(err, errlen, "cannot connect to the phone: %s", sock_error_text());
        }
        closesocket(s);
        return NL_BAD_SOCKET;
    }
    return s;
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
    authenticate_ex_fn auth = (authenticate_ex_fn)bth_proc("BluetoothAuthenticateDeviceEx");
    BLUETOOTH_DEVICE_INFO info;
    HANDLE radio;
    DWORD r;
    (void)name;
    if (!get_info || !auth || !(radio = first_radio())) {
        snprintf(err, errlen, "cannot start pairing: add the N-Gage in Windows Settings > Bluetooth & devices, "
                              "then run ngage-link setup again");
        return -1;
    }
    memset(&info, 0, sizeof info);
    info.dwSize = sizeof info;
    info.Address.ullLong = to_bth(a);
    get_info(radio, &info);
    /* shows the Windows pairing dialog; the phone asks for the same passcode */
    r = auth(NULL, radio, &info, NULL, 0);
    CloseHandle(radio);
    if (r != ERROR_SUCCESS && bt_is_paired(a) != 1) {
        snprintf(err, errlen, "pairing did not complete (error %lu): add the N-Gage in Windows Settings > "
                              "Bluetooth & devices, then run ngage-link setup again", (unsigned long)r);
        return -1;
    }
    return 0;
}
#endif
