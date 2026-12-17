// netpick.c - NetPick: per-app network adapter binding for Windows.
// Build: zig cc -target x86_64-windows-gnu -O2 -o NetPick.exe src\netpick.c -lws2_32 -liphlpapi -lshell32 -ladvapi32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <tlhelp32.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

static int g_debug = 0;
static void dbg(const wchar_t *fmt, ...)
{
    va_list ap;
    if (!g_debug) return;
    va_start(ap, fmt);
    vwprintf(fmt, ap);
    va_end(ap);
    fflush(stdout);
}

static wchar_t g_exeDir[MAX_PATH];

static void init_exe_dir(void)
{
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, path, MAX_PATH);
    wchar_t *slash;
    if (n == 0) { wcscpy(g_exeDir, L"."); return; }
    slash = wcsrchr(path, L'\\');
    if (slash) *slash = 0;
    wcscpy(g_exeDir, path);
}

static wchar_t *trim_w(wchar_t *s)
{
    size_t n;
    while (*s && iswspace(*s)) s++;
    n = wcslen(s);
    while (n && iswspace(s[n - 1])) s[--n] = 0;
    return s;
}

static int contains_ci(const wchar_t *hay, const wchar_t *needle)
{
    size_t nl, i;
    const wchar_t *p;
    if (!needle || !*needle) return 1;
    nl = wcslen(needle);
    for (p = hay; *p; p++) {
        for (i = 0; i < nl && p[i]; i++)
            if (towlower(p[i]) != towlower(needle[i])) break;
        if (i == nl) return 1;
    }
    return 0;
}

/* ---------- adapters ---------- */
typedef struct {
    wchar_t name[128];
    wchar_t desc[256];
    DWORD ifIndex;
    BOOL up;
    wchar_t ip4[64];
    wchar_t ip6[64];
} Adapter;

static int enum_adapters(Adapter *out, int max)
{
    ULONG size = 32 * 1024;
    IP_ADAPTER_ADDRESSES *buf = NULL;
    ULONG rc = ERROR_BUFFER_OVERFLOW;
    int tries, n = 0;
    for (tries = 0; tries < 4; tries++) {
        buf = (IP_ADAPTER_ADDRESSES *)malloc(size);
        if (!buf) return 0;
        rc = GetAdaptersAddresses(AF_UNSPEC,
                GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                NULL, buf, &size);
        if (rc == NO_ERROR) break;
        free(buf); buf = NULL;
        if (rc != ERROR_BUFFER_OVERFLOW) return 0;
    }
    if (!buf) return 0;
    {
        IP_ADAPTER_ADDRESSES *a;
        for (a = buf; a && n < max; a = a->Next) {
            Adapter *ad;
            IP_ADAPTER_UNICAST_ADDRESS *u;
            if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            if (a->FriendlyName && wcsstr(a->FriendlyName, L"Loopback")) continue;
            ad = &out[n];
            memset(ad, 0, sizeof(*ad));
            if (a->FriendlyName) wcsncpy(ad->name, a->FriendlyName, 127);
            if (a->Description) wcsncpy(ad->desc, a->Description, 255);
            ad->ifIndex = a->IfIndex;
            ad->up = (a->OperStatus == IfOperStatusUp);
            for (u = a->FirstUnicastAddress; u; u = u->Next) {
                struct sockaddr *sa = u->Address.lpSockaddr;
                if (!sa) continue;
                if (sa->sa_family == AF_INET && !ad->ip4[0]) {
                    struct sockaddr_in *s4 = (struct sockaddr_in *)sa;
                    BYTE *b = (BYTE *)&s4->sin_addr;
                    if (b[0] == 169 && b[1] == 254) continue;
                    if (s4->sin_addr.s_addr == 0) continue;
                    InetNtopW(AF_INET, &s4->sin_addr, ad->ip4, 64);
                } else if (sa->sa_family == AF_INET6 && !ad->ip6[0]) {
                    struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)sa;
                    const BYTE *b = s6->sin6_addr.u.Byte;
                    if (b[0] == 0xfe && (b[1] & 0xc0) == 0x80) continue; /* link-local */
                    if (b[0] == 0xff) continue;                            /* multicast */
                    if (b[15] == 1) { int z = 1, k; for (k = 0; k < 15; k++) if (b[k]) { z = 0; break; } if (z) continue; }
                    InetNtopW(AF_INET6, &s6->sin6_addr, ad->ip6, 64);
                }
            }
            n++;
        }
    }
    free(buf);
    return n;
}

static int resolve_from_list(const Adapter *list, int n, const wchar_t *spec, Adapter *out)
{
    wchar_t buf[256];
    wchar_t *s;
    int i, fallback = -1;
    wcsncpy(buf, spec ? spec : L"", 255);
    buf[255] = 0;
    s = trim_w(buf);
    if (!*s) return 0;
    for (i = 0; i < n; i++)
        if (_wcsicmp(list[i].name, s) == 0) { *out = list[i]; return 1; }
    {
        wchar_t *end = NULL;
        unsigned long idx = wcstoul(s, &end, 10);
        if (end && *end == 0 && end != s) {
            for (i = 0; i < n; i++)
                if (list[i].ifIndex == (DWORD)idx) { *out = list[i]; return 1; }
        }
    }
    for (i = 0; i < n; i++) {
        if (list[i].ip4[0] && wcscmp(list[i].ip4, s) == 0) { *out = list[i]; return 1; }
        if (list[i].ip6[0] && _wcsicmp(list[i].ip6, s) == 0) { *out = list[i]; return 1; }
    }
    for (i = 0; i < n; i++) {
        if (contains_ci(list[i].name, s) || contains_ci(list[i].desc, s)) {
            if (list[i].up) { *out = list[i]; return 1; }
            if (fallback < 0) fallback = i;
        }
    }
    if (fallback >= 0) { *out = list[fallback]; return 1; }
    return 0;
}

