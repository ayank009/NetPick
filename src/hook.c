// hook.c - NetPickHook: binds sockets in this process to the chosen interface IP
// before connect/sendto, so the OS routes that app out of the selected adapter.
// target: Windows x64 / x86. No static ws2_32 import (resolved at runtime).
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

static void hlog(const char *fmt, ...)
{
    static volatile LONG enabled = -1;
    wchar_t tmp[MAX_PATH], path[MAX_PATH];
    HANDLE h;
    char buf[512];
    va_list ap;
    int n;
    LONG e = enabled;
    if (e == 2) return;
    if (e == -1) {
        int on = 0;
        if (GetEnvironmentVariableW(L"TEMP", tmp, MAX_PATH)) {
            swprintf(path, MAX_PATH, L"%ls\\netpick.debug", tmp);
            if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) on = 1;
        }
        e = on ? 1 : 2;
        InterlockedExchange(&enabled, e);
    }
    if (e != 1) return;
    if (!GetEnvironmentVariableW(L"TEMP", tmp, MAX_PATH)) return;
    swprintf(path, MAX_PATH, L"%ls\\netpick_hook.log", tmp);
    h = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) { DWORD wr; WriteFile(h, buf, (DWORD)n, &wr, NULL); }
    CloseHandle(h);
}

