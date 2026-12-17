// probe.c - NetPick self-test: checks connect / dynamic connect / ConnectEx / sendto / bind hooks.
// usage: probe.exe <expected_local_ip> <dest_ip> <dest_port>
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const GUID k_connectex = {0x25a207b9, 0xddf3, 0x4660, {0x8e, 0xe9, 0x76, 0xe5, 0x8c, 0x74, 0x06, 0x3e}};
typedef BOOL (WSAAPI *pConnectEx)(SOCKET, const struct sockaddr *, int, PVOID, DWORD, LPDWORD, LPWSAOVERLAPPED);
typedef int (WSAAPI *pconnect)(SOCKET, const struct sockaddr *, int);

static int check_local(SOCKET s, const char *expected, const char *label)
{
    struct sockaddr_in l;
    int len = sizeof(l), pass;
    char ip[64] = "?";
    if (getsockname(s, (struct sockaddr *)&l, &len) == 0)
        inet_ntop(AF_INET, &l.sin_addr, ip, sizeof(ip));
    pass = strcmp(ip, expected) == 0;
    printf("%-24s local=%-16s %s\n", label, ip, pass ? "PASS" : "FAIL");
    fflush(stdout);
    return pass;
}

int main(int argc, char **argv)
{
    const char *expected, *dest;
    int port, all = 1;
    WSADATA wsa;
    struct sockaddr_in dst;
    if (argc < 4) { printf("usage: probe.exe <expected_ip> <dest_ip> <dest_port>\n"); return 2; }
    expected = argv[1]; dest = argv[2]; port = atoi(argv[3]);
    printf("expected=[%s] dest=[%s] port=%d\n", expected, dest, port);
    WSAStartup(MAKEWORD(2, 2), &wsa);
    {
        const char *sl = getenv("PROBE_SLEEP");
        if (sl) Sleep((DWORD)atoi(sl));
    }
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons((u_short)port);
    inet_pton(AF_INET, dest, &dst.sin_addr);

    {   /* 1: normal connect (IAT hook) */
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        connect(s, (struct sockaddr *)&dst, sizeof(dst));
        all &= check_local(s, expected, "connect()");
        closesocket(s);
    }
    {   /* 2: dynamic GetProcAddress connect (EAT hook) */
        HMODULE h = GetModuleHandleA("ws2_32.dll");
        pconnect dyn = (pconnect)GetProcAddress(h, "connect");
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (dyn) dyn(s, (struct sockaddr *)&dst, sizeof(dst));
        all &= check_local(s, expected, "GetProcAddress connect");
        closesocket(s);
    }
    {   /* 3: ConnectEx via WSAIoctl (Chromium/libuv path) */
        SOCKET s = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0, WSA_FLAG_OVERLAPPED);
        pConnectEx ce = NULL;
        DWORD bytes = 0;
        GUID g = k_connectex;
        int rc = WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER, &g, sizeof(g),
                          &ce, sizeof(ce), &bytes, NULL, NULL);
        if (rc == 0 && ce) {
            WSAEVENT ev = WSACreateEvent();
            WSAOVERLAPPED ov;
            DWORD sent = 0;
            BOOL ok;
            memset(&ov, 0, sizeof(ov));
            ov.hEvent = ev;
            ok = ce(s, (struct sockaddr *)&dst, sizeof(dst), NULL, 0, &sent, &ov);
            if (!ok && WSAGetLastError() == WSA_IO_PENDING) WaitForSingleObject(ev, 3000);
            WSACloseEvent(ev);
            all &= check_local(s, expected, "ConnectEx");
        } else {
            printf("%-24s WSAIoctl failed (%d) FAIL\n", "ConnectEx", WSAGetLastError());
            all = 0;
        }
        closesocket(s);
    }
    {   /* 4: UDP sendto */
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        struct sockaddr_in u;
        char msg[4] = "hi";
        memset(&u, 0, sizeof(u));
        u.sin_family = AF_INET;
        u.sin_port = htons(9);
        inet_pton(AF_INET, dest, &u.sin_addr);
        sendto(s, msg, 2, 0, (struct sockaddr *)&u, sizeof(u));
        all &= check_local(s, expected, "UDP sendto");
        closesocket(s);
    }
    {   /* 5: bind(0.0.0.0:0) then connect */
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        struct sockaddr_in any;
        memset(&any, 0, sizeof(any));
        any.sin_family = AF_INET;
        bind(s, (struct sockaddr *)&any, sizeof(any));
        connect(s, (struct sockaddr *)&dst, sizeof(dst));
        all &= check_local(s, expected, "bind(0:0)+connect");
        closesocket(s);
    }
    WSACleanup();
    printf(all ? "RESULT: ALL PASS\n" : "RESULT: SOME FAIL\n");
    return all ? 0 : 1;
}