static int resolve_adapter(const wchar_t *spec, Adapter *out)
{
    Adapter list[48];
    int n = enum_adapters(list, 48);
    return resolve_from_list(list, n, spec, out);
}

/* ---------- processes ---------- */
typedef struct { DWORD pid, ppid; wchar_t exe[64]; } ProcEnt;

static int snapshot_procs(ProcEnt *out, int max)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe;
    int n = 0;
    if (snap == INVALID_HANDLE_VALUE) return 0;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (n < max) {
                out[n].pid = pe.th32ProcessID;
                out[n].ppid = pe.th32ParentProcessID;
                wcsncpy(out[n].exe, pe.szExeFile, 63);
                out[n].exe[63] = 0;
                n++;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return n;
}

static int wild_match(const wchar_t *pat, const wchar_t *s)
{
    const wchar_t *p = pat, *ss = s, *star = NULL, *ss_tmp = NULL;
    while (*ss) {
        if (*p == L'*') { star = p++; ss_tmp = ss; }
        else if (*p && towlower(*p) == towlower(*ss)) { p++; ss++; }
        else if (star) { p = star + 1; ss = ++ss_tmp; }
        else return 0;
    }
    while (*p == L'*') p++;
    return *p == 0;
}

/* ---------- remote module / export lookup (same + cross bitness) ---------- */
typedef BOOL (WINAPI *PFN_EnumModsEx)(HANDLE, HMODULE *, DWORD, LPDWORD, DWORD);
typedef DWORD (WINAPI *PFN_ModBaseNameW)(HANDLE, HMODULE, LPWSTR, DWORD);
#ifndef LIST_MODULES_ALL
#define LIST_MODULES_ALL 0x03
#endif

static PFN_EnumModsEx p_enum_mods_ex;
static PFN_ModBaseNameW p_mod_base_name;

static void init_psapi(void)
{
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    p_enum_mods_ex = (PFN_EnumModsEx)GetProcAddress(k32, "K32EnumProcessModulesEx");
    p_mod_base_name = (PFN_ModBaseNameW)GetProcAddress(k32, "K32GetModuleBaseNameW");
    if (!p_enum_mods_ex || !p_mod_base_name) {
        HMODULE ps = LoadLibraryW(L"psapi.dll");
        if (ps) {
            if (!p_enum_mods_ex) p_enum_mods_ex = (PFN_EnumModsEx)GetProcAddress(ps, "EnumProcessModulesEx");
            if (!p_mod_base_name) p_mod_base_name = (PFN_ModBaseNameW)GetProcAddress(ps, "GetModuleBaseNameW");
        }
    }
}

static void strip_dll(wchar_t *s)
{
    size_t n = wcslen(s);
    if (n > 4 && _wcsicmp(s + n - 4, L".dll") == 0) s[n - 4] = 0;
}

static BOOL module_name_eq(const wchar_t *a, const wchar_t *b)
{
    wchar_t x[260], y[260];
    wcsncpy(x, a, 259); x[259] = 0;
    wcsncpy(y, b, 259); y[259] = 0;
    strip_dll(x); strip_dll(y);
    return _wcsicmp(x, y) == 0;
}

static BOOL find_module_base(HANDLE hProc, const wchar_t *wanted, void **outBase)
{
    HMODULE mods[1024];
    DWORD needed = 0, count, i;
    if (!p_enum_mods_ex || !p_mod_base_name) return FALSE;
    if (!p_enum_mods_ex(hProc, mods, sizeof(mods), &needed, LIST_MODULES_ALL)) {
        dbg(L"[dbg] enum_mods failed err=%lu\n", GetLastError());
        return FALSE;
    }
    count = needed / (DWORD)sizeof(HMODULE);
    if (count > 1024) count = 1024;
    for (i = 0; i < count; i++) {
        wchar_t nm[260];
        if (!p_mod_base_name(hProc, mods[i], nm, 260)) continue;
        dbg(L"[dbg] mod %lu: %ls\n", (unsigned long)i, nm);
        if (module_name_eq(nm, wanted)) { *outBase = (void *)mods[i]; return TRUE; }
    }
    return FALSE;
}

static BOOL read_mem(HANDLE hProc, const void *addr, void *buf, SIZE_T size)
{
    SIZE_T got = 0;
    return ReadProcessMemory(hProc, addr, buf, size, &got) && got == size;
}

static BOOL read_name(HANDLE hProc, const void *addr, char *out, size_t cap)
{
    memset(out, 0, cap);
    if (read_mem(hProc, addr, out, cap)) return TRUE;
    if (read_mem(hProc, addr, out, cap / 2)) return TRUE;
    if (read_mem(hProc, addr, out, 8)) return TRUE;
    return FALSE;
}