/* ---------- ws2_32 function pointers (resolved at runtime) ---------- */
typedef int    (WSAAPI *p_connect)(SOCKET, const struct sockaddr *, int);
typedef int    (WSAAPI *p_WSAConnect)(SOCKET, const struct sockaddr *, int, LPWSABUF, LPWSABUF, LPQOS, LPQOS);
typedef int    (WSAAPI *p_sendto)(SOCKET, const char *, int, int, const struct sockaddr *, int);
typedef int    (WSAAPI *p_WSASendTo)(SOCKET, LPWSABUF, DWORD, LPDWORD, DWORD, const struct sockaddr *, int, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
typedef int    (WSAAPI *p_WSASendMsg)(SOCKET, LPWSAMSG, DWORD, LPDWORD, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
typedef int    (WSAAPI *p_WSAIoctl)(SOCKET, DWORD, LPVOID, DWORD, LPVOID, DWORD, LPDWORD, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
typedef int    (WSAAPI *p_getsockname)(SOCKET, struct sockaddr *, int *);
typedef int    (WSAAPI *p_bind)(SOCKET, const struct sockaddr *, int);
typedef BOOL   (WSAAPI *p_ConnectEx)(SOCKET, const struct sockaddr *, int, PVOID, DWORD, LPDWORD, LPWSAOVERLAPPED);
typedef SOCKET (WSAAPI *p_socket)(int, int, int);
typedef int    (WSAAPI *p_closesocket)(SOCKET);
typedef int    (WSAAPI *p_inet_pton)(int, const char *, void *);
typedef void   (WSAAPI *p_setlasterror)(int);

static p_connect     g_connect;
static p_WSAConnect  g_WSAConnect;
static p_sendto      g_sendto;
static p_WSASendTo   g_WSASendTo;
static p_WSASendMsg  g_WSASendMsg;
static p_WSAIoctl    g_WSAIoctl;
static p_getsockname g_getsockname;
static p_bind        g_bind;
static p_ConnectEx   g_ConnectEx;
static p_socket      g_socket;
static p_closesocket g_closesocket;
static p_inet_pton   g_inet_pton;
static p_setlasterror g_setlasterror;
typedef int (WSAAPI *p_getlasterror)(void);
static p_getlasterror g_getlasterror;

static unsigned long my_ntohl(unsigned long x)
{
    return ((x & 0xFFUL) << 24) | ((x & 0xFF00UL) << 8) | ((x >> 8) & 0xFF00UL) | ((x >> 24) & 0xFFUL);
}
static void set_wsa_error(int e) { if (g_setlasterror) g_setlasterror(e); }

static struct sockaddr_in  g_bind4;
static struct sockaddr_in6 g_bind6;
static volatile LONG g_have4 = 0;
static volatile LONG g_have6 = 0;
static volatile LONG g_inited = 0;

/* WSAID_CONNECTEX {25a207b9-ddf3-4660-8ee9-76e58c74063e} */
static const GUID k_connectex = {0x25a207b9, 0xddf3, 0x4660, {0x8e, 0xe9, 0x76, 0xe5, 0x8c, 0x74, 0x06, 0x3e}};

/* ---------- tiny IPv4 parser fallback ---------- */
static int parse_v4(const char *s, unsigned long *out)
{
    unsigned long parts[4]; int n = 0; const char *p = s;
    while (n < 4) {
        if (*p < '0' || *p > '9') return 0;
        unsigned long v = 0; int digits = 0;
        while (*p >= '0' && *p <= '9' && digits < 3) { v = v * 10 + (*p - '0'); p++; digits++; }
        if (v > 255) return 0;
        parts[n++] = v;
        if (n < 4) { if (*p != '.') return 0; p++; }
    }
    if (*p != 0) return 0;
    *out = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
    return 1;
}

/* ---------- read IP config from Local\NetPickCfg_<pid> ---------- */
static void load_config(void)
{
    wchar_t name[80];
    swprintf(name, 80, L"Local\\NetPickCfg_%lu", (unsigned long)GetCurrentProcessId());
    HANDLE h = OpenFileMappingW(FILE_MAP_READ, FALSE, name);
    hlog("load_config: pid=%lu handle=%p err=%lu\n", (unsigned long)GetCurrentProcessId(), h, GetLastError());
    if (!h) return;
    const wchar_t *view = (const wchar_t *)MapViewOfFile(h, FILE_MAP_READ, 0, 0, 512);
    if (view) {
        const wchar_t *ip4 = view;
        const wchar_t *ip6 = view + 64;
        char a4[64]; int i;
        for (i = 0; i < 63 && ip4[i]; i++) a4[i] = (char)ip4[i];
        a4[i] = 0;
        struct in_addr in4;
        if (a4[0]) {
            if (g_inet_pton && g_inet_pton(AF_INET, a4, &in4) == 1) {
                g_bind4.sin_family = AF_INET; g_bind4.sin_port = 0; g_bind4.sin_addr = in4;
                InterlockedExchange(&g_have4, 1);
            } else {
                unsigned long host = 0;
                if (parse_v4(a4, &host)) {
                    g_bind4.sin_family = AF_INET; g_bind4.sin_port = 0;
                    g_bind4.sin_addr.s_addr = my_ntohl(host);
                    InterlockedExchange(&g_have4, 1);
                }
            }
        } else InterlockedExchange(&g_have4, 0);
        char a6[128];
        for (i = 0; i < 127 && ip6[i]; i++) a6[i] = (char)ip6[i];
        a6[i] = 0;
        if (a6[0] && g_inet_pton && g_inet_pton(AF_INET6, a6, &g_bind6.sin6_addr) == 1) {
            g_bind6.sin6_family = AF_INET6; g_bind6.sin6_port = 0;
            InterlockedExchange(&g_have6, 1);
        } else InterlockedExchange(&g_have6, 0);
        hlog("load_config: ip4='%s' have4=%ld have6=%ld\n", a4, (long)g_have4, (long)g_have6);
        UnmapViewOfFile(view);
    }
    CloseHandle(h);
}

/* ---------- v6 helpers on Windows in6_addr ---------- */
static int v6_unspec(const struct in6_addr *a)
{
    int i; for (i = 0; i < 16; i++) if (a->u.Byte[i]) return 0; return 1;
}
static int v6_loopback(const struct in6_addr *a)
{
    int i; for (i = 0; i < 15; i++) if (a->u.Byte[i]) return 0; return a->u.Byte[15] == 1;
}
static int v6_v4mapped(const struct in6_addr *a)
{
    int i; for (i = 0; i < 10; i++) if (a->u.Byte[i]) return 0;
    return a->u.Byte[10] == 0xFF && a->u.Byte[11] == 0xFF;
}

static int sock_is_unbound(SOCKET s)
{
    struct sockaddr_storage local; int len = sizeof(local);
    memset(&local, 0, sizeof(local));
    if (!g_getsockname || g_getsockname(s, (struct sockaddr *)&local, &len) == SOCKET_ERROR)
        return 1; /* unbound / not inspectable -> try bind */
    if (local.ss_family == AF_INET) {
        const struct sockaddr_in *l = (const struct sockaddr_in *)&local;
        return l->sin_port == 0 && l->sin_addr.s_addr == 0;
    }
    if (local.ss_family == AF_INET6) {
        const struct sockaddr_in6 *l = (const struct sockaddr_in6 *)&local;
        return l->sin6_port == 0 && v6_unspec(&l->sin6_addr);
    }
    return 0;
}

static void try_bind4(SOCKET s)
{
    int r;
    if (!g_bind || !g_have4) { hlog("try_bind4: skip bind=%p have4=%ld\n", (void *)g_bind, (long)g_have4); return; }
    if (sock_is_unbound(s)) {
        r = g_bind(s, (const struct sockaddr *)&g_bind4, sizeof(g_bind4));
        hlog("try_bind4: bind r=%d err=%d\n", r, g_getlasterror ? g_getlasterror() : -1);
    } else hlog("try_bind4: socket already bound\n");
}
static void try_bind6(SOCKET s)
{
    if (!g_bind || !g_have6) return;
    if (sock_is_unbound(s)) g_bind(s, (const struct sockaddr *)&g_bind6, sizeof(g_bind6));
}
static void try_bind_v4mapped(SOCKET s)
{
    if (!g_bind || !g_have4) return;
    if (!sock_is_unbound(s)) return;
    struct sockaddr_in6 m; memset(&m, 0, sizeof(m));
    m.sin6_family = AF_INET6;
    m.sin6_addr.u.Byte[10] = 0xFF; m.sin6_addr.u.Byte[11] = 0xFF;
    memcpy(m.sin6_addr.u.Byte + 12, &g_bind4.sin_addr, 4);
    g_bind(s, (const struct sockaddr *)&m, sizeof(m));
}

/* returns 0 = proceed, -1 = force fail (v6 leak guard when adapter has v4 only) */
static int pre_send(SOCKET s, const struct sockaddr *dst, int dstlen)
{
    if (!dst) return 0;
    if (dst->sa_family == AF_INET) {
        if (dstlen < (int)sizeof(struct sockaddr_in)) return 0;
        const struct sockaddr_in *d = (const struct sockaddr_in *)dst;
        unsigned long a = my_ntohl(d->sin_addr.s_addr);
        if (a == 0 || (a >> 24) == 127) return 0;
        if (g_have4) try_bind4(s);
        return 0;
    }
    if (dst->sa_family == AF_INET6) {
        if (dstlen < (int)sizeof(struct sockaddr_in6)) return 0;
        const struct sockaddr_in6 *d = (const struct sockaddr_in6 *)dst;
        if (v6_loopback(&d->sin6_addr)) return 0;
        if (v6_v4mapped(&d->sin6_addr)) {
            if (d->sin6_addr.u.Byte[12] == 127) return 0;
            if (g_have4) try_bind_v4mapped(s);
            else if (g_have6) try_bind6(s);
            return 0;
        }
        if (g_have6) { try_bind6(s); return 0; }
        if (g_have4) return -1; /* no v6 on chosen adapter -> force v4 fallback */
        return 0;
    }
    return 0;
}

/* ---------- hook functions ---------- */
static int WSAAPI Hook_connect(SOCKET s, const struct sockaddr *name, int namelen)
{
    int r;
    hlog("Hook_connect: s=%llu fam=%d have4=%ld have6=%ld dst=%08x:%d\n",
         (unsigned long long)s, name ? (int)name->sa_family : -1, (long)g_have4, (long)g_have6,
         (name && name->sa_family == AF_INET) ? (unsigned)my_ntohl(((const struct sockaddr_in *)name)->sin_addr.s_addr) : 0,
         (name && name->sa_family == AF_INET) ? (int)((my_ntohl(((const struct sockaddr_in *)name)->sin_port)) >> 16) : 0);
    if (pre_send(s, name, namelen) < 0) { set_wsa_error(WSAENETUNREACH); return SOCKET_ERROR; }
    r = g_connect(s, name, namelen);
    hlog("Hook_connect: ret=%d err=%d\n", r, g_getlasterror ? g_getlasterror() : -1);
    return r;
}
static int WSAAPI Hook_WSAConnect(SOCKET s, const struct sockaddr *name, int namelen,
                                  LPWSABUF cdata, LPWSABUF cdata2, LPQOS qos, LPQOS qos2)
{
    if (pre_send(s, name, namelen) < 0) { set_wsa_error(WSAENETUNREACH); return SOCKET_ERROR; }
    return g_WSAConnect(s, name, namelen, cdata, cdata2, qos, qos2);
}
static int WSAAPI Hook_sendto(SOCKET s, const char *buf, int len, int flags,
                              const struct sockaddr *to, int tolen)
{
    hlog("Hook_sendto: s=%llu fam=%d\n", (unsigned long long)s, to ? (int)to->sa_family : -1);
    if (pre_send(s, to, tolen) < 0) { set_wsa_error(WSAENETUNREACH); return SOCKET_ERROR; }
    return g_sendto(s, buf, len, flags, to, tolen);
}
static int WSAAPI Hook_WSASendTo(SOCKET s, LPWSABUF bufs, DWORD count, LPDWORD sent,
                                 DWORD flags, const struct sockaddr *to, int tolen,
                                 LPWSAOVERLAPPED ov, LPWSAOVERLAPPED_COMPLETION_ROUTINE cr)
{
    if (pre_send(s, to, tolen) < 0) { set_wsa_error(WSAENETUNREACH); return SOCKET_ERROR; }
    return g_WSASendTo(s, bufs, count, sent, flags, to, tolen, ov, cr);
}
static int WSAAPI Hook_WSASendMsg(SOCKET s, LPWSAMSG msg, DWORD flags, LPDWORD sent,
                                  LPWSAOVERLAPPED ov, LPWSAOVERLAPPED_COMPLETION_ROUTINE cr)
{
    if (msg && msg->name) {
        if (pre_send(s, msg->name, (int)msg->namelen) < 0) {
            set_wsa_error(WSAENETUNREACH); return SOCKET_ERROR;
        }
    }
    return g_WSASendMsg(s, msg, flags, sent, ov, cr);
}
static BOOL WSAAPI Hook_ConnectEx(SOCKET s, const struct sockaddr *name, int namelen,
                                  PVOID sendbuf, DWORD sendlen, LPDWORD sent, LPWSAOVERLAPPED ov)
{
    hlog("Hook_ConnectEx: s=%llu fam=%d\n", (unsigned long long)s, name ? (int)name->sa_family : -1);
    if (pre_send(s, name, namelen) < 0) { set_wsa_error(WSAENETUNREACH); return FALSE; }
    return g_ConnectEx(s, name, namelen, sendbuf, sendlen, sent, ov);
}
static int WSAAPI Hook_bind(SOCKET s, const struct sockaddr *name, int namelen)
{
    hlog("Hook_bind: s=%llu fam=%d\n", (unsigned long long)s, name ? (int)name->sa_family : -1);
    if (name) {
        if (name->sa_family == AF_INET && namelen >= (int)sizeof(struct sockaddr_in) && g_have4) {
            const struct sockaddr_in *a = (const struct sockaddr_in *)name;
            if (a->sin_addr.s_addr == 0 && a->sin_port == 0)
                return g_bind(s, (const struct sockaddr *)&g_bind4, sizeof(g_bind4));
        } else if (name->sa_family == AF_INET6 && namelen >= (int)sizeof(struct sockaddr_in6) && g_have6) {
            const struct sockaddr_in6 *a = (const struct sockaddr_in6 *)name;
            if (v6_unspec(&a->sin6_addr) && a->sin6_port == 0)
                return g_bind(s, (const struct sockaddr *)&g_bind6, sizeof(g_bind6));
        }
    }
    return g_bind(s, name, namelen);
}
static int WSAAPI Hook_WSAIoctl(SOCKET s, DWORD code, LPVOID inbuf, DWORD inlen,
                                LPVOID outbuf, DWORD outlen, LPDWORD ret,
                                LPWSAOVERLAPPED ov, LPWSAOVERLAPPED_COMPLETION_ROUTINE cr)
{
    if (code == SIO_GET_EXTENSION_FUNCTION_POINTER && inbuf && inlen >= sizeof(GUID) &&
        outbuf && outlen >= sizeof(void *) && g_ConnectEx) {
        if (memcmp(inbuf, &k_connectex, sizeof(GUID)) == 0) {
            void *p = (void *)Hook_ConnectEx;
            memcpy(outbuf, &p, sizeof(void *));
            if (ret) *ret = (DWORD)sizeof(void *);
            return 0;
        }
    }
    return g_WSAIoctl(s, code, inbuf, inlen, outbuf, outlen, ret, ov, cr);
}

/* ---------- hook table ---------- */
typedef struct { const char *name; void *hook; } HookEnt;
static HookEnt g_hooks[] = {
    {"connect",    (void *)Hook_connect},
    {"WSAConnect", (void *)Hook_WSAConnect},
    {"sendto",     (void *)Hook_sendto},
    {"WSASendTo",  (void *)Hook_WSASendTo},
    {"WSASendMsg", (void *)Hook_WSASendMsg},
    {"WSAIoctl",   (void *)Hook_WSAIoctl},
    {"bind",       (void *)Hook_bind},
};
#define NHOOKS ((int)(sizeof(g_hooks) / sizeof(g_hooks[0])))

/* ---------- IAT patch across all loaded modules ---------- */
typedef BOOL (WINAPI *PFN_K32EnumProcessModulesEx)(HANDLE, HMODULE *, DWORD, LPDWORD, DWORD);
typedef BOOL (WINAPI *PFN_K32EnumProcessModules)(HANDLE, HMODULE *, DWORD, LPDWORD);

#ifndef LIST_MODULES_ALL
#define LIST_MODULES_ALL 0x03
#endif

static int name_starts_ws2(const char *s)
{
    const char *t = "ws2_32"; int i;
    for (i = 0; t[i]; i++) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c != t[i]) return 0;
    }
    return 1;
}

static int patch_iat_in_module(HMODULE mod)
{
    BYTE *base = (BYTE *)mod;
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    int patched = 0;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir->VirtualAddress || !dir->Size) return 0;
    IMAGE_IMPORT_DESCRIPTOR *imp = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir->VirtualAddress);
    for (; imp->Name; imp++) {
        const char *dll = (const char *)(base + imp->Name);
        if (!name_starts_ws2(dll)) continue;
        if (!imp->FirstThunk) continue;
        IMAGE_THUNK_DATA *oft = (IMAGE_THUNK_DATA *)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        IMAGE_THUNK_DATA *ft = (IMAGE_THUNK_DATA *)(base + imp->FirstThunk);
        DWORD i;
        for (i = 0; oft[i].u1.AddressOfData; i++) {
            int h;
            if (IMAGE_SNAP_BY_ORDINAL(oft[i].u1.Ordinal)) continue;
            IMAGE_IMPORT_BY_NAME *ibn = (IMAGE_IMPORT_BY_NAME *)(base + (DWORD)oft[i].u1.AddressOfData);
            const char *fname = (const char *)ibn->Name;
            for (h = 0; h < NHOOKS; h++) {
                if (strcmp(fname, g_hooks[h].name) == 0) {
                    void **slot = (void **)&ft[i].u1.Function;
                    DWORD oldp;
                    if (VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &oldp)) {
                        hlog("iat slot: %s old=%p -> hook=%p\n", fname, *slot, g_hooks[h].hook);
                        *slot = g_hooks[h].hook;
                        VirtualProtect(slot, sizeof(void *), oldp, &oldp);
                        patched++;
                    }
                    break;
                }
            }
        }
    }
    return patched;
}