static BOOL remote_get_export_inner(HANDLE hProc, const wchar_t *moduleName,
                                    const char *exportName, int depth, void **outAddr)
{
    void *base = NULL;
    BYTE *b;
    IMAGE_DOS_HEADER dos;
    DWORD sig = 0;
    IMAGE_FILE_HEADER fh;
    BYTE opt[512];
    WORD magic;
    IMAGE_DATA_DIRECTORY expDir;
    IMAGE_EXPORT_DIRECTORY ed;
    DWORD *nameRVAs = NULL, *funcs = NULL;
    WORD *ords = NULL;
    DWORD foundRVA = 0;
    int pass, found = 0;
    if (depth > 8) return FALSE;
    if (!find_module_base(hProc, moduleName, &base)) return FALSE;
    b = (BYTE *)base;
    if (!read_mem(hProc, b, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE) return FALSE;
    if (!read_mem(hProc, b + dos.e_lfanew, &sig, 4) || sig != IMAGE_NT_SIGNATURE) return FALSE;
    if (!read_mem(hProc, b + dos.e_lfanew + 4, &fh, sizeof(fh))) return FALSE;
    if (fh.SizeOfOptionalHeader > sizeof(opt)) return FALSE;
    if (!read_mem(hProc, b + dos.e_lfanew + 4 + sizeof(fh), opt, fh.SizeOfOptionalHeader)) return FALSE;
    magic = *(WORD *)opt;
    if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC)
        expDir = ((IMAGE_OPTIONAL_HEADER32 *)opt)->DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    else if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        expDir = ((IMAGE_OPTIONAL_HEADER64 *)opt)->DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    else return FALSE;
    if (!expDir.VirtualAddress || expDir.Size < sizeof(IMAGE_EXPORT_DIRECTORY)) return FALSE;
    if (!read_mem(hProc, b + expDir.VirtualAddress, &ed, sizeof(ed))) return FALSE;
    if (ed.NumberOfNames == 0 || ed.NumberOfNames > 200000 ||
        ed.NumberOfFunctions == 0 || ed.NumberOfFunctions > 200000) return FALSE;
    nameRVAs = (DWORD *)malloc(ed.NumberOfNames * sizeof(DWORD));
    ords = (WORD *)malloc(ed.NumberOfNames * sizeof(WORD));
    funcs = (DWORD *)malloc(ed.NumberOfFunctions * sizeof(DWORD));
    if (!nameRVAs || !ords || !funcs) goto done;
    if (!read_mem(hProc, b + ed.AddressOfNames, nameRVAs, ed.NumberOfNames * sizeof(DWORD))) goto done;
    if (!read_mem(hProc, b + ed.AddressOfNameOrdinals, ords, ed.NumberOfNames * sizeof(WORD))) goto done;
    if (!read_mem(hProc, b + ed.AddressOfFunctions, funcs, ed.NumberOfFunctions * sizeof(DWORD))) goto done;
    for (pass = 0; pass < 2 && !found; pass++) {
        DWORD i;
        for (i = 0; i < ed.NumberOfNames; i++) {
            char nm[64];
            int match;
            if (!read_name(hProc, b + nameRVAs[i], nm, sizeof(nm))) continue;
            nm[63] = 0;
            match = (pass == 0) ? (strcmp(nm, exportName) == 0) : (strstr(nm, exportName) != NULL);
            if (!match) continue;
            if (ords[i] < ed.NumberOfFunctions && funcs[ords[i]]) {
                foundRVA = funcs[ords[i]];
                found = 1;
                break;
            }
        }
    }
    if (found) {
        if (foundRVA >= expDir.VirtualAddress && foundRVA < expDir.VirtualAddress + expDir.Size) {
            char fwd[256];
            char *dot;
            if (read_mem(hProc, b + foundRVA, fwd, sizeof(fwd))) {
                fwd[255] = 0;
                dot = strchr(fwd, '.');
                if (dot) {
                    wchar_t mod[260];
                    size_t k;
                    *dot = 0;
                    for (k = 0; fwd[k] && k < 259; k++) mod[k] = (wchar_t)(unsigned char)fwd[k];
                    mod[k] = 0;
                    {
                        BOOL ok = remote_get_export_inner(hProc, mod, dot + 1, depth + 1, outAddr);
                        free(nameRVAs); free(ords); free(funcs);
                        return ok;
                    }
                }
            }
            found = 0;
        } else {
            *outAddr = b + foundRVA;
        }
    }
done:
    free(nameRVAs); free(ords); free(funcs);
    return found ? TRUE : FALSE;
}

/* ---------- injection ---------- */
static void enable_debug_privilege(void)
{
    HANDLE tok;
    TOKEN_PRIVILEGES tp;
    LUID luid;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return;
    if (LookupPrivilegeValueW(NULL, L"SeDebugPrivilege", &luid)) {
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Luid = luid;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), NULL, NULL);
    }
    CloseHandle(tok);
}

static int target_is_wow64(HANDLE hProc)
{
    typedef BOOL (WINAPI *PFN_IsWow64Process2)(HANDLE, USHORT *, USHORT *);
    static PFN_IsWow64Process2 p2 = NULL;
    static int loaded = 0;
    if (!loaded) {
        loaded = 1;
        p2 = (PFN_IsWow64Process2)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "IsWow64Process2");
    }
    if (p2) {
        USHORT pm = 0, nm = 0;
        if (p2(hProc, &pm, &nm)) return pm == IMAGE_FILE_MACHINE_I386;
    }
    {
        BOOL wow = FALSE;
        if (IsWow64Process(hProc, &wow)) return wow ? 1 : 0;
    }
    return 0;
}

static BOOL inject_into_pid(DWORD pid, const Adapter *ad)
{
    HANDLE hProc;
    wchar_t dllPath[MAX_PATH];
    wchar_t mapName[64];
    HANDLE hMap;
    wchar_t *view;
    SIZE_T pbytes;
    void *rpath;
    BOOL ok = FALSE;
    hProc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_VM_OPERATION | PROCESS_VM_WRITE |
                        PROCESS_VM_READ | PROCESS_QUERY_INFORMATION | PROCESS_SUSPEND_RESUME,
                        FALSE, pid);
    if (!hProc) hProc = OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
    if (!hProc) { dbg(L"[dbg] OpenProcess failed (%lu) pid %lu\n", GetLastError(), (unsigned long)pid); return FALSE; }
    swprintf(dllPath, MAX_PATH, L"%ls\\%ls", g_exeDir,
             target_is_wow64(hProc) ? L"NetPickHook32.dll" : L"NetPickHook64.dll");
    swprintf(mapName, 64, L"Local\\NetPickCfg_%lu", (unsigned long)pid);
    hMap = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 512, mapName);
    if (!hMap) { CloseHandle(hProc); return FALSE; }
    view = (wchar_t *)MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, 512);
    if (!view) { CloseHandle(hMap); CloseHandle(hProc); return FALSE; }
    memset(view, 0, 512);
    wcsncpy(view, ad->ip4, 63);
    wcsncpy(view + 64, ad->ip6, 63);
    pbytes = (wcslen(dllPath) + 1) * sizeof(wchar_t);
    rpath = VirtualAllocEx(hProc, NULL, pbytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (rpath && WriteProcessMemory(hProc, rpath, dllPath, pbytes, NULL)) {
        void *rLoadLib = NULL;
        if (!remote_get_export_inner(hProc, L"kernel32.dll", "LoadLibraryW", 0, &rLoadLib)) {
            dbg(L"[dbg] LoadLibraryW export lookup failed (%lu)\n", GetLastError());
        } else {
            HANDLE th = CreateRemoteThread(hProc, NULL, 0,
                            (LPTHREAD_START_ROUTINE)rLoadLib, rpath, 0, NULL);
            if (th) {
                DWORD wr = WaitForSingleObject(th, 10000);
                DWORD ec = 0;
                GetExitCodeThread(th, &ec);
                CloseHandle(th);
                dbg(L"[dbg] LoadLibraryW thread wait=%lu exit=%lu\n", wr, ec);
            } else {
                dbg(L"[dbg] CreateRemoteThread(LoadLibraryW) failed (%lu)\n", GetLastError());
            }
            {
                const wchar_t *baseName = wcsrchr(dllPath, L'\\');
                void *rInit = NULL;
                baseName = baseName ? baseName + 1 : dllPath;
                if (!remote_get_export_inner(hProc, baseName, "NetPick_Init", 0, &rInit)) {
                    dbg(L"[dbg] NetPick_Init export lookup failed in %ls\n", baseName);
                } else {
                    HANDLE th2 = CreateRemoteThread(hProc, NULL, 0,
                                    (LPTHREAD_START_ROUTINE)rInit, NULL, 0, NULL);
                    if (th2) {
                        DWORD code = 0;
                        DWORD wr = WaitForSingleObject(th2, 10000);
                        GetExitCodeThread(th2, &code);
                        CloseHandle(th2);
                        dbg(L"[dbg] Init thread wait=%lu exit=%lu\n", wr, code);
                        ok = (code != 0);
                    } else {
                        dbg(L"[dbg] CreateRemoteThread(Init) failed (%lu)\n", GetLastError());
                    }
                }
            }
        }
        VirtualFreeEx(hProc, rpath, 0, MEM_RELEASE);
    }
    UnmapViewOfFile(view);
    CloseHandle(hMap);
    CloseHandle(hProc);
    return ok;
}

/* ---------- config ---------- */
typedef struct { wchar_t pattern[128]; wchar_t adapter[128]; } Rule;
static Rule g_rules[64];
static int g_rule_count = 0;

static wchar_t *read_file_utf8_to_w(const wchar_t *path)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    DWORD sz, got = 0;
    char *buf;
    wchar_t *out;
    if (h == INVALID_HANDLE_VALUE) return NULL;
    sz = GetFileSize(h, NULL);
    if (sz == INVALID_FILE_SIZE || sz > 1024 * 1024) { CloseHandle(h); return NULL; }
    buf = (char *)malloc(sz + 1);
    if (!buf) { CloseHandle(h); return NULL; }
    if (!ReadFile(h, buf, sz, &got, NULL)) { free(buf); CloseHandle(h); return NULL; }
    buf[got] = 0;
    CloseHandle(h);
    {
        int wlen = MultiByteToWideChar(CP_UTF8, 0, buf, (int)got, NULL, 0);
        if (wlen <= 0) wlen = MultiByteToWideChar(CP_ACP, 0, buf, (int)got, NULL, 0);
        if (wlen <= 0) { free(buf); return NULL; }
        out = (wchar_t *)malloc((wlen + 1) * sizeof(wchar_t));
        if (!out) { free(buf); return NULL; }
        if (!MultiByteToWideChar(CP_UTF8, 0, buf, (int)got, out, wlen))
            MultiByteToWideChar(CP_ACP, 0, buf, (int)got, out, wlen);
        out[wlen] = 0;
    }
    free(buf);
    if (out[0] == 0xFEFF) memmove(out, out + 1, (wcslen(out) + 1) * sizeof(wchar_t));
    return out;
}

static void load_rules(const wchar_t *path)
{
    wchar_t *text, *p;
    g_rule_count = 0;
    text = read_file_utf8_to_w(path);
    if (!text) return;
    p = text;
    while (p && *p) {
        wchar_t *line = p;
        wchar_t *nl = wcschr(p, L'\n');
        wchar_t *eq;
        if (nl) { *nl = 0; p = nl + 1; } else p = NULL;
        line = trim_w(line);
        if (!*line || *line == L'#' || *line == L';' || *line == L'[') continue;
        eq = wcschr(line, L'=');
        if (!eq) continue;
        *eq = 0;
        {
            wchar_t *k = trim_w(line);
            wchar_t *v = trim_w(eq + 1);
            size_t kl = wcslen(k), vl = wcslen(v);
            if (kl >= 2 && k[0] == L'"' && k[kl - 1] == L'"') { k[kl - 1] = 0; k++; }
            if (vl >= 2 && v[0] == L'"' && v[vl - 1] == L'"') { v[vl - 1] = 0; v++; }
            if (*k && *v && g_rule_count < 64) {
                wcsncpy(g_rules[g_rule_count].pattern, k, 127);
                g_rules[g_rule_count].pattern[127] = 0;
                wcsncpy(g_rules[g_rule_count].adapter, v, 127);
                g_rules[g_rule_count].adapter[127] = 0;
                g_rule_count++;
            }
        }
    }
    free(text);
}