static void patch_iat_all(void)
{
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    PFN_K32EnumProcessModulesEx pEx = (PFN_K32EnumProcessModulesEx)GetProcAddress(k32, "K32EnumProcessModulesEx");
    PFN_K32EnumProcessModules pPlain = (PFN_K32EnumProcessModules)GetProcAddress(k32, "K32EnumProcessModules");
    HMODULE mods[1024];
    DWORD needed = 0, i, count;
    BOOL ok = FALSE;
    if (pEx) ok = pEx(GetCurrentProcess(), mods, sizeof(mods), &needed, LIST_MODULES_ALL);
    else if (pPlain) ok = pPlain(GetCurrentProcess(), mods, sizeof(mods), &needed);
    if (!ok || needed == 0) { hlog("patch_iat_all: enum fail ok=%d needed=%lu\n", (int)ok, (unsigned long)needed); return; }
    count = needed / (DWORD)sizeof(HMODULE);
    if (count > 1024) count = 1024;
    hlog("patch_iat_all: modules=%lu\n", (unsigned long)count);
    for (i = 0; i < count; i++) {
        int pc = patch_iat_in_module(mods[i]);
        if (pc > 0) {
            wchar_t fn[MAX_PATH];
            char nb[MAX_PATH];
            DWORD k;
            if (!GetModuleFileNameW(mods[i], fn, MAX_PATH)) fn[0] = 0;
            for (k = 0; k < MAX_PATH - 1 && fn[k]; k++) nb[k] = (char)fn[k];
            nb[k] = 0;
            hlog("iat patched %d slot(s) in %s\n", pc, nb);
        }
    }
}