static BOOL default_config_path(wchar_t *out, DWORD cap)
{
    wchar_t appdata[MAX_PATH];
    swprintf(out, cap, L"%ls\\netpick.ini", g_exeDir);
    if (GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES) return TRUE;
    if (GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH)) {
        swprintf(out, cap, L"%ls\\NetPick\\netpick.ini", appdata);
        if (GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES) return TRUE;
    }
    swprintf(out, cap, L"%ls\\netpick.ini", g_exeDir);
    return FALSE;
}

/* ---------- guard state ---------- */
typedef struct {
    DWORD pid;
    wchar_t exe[64];
    wchar_t ip4[64];
    wchar_t ip6[64];
    int rule;
} Tracked;
#define MAX_TRACKED 512
static Tracked g_tracked[MAX_TRACKED];
static int g_tracked_count;

static Tracked *find_tracked(DWORD pid)
{
    int i;
    for (i = 0; i < g_tracked_count; i++)
        if (g_tracked[i].pid == pid) return &g_tracked[i];
    return NULL;
}

typedef struct { DWORD pid; ULONGLONG tick; } FailEnt;
static FailEnt g_fails[256];
static int g_fail_count;

static int fail_recent(DWORD pid)
{
    ULONGLONG now = GetTickCount64();
    int i;
    for (i = 0; i < g_fail_count; i++)
        if (g_fails[i].pid == pid) return (now - g_fails[i].tick) < 5000;
    return 0;
}

static void fail_mark(DWORD pid)
{
    ULONGLONG now = GetTickCount64();
    int i;
    for (i = 0; i < g_fail_count; i++)
        if (g_fails[i].pid == pid) { g_fails[i].tick = now; return; }
    if (g_fail_count < 256) {
        g_fails[g_fail_count].pid = pid;
        g_fails[g_fail_count].tick = now;
        g_fail_count++;
    } else {
        int oldest = 0;
        for (i = 1; i < g_fail_count; i++)
            if (g_fails[i].tick < g_fails[oldest].tick) oldest = i;
        g_fails[oldest].pid = pid;
        g_fails[oldest].tick = now;
    }
}

static int cmd_guard(const wchar_t *configPath)
{
    wchar_t path[MAX_PATH];
    if (!configPath) default_config_path(path, MAX_PATH);
    else { wcsncpy(path, configPath, MAX_PATH - 1); path[MAX_PATH - 1] = 0; }
    load_rules(path);
    wprintf(L"[netpick] guard started. config: %ls\n", path);
    if (g_rule_count == 0) {
        wprintf(L"[netpick] no rules yet. add rules in netpick.ini (e.g. OpenCode.exe = Ethernet)\n");
    }
    {
        int i;
        for (i = 0; i < g_rule_count; i++)
            wprintf(L"[netpick] rule: %ls -> %ls\n", g_rules[i].pattern, g_rules[i].adapter);
    }
    {
    ULONGLONG last_cfg_write = 0;
    WIN32_FILE_ATTRIBUTE_DATA fad0;
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &fad0))
        last_cfg_write = ((ULONGLONG)fad0.ftLastWriteTime.dwHighDateTime << 32) | fad0.ftLastWriteTime.dwLowDateTime;
    for (;;) {
        Adapter adlist[48];
        int nad = enum_adapters(adlist, 48);
        ProcEnt *procs = (ProcEnt *)malloc(sizeof(ProcEnt) * 4096);
        int nprocs = procs ? snapshot_procs(procs, 4096) : 0;
        int i, j;
        if (!procs) break;
        {
            WIN32_FILE_ATTRIBUTE_DATA fad;
            if (GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) {
                ULONGLONG t = ((ULONGLONG)fad.ftLastWriteTime.dwHighDateTime << 32) | fad.ftLastWriteTime.dwLowDateTime;
                if (t != last_cfg_write) {
                    last_cfg_write = t;
                    load_rules(path);
                    g_tracked_count = 0;
                    wprintf(L"[netpick] config reloaded: %d rule(s)\n", g_rule_count);
                    for (i = 0; i < g_rule_count; i++)
                        wprintf(L"[netpick] rule: %ls -> %ls\n", g_rules[i].pattern, g_rules[i].adapter);
                }
            }
        }
        for (i = 0; i < g_tracked_count; ) {
            int alive = 0;
            for (j = 0; j < nprocs; j++)
                if (procs[j].pid == g_tracked[i].pid) {
                    if (_wcsicmp(procs[j].exe, g_tracked[i].exe) == 0) alive = 1;
                    break;
                }
            if (!alive) g_tracked[i] = g_tracked[--g_tracked_count];
            else i++;
        }
        for (i = 0; i < nprocs; i++) {
            DWORD pid = procs[i].pid;
            int rule = -1;
            Adapter ad;
            Tracked *t;
            if (pid <= 4 || pid == GetCurrentProcessId()) continue;
            for (j = 0; j < g_rule_count; j++)
                if (wild_match(g_rules[j].pattern, procs[i].exe)) { rule = j; break; }
            if (rule < 0) continue;
            if (!resolve_from_list(adlist, nad, g_rules[rule].adapter, &ad)) {
                if (!fail_recent(pid)) {
                    fail_mark(pid);
                    wprintf(L"[netpick] adapter not found: %ls (for %ls)\n", g_rules[rule].adapter, procs[i].exe);
                }
                continue;
            }
            if (!ad.up || (!ad.ip4[0] && !ad.ip6[0])) {
                if (!fail_recent(pid)) {
                    fail_mark(pid);
                    wprintf(L"[netpick] adapter down/no IP: %ls (for %ls)\n", ad.name, procs[i].exe);
                }
                continue;
            }
            t = find_tracked(pid);
            if (t) {
                if (wcscmp(t->ip4, ad.ip4) != 0 || wcscmp(t->ip6, ad.ip6) != 0) {
                    if (inject_into_pid(pid, &ad)) {
                        wcsncpy(t->ip4, ad.ip4, 63); t->ip4[63] = 0;
                        wcsncpy(t->ip6, ad.ip6, 63); t->ip6[63] = 0;
                        wprintf(L"[netpick] re-bound pid %lu (%ls) -> %ls (%ls)\n",
                                (unsigned long)pid, procs[i].exe, ad.name,
                                ad.ip4[0] ? ad.ip4 : ad.ip6);
                    }
                }
                continue;
            }
            if (fail_recent(pid)) continue;
            if (inject_into_pid(pid, &ad)) {
                if (g_tracked_count < MAX_TRACKED) {
                    Tracked *nt = &g_tracked[g_tracked_count++];
                    nt->pid = pid;
                    wcsncpy(nt->exe, procs[i].exe, 63); nt->exe[63] = 0;
                    wcsncpy(nt->ip4, ad.ip4, 63); nt->ip4[63] = 0;
                    wcsncpy(nt->ip6, ad.ip6, 63); nt->ip6[63] = 0;
                    nt->rule = rule;
                }
                wprintf(L"[netpick] bound pid %lu (%ls) -> %ls (%ls)\n",
                        (unsigned long)pid, procs[i].exe, ad.name,
                        ad.ip4[0] ? ad.ip4 : ad.ip6);
            } else {
                fail_mark(pid);
                wprintf(L"[netpick] inject failed: pid %lu (%ls) - try running as admin\n",
                        (unsigned long)pid, procs[i].exe);
            }
        }
        free(procs);
        Sleep(150);
    }
    }
    return 0;
}

/* ---------- run / inject / list / startup ---------- */
static void append_quoted(wchar_t *dst, size_t cap, const wchar_t *arg)
{
    size_t len = wcslen(dst);
    BOOL need_quote = (wcschr(arg, L' ') || wcschr(arg, L'\t') || !*arg);
    if (len && len + 1 < cap) dst[len++] = L' ';
    if (!need_quote) {
        size_t alen = wcslen(arg);
        if (len + alen >= cap) alen = cap - len - 1;
        memcpy(dst + len, arg, alen * sizeof(wchar_t));
        dst[len + alen] = 0;
        return;
    }
    if (len + 1 < cap) dst[len++] = L'"';
    {
        const wchar_t *p;
        for (p = arg; *p && len + 3 < cap; p++) {
            if (*p == L'"') { dst[len++] = L'\\'; dst[len++] = L'"'; }
            else dst[len++] = *p;
        }
    }
    if (len + 1 < cap) dst[len++] = L'"';
    dst[len] = 0;
}

static BYTE *remote_entry_point(HANDLE hProc, void *base)
{
    BYTE *b = (BYTE *)base;
    IMAGE_DOS_HEADER dos;
    DWORD sig;
    IMAGE_FILE_HEADER fh;
    BYTE opt[512];
    DWORD entryRVA;
    if (!read_mem(hProc, b, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE) return NULL;
    if (!read_mem(hProc, b + dos.e_lfanew, &sig, 4) || sig != IMAGE_NT_SIGNATURE) return NULL;
    if (!read_mem(hProc, b + dos.e_lfanew + 4, &fh, sizeof(fh))) return NULL;
    if (fh.SizeOfOptionalHeader < 20 || fh.SizeOfOptionalHeader > sizeof(opt)) return NULL;
    if (!read_mem(hProc, b + dos.e_lfanew + 4 + sizeof(fh), opt, fh.SizeOfOptionalHeader)) return NULL;
    entryRVA = *(DWORD *)(opt + 16);
    if (!entryRVA) return NULL;
    return b + entryRVA;
}

static void rewind_thread_pc(DWORD tid, int wow64)
{
    HANDLE th = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, tid);
    if (!th) return;
    if (wow64) {
        WOW64_CONTEXT wc;
        memset(&wc, 0, sizeof(wc));
        wc.ContextFlags = WOW64_CONTEXT_CONTROL;
        if (Wow64GetThreadContext(th, &wc)) { wc.Eip -= 1; Wow64SetThreadContext(th, &wc); }
    } else {
        CONTEXT c;
        memset(&c, 0, sizeof(c));
        c.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(th, &c)) { c.Rip -= 1; SetThreadContext(th, &c); }
    }
    CloseHandle(th);
}