/* ---------- EAT patch on ws2_32 (catches GetProcAddress + late imports) ---------- */
static void *g_used_caves[32];
static int g_used_cave_count;
static BYTE *g_near_page;
static int g_near_used;

static BYTE *find_cave16(HMODULE mod)
{
    BYTE *base = (BYTE *)mod;
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    WORD i;
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        BYTE *start; SIZE_T sz, off = 0;
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        start = base + sec->VirtualAddress;
        sz = sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData;
        while (off + 16 <= sz) {
            BYTE v = start[off];
            SIZE_T run = 0;
            if (v != 0xCC && v != 0x00) { off++; continue; }
            while (off + run < sz && start[off + run] == v) run++;
            if (run >= 16) {
                SIZE_T p = off;
                while (p + 16 <= off + run) {
                    BYTE *addr = start + p;
                    int used = 0, k;
                    for (k = 0; k < g_used_cave_count; k++)
                        if (g_used_caves[k] == addr) { used = 1; break; }
                    if (!used && g_used_cave_count < 32) {
                        g_used_caves[g_used_cave_count++] = addr;
                        return addr;
                    }
                    p += 16;
                }
            }
            off += run ? run : 1;
        }
    }
    return NULL;
}

static BYTE *alloc_stub_slot(HMODULE mod)
{
    BYTE *c = find_cave16(mod);
    if (c) return c;
    if (!g_near_page) {
        uintptr_t b = (uintptr_t)mod;
        uintptr_t off;
        for (off = 0x01000000; off < 0x70000000ULL; off += 0x00100000ULL) {
            uintptr_t addr = b + off;
#ifdef _WIN64
            if (addr > 0x7FFFFFFEFFFFULL) break;
#else
            if (addr > 0x7FFF0000ULL) break;
#endif
            void *p = VirtualAlloc((LPVOID)addr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
            if (p) { g_near_page = (BYTE *)p; break; }
        }
        if (!g_near_page) return NULL;
    }
    if (g_near_used >= 64) return NULL;
    return g_near_page + (g_near_used++) * 16;
}

static void write_stub(BYTE *slot, void *target)
{
    uintptr_t t = (uintptr_t)target;
#ifdef _WIN64
    slot[0] = 0x48; slot[1] = 0xB8;
    memcpy(slot + 2, &t, 8);
    slot[10] = 0xFF; slot[11] = 0xE0;
#else
    slot[0] = 0xB8;
    memcpy(slot + 1, &t, 4);
    slot[5] = 0xFF; slot[6] = 0xE0;
#endif
}

static void patch_export_table(HMODULE mod)
{
    BYTE *base = (BYTE *)mod;
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt;
    IMAGE_DATA_DIRECTORY *dir;
    IMAGE_EXPORT_DIRECTORY *ed;
    DWORD *names, *funcs;
    WORD *ords;
    int h;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;
    dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dir->VirtualAddress) return;
    ed = (IMAGE_EXPORT_DIRECTORY *)(base + dir->VirtualAddress);
    names = (DWORD *)(base + ed->AddressOfNames);
    ords = (WORD *)(base + ed->AddressOfNameOrdinals);
    funcs = (DWORD *)(base + ed->AddressOfFunctions);
    for (h = 0; h < NHOOKS; h++) {
        DWORD i;
        for (i = 0; i < ed->NumberOfNames; i++) {
            const char *nm = (const char *)(base + names[i]);
            WORD oi;
            BYTE *slot;
            DWORD oldp, rva;
            if (strcmp(nm, g_hooks[h].name) != 0) continue;
            oi = ords[i];
            if (oi >= ed->NumberOfFunctions) break;
            slot = alloc_stub_slot(mod);
            if (!slot) return;
            VirtualProtect(slot, 16, PAGE_EXECUTE_READWRITE, &oldp);
            write_stub(slot, g_hooks[h].hook);
            rva = (DWORD)(slot - base);
            if (VirtualProtect(&funcs[oi], 4, PAGE_READWRITE, &oldp)) {
                funcs[oi] = rva;
                VirtualProtect(&funcs[oi], 4, oldp, &oldp);
                hlog("eat patched %s slot=%p\n", g_hooks[h].name, (void *)slot);
            }
            break;
        }
    }
}