static int cmd_run(const wchar_t *adapterSpec, int argc, wchar_t **argv, int start)
{
    Adapter ad;
    wchar_t cmdline[32768];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    BOOL injected = FALSE;
    if (!resolve_adapter(adapterSpec, &ad)) {
        wprintf(L"[netpick] adapter not found: %ls\n", adapterSpec);
        return 1;
    }
    if (!ad.up || (!ad.ip4[0] && !ad.ip6[0])) {
        wprintf(L"[netpick] adapter not usable (down or no IP): %ls\n", ad.name);
        return 1;
    }
    dbg(L"[dbg] argv: start=%d argc=%d a4=[%ls] a5=[%ls]\n", start, argc, argv[4], argv[5]);
    cmdline[0] = 0;
    {
        int i;
        for (i = start; i < argc; i++) append_quoted(cmdline, 32768, argv[i]);
    }
    dbg(L"[dbg] cmdline=[%ls]\n", cmdline);
    memset(&si, 0, sizeof(si)); si.cb = sizeof(si);
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessW(NULL, cmdline, NULL, NULL, FALSE, DEBUG_ONLY_THIS_PROCESS, NULL, NULL, &si, &pi)) {
        wprintf(L"[netpick] CreateProcess failed (%lu): %ls\n", GetLastError(), cmdline);
        return 1;
    }
    wprintf(L"[netpick] started pid %lu on %ls (%ls)\n",
            (unsigned long)pi.dwProcessId, ad.name, ad.ip4[0] ? ad.ip4 : ad.ip6);
    {
        DEBUG_EVENT de;
        BYTE *entry = NULL;
        BYTE entry_orig = 0;
        BOOL entry_bp_set = FALSE;
        for (;;) {
            DWORD wr = WaitForDebugEvent(&de, 15000);
            if (!wr) {
                wprintf(L"[netpick] debug wait timed out\n");
                break;
            }
            if (de.dwDebugEventCode == CREATE_PROCESS_DEBUG_EVENT) {
                entry = remote_entry_point(pi.hProcess, de.u.CreateProcessInfo.lpBaseOfImage);
                if (de.u.CreateProcessInfo.hFile) CloseHandle(de.u.CreateProcessInfo.hFile);
            } else if (de.dwDebugEventCode == LOAD_DLL_DEBUG_EVENT) {
                if (de.u.LoadDll.hFile) CloseHandle(de.u.LoadDll.hFile);
            } else if (de.dwDebugEventCode == EXCEPTION_DEBUG_EVENT) {
                EXCEPTION_RECORD *er = &de.u.Exception.ExceptionRecord;
                if (er->ExceptionCode == EXCEPTION_BREAKPOINT || er->ExceptionCode == 0x4000001F) {
                    if (!entry_bp_set && entry) {
                        DWORD oldp = 0;
                        SIZE_T n = 0;
                        if (VirtualProtectEx(pi.hProcess, entry, 1, PAGE_EXECUTE_READWRITE, &oldp) &&
                            ReadProcessMemory(pi.hProcess, entry, &entry_orig, 1, &n) && n == 1) {
                            BYTE cc = 0xCC;
                            if (WriteProcessMemory(pi.hProcess, entry, &cc, 1, &n) && n == 1)
                                entry_bp_set = TRUE;
                        }
                        ContinueDebugEvent(de.dwProcessId, de.dwThreadId, DBG_CONTINUE);
                        continue;
                    }
                    if (entry_bp_set && (BYTE *)er->ExceptionAddress == entry) {
                        DWORD oldp = 0, tmp = 0;
                        SIZE_T n = 0;
                        WriteProcessMemory(pi.hProcess, entry, &entry_orig, 1, &n);
                        VirtualProtectEx(pi.hProcess, entry, 1, oldp, &tmp);
                        rewind_thread_pc(de.dwThreadId, target_is_wow64(pi.hProcess));
                        injected = inject_into_pid(pi.dwProcessId, &ad) ? TRUE : FALSE;
                        ContinueDebugEvent(de.dwProcessId, de.dwThreadId, DBG_CONTINUE);
                        break;
                    }
                    ContinueDebugEvent(de.dwProcessId, de.dwThreadId, DBG_EXCEPTION_NOT_HANDLED);
                    continue;
                }
                ContinueDebugEvent(de.dwProcessId, de.dwThreadId, DBG_EXCEPTION_NOT_HANDLED);
                continue;
            } else if (de.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT) {
                ContinueDebugEvent(de.dwProcessId, de.dwThreadId, DBG_CONTINUE);
                break;
            }
            ContinueDebugEvent(de.dwProcessId, de.dwThreadId, DBG_CONTINUE);
        }
    }
    DebugActiveProcessStop(pi.dwProcessId);
    if (injected)
        wprintf(L"[netpick] bound pid %lu -> %ls\n", (unsigned long)pi.dwProcessId, ad.name);
    else if (inject_into_pid(pi.dwProcessId, &ad))
        wprintf(L"[netpick] bound pid %lu -> %ls\n", (unsigned long)pi.dwProcessId, ad.name);
    else
        wprintf(L"[netpick] WARNING: first inject failed for pid %lu\n", (unsigned long)pi.dwProcessId);
    {
        DWORD tree[2048];
        int ntree = 0;
        tree[ntree++] = pi.dwProcessId;
        for (;;) {
            ProcEnt *procs = (ProcEnt *)malloc(sizeof(ProcEnt) * 4096);
            int nprocs = procs ? snapshot_procs(procs, 4096) : 0;
            int i, j;
            if (!procs) break;
            for (i = 0; i < ntree; ) {
                int alive = 0;
                for (j = 0; j < nprocs; j++)
                    if (procs[j].pid == tree[i]) { alive = 1; break; }
                if (!alive) tree[i] = tree[--ntree];
                else i++;
            }
            if (ntree == 0) { free(procs); break; }
            for (i = 0; i < nprocs; i++) {
                int in_tree = 0, parent_in = 0;
                DWORD pid = procs[i].pid;
                for (j = 0; j < ntree; j++) if (tree[j] == pid) { in_tree = 1; break; }
                if (in_tree) continue;
                for (j = 0; j < ntree; j++) if (tree[j] == procs[i].ppid) { parent_in = 1; break; }
                if (!parent_in) continue;
                if (ntree < 2048) tree[ntree++] = pid;
                if (inject_into_pid(pid, &ad))
                    wprintf(L"[netpick] bound child pid %lu (%ls) -> %ls\n",
                            (unsigned long)pid, procs[i].exe, ad.name);
            }
            free(procs);
            Sleep(120);
        }
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}