/* ---------- exported init (called by NetPick.exe via CreateRemoteThread) ---------- */
__declspec(dllexport) DWORD WINAPI NetPick_Init(LPVOID unused)
{
    HMODULE hWs2;
    (void)unused;
    hWs2 = GetModuleHandleW(L"ws2_32.dll");
    if (!hWs2) hWs2 = LoadLibraryW(L"ws2_32.dll");
    if (!hWs2) return 0;
    if (InterlockedCompareExchange(&g_inited, 1, 0) == 0) {
        g_connect     = (p_connect)GetProcAddress(hWs2, "connect");
        g_WSAConnect  = (p_WSAConnect)GetProcAddress(hWs2, "WSAConnect");
        g_sendto      = (p_sendto)GetProcAddress(hWs2, "sendto");
        g_WSASendTo   = (p_WSASendTo)GetProcAddress(hWs2, "WSASendTo");
        g_WSASendMsg  = (p_WSASendMsg)GetProcAddress(hWs2, "WSASendMsg");
        g_WSAIoctl    = (p_WSAIoctl)GetProcAddress(hWs2, "WSAIoctl");
        g_getsockname = (p_getsockname)GetProcAddress(hWs2, "getsockname");
        g_bind        = (p_bind)GetProcAddress(hWs2, "bind");
        g_socket      = (p_socket)GetProcAddress(hWs2, "socket");
        g_closesocket = (p_closesocket)GetProcAddress(hWs2, "closesocket");
        g_inet_pton   = (p_inet_pton)GetProcAddress(hWs2, "inet_pton");
        g_setlasterror = (p_setlasterror)GetProcAddress(hWs2, "WSASetLastError");
        g_getlasterror = (p_getlasterror)GetProcAddress(hWs2, "WSAGetLastError");
        hlog("init: ws2=%p connect=%p bind=%p getsockname=%p sendto=%p inet_pton=%p\n",
             (void *)hWs2, (void *)g_connect, (void *)g_bind, (void *)g_getsockname, (void *)g_sendto, (void *)g_inet_pton);
        if (!g_connect || !g_bind || !g_getsockname || !g_sendto) return 0;
        load_config();
        if (g_WSAIoctl && g_socket && g_closesocket) {
            SOCKET t = g_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (t != INVALID_SOCKET) {
                GUID g = k_connectex;
                DWORD bytes = 0;
                if (g_WSAIoctl(t, SIO_GET_EXTENSION_FUNCTION_POINTER, &g, sizeof(g),
                               &g_ConnectEx, sizeof(g_ConnectEx), &bytes, NULL, NULL) != 0)
                    g_ConnectEx = NULL;
                g_closesocket(t);
            }
        }
        patch_iat_all();
        patch_export_table(hWs2);
    } else {
        load_config();
    }
    return 1;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(inst);
    return TRUE;
}