static int cmd_inject(const wchar_t *adapterSpec, DWORD pid)
{
    Adapter ad;
    if (!resolve_adapter(adapterSpec, &ad)) {
        wprintf(L"[netpick] adapter not found: %ls\n", adapterSpec);
        return 1;
    }
    if (!ad.up || (!ad.ip4[0] && !ad.ip6[0])) {
        wprintf(L"[netpick] adapter not usable: %ls\n", ad.name);
        return 1;
    }
    if (inject_into_pid(pid, &ad)) {
        wprintf(L"[netpick] bound pid %lu -> %ls (%ls)\n",
                (unsigned long)pid, ad.name, ad.ip4[0] ? ad.ip4 : ad.ip6);
        return 0;
    }
    wprintf(L"[netpick] inject failed for pid %lu (try running as admin)\n", (unsigned long)pid);
    return 1;
}

static int cmd_list(void)
{
    Adapter list[48];
    int n = enum_adapters(list, 48), i;
    wprintf(L"%-3ls %-24ls %-6ls %-16ls %-42ls %ls\n",
            L"#", L"Adapter", L"State", L"IPv4", L"IPv6", L"IfIndex");
    for (i = 0; i < n; i++) {
        wprintf(L"%-3d %-24ls %-6ls %-16ls %-42ls %lu\n",
                i, list[i].name, list[i].up ? L"up" : L"down",
                list[i].ip4[0] ? list[i].ip4 : L"-",
                list[i].ip6[0] ? list[i].ip6 : L"-",
                (unsigned long)list[i].ifIndex);
    }
    return 0;
}

static int cmd_startup(BOOL install)
{
    wchar_t path[MAX_PATH];
    wchar_t appdata[MAX_PATH];
    if (!GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH)) {
        wprintf(L"[netpick] APPDATA not found\n");
        return 1;
    }
    swprintf(path, MAX_PATH, L"%ls\\Microsoft\\Windows\\Start Menu\\Programs\\Startup\\NetPick Guard.cmd", appdata);
    if (!install) {
        if (DeleteFileW(path)) wprintf(L"[netpick] startup entry removed\n");
        else wprintf(L"[netpick] startup entry not found\n");
        return 0;
    }
    {
        HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        wchar_t wbuf[1024];
        char buf[2048];
        int blen;
        DWORD wr = 0;
        if (h == INVALID_HANDLE_VALUE) {
            wprintf(L"[netpick] cannot write startup entry\n");
            return 1;
        }
        swprintf(wbuf, 1024, L"@echo off\r\nstart \"NetPick Guard\" /min \"%ls\\NetPick.exe\" guard\r\n", g_exeDir);
        blen = WideCharToMultiByte(CP_ACP, 0, wbuf, -1, buf, sizeof(buf), NULL, NULL);
        if (blen > 0) WriteFile(h, buf, (DWORD)(blen - 1), &wr, NULL);
        CloseHandle(h);
        wprintf(L"[netpick] startup entry installed\n");
        return 0;
    }
}

static void usage(void)
{
    wprintf(L"NetPick - per-app network adapter binding for Windows\n");
    wprintf(L"  NetPick.exe list\n");
    wprintf(L"  NetPick.exe run <adapter> -- <exe> [args...]\n");
    wprintf(L"  NetPick.exe inject <adapter> <pid>\n");
    wprintf(L"  NetPick.exe guard [--config path]\n");
    wprintf(L"  NetPick.exe install-startup | uninstall-startup\n");
    wprintf(L"adapter = friendly name (\"Wi-Fi\", \"Ethernet\"), ifIndex, or its IP\n");
}

int main(void)
{
    int argc = 0;
    wchar_t **argv;
    int rc = 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 1;
    init_exe_dir();
    init_psapi();
    g_debug = GetEnvironmentVariableW(L"NETPICK_DEBUG", NULL, 0) != 0;
    {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
    }
    enable_debug_privilege();
    if (argc < 2) {
        usage();
        cmd_list();
    } else if (_wcsicmp(argv[1], L"list") == 0) {
        rc = cmd_list();
    } else if (_wcsicmp(argv[1], L"run") == 0 && argc >= 4) {
        int start = 3;
        if (start < argc && wcscmp(argv[start], L"--") == 0) start++;
        if (start >= argc) { usage(); rc = 1; }
        else rc = cmd_run(argv[2], argc, argv, start);
    } else if (_wcsicmp(argv[1], L"inject") == 0 && argc >= 4) {
        rc = cmd_inject(argv[2], (DWORD)wcstoul(argv[3], NULL, 10));
    } else if (_wcsicmp(argv[1], L"guard") == 0) {
        const wchar_t *cfg = NULL;
        int i;
        for (i = 2; i + 1 < argc; i++)
            if (wcscmp(argv[i], L"--config") == 0) cfg = argv[i + 1];
        rc = cmd_guard(cfg);
    } else if (_wcsicmp(argv[1], L"install-startup") == 0) {
        rc = cmd_startup(TRUE);
    } else if (_wcsicmp(argv[1], L"uninstall-startup") == 0) {
        rc = cmd_startup(FALSE);
    } else {
        usage();
        rc = 1;
    }
    LocalFree(argv);
    WSACleanup();
    return rc;
}




