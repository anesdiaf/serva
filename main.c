/* Serva: live Windows system monitor.
 * Shows CPU, GPU, memory, network throughput and ping to test servers. */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <cui/cui.h>
#include <cui/cui_app.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <ipifcons.h>
#include <icmpapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <objbase.h>
#include <oleauto.h>
#include <wbemidl.h>
#include <winhttp.h>
#include <dxgi.h>

#include "app.h"
#include "resource.h"

static PDH_HQUERY g_pdh_query;
static PDH_HCOUNTER g_pdh_gpu_util;
static PDH_HCOUNTER g_pdh_gpu_mem;
static volatile LONG g_ping_run;
static ping_slot g_ping[PING_COUNT];

/* Temperatures x10 in Celsius, -1 when not available. */
static volatile LONG g_temp_run;
static volatile LONG g_cpu_temp10 = -1;
static volatile LONG g_gpu_temp10 = -1;

/* Pointers the UI reads. The UI lives in ui.c (a DLL in Debug builds). */
static ui_env g_ui_env = { &g_cpu_temp10, &g_gpu_temp10, g_ping };

/* ------------------------------------------------------------------------ */
/* Sampling                                                                 */
/* ------------------------------------------------------------------------ */

static ULONGLONG filetime_u64(const FILETIME *ft) {
    return ((ULONGLONG)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
}

/* High-resolution clock in milliseconds, for smooth fast ticks. */
static double now_ms(void) {
    static LONGLONG freq = 0;
    if (!freq) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        freq = f.QuadPart;
    }
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)freq;
}

static void record_long(app_state *s) {
    int i = s->l_head;
    s->l_cpu[i] = s->cpu_pct;
    s->l_gpu[i] = s->gpu_ok ? s->gpu_pct : 0.0f;
    s->l_mem[i] = s->mem_pct;
    s->l_down[i] = s->down_kbs;
    s->l_up[i] = s->up_kbs;
    s->l_head = (i + 1) % LONG_SECONDS;
    if (s->l_count < LONG_SECONDS) s->l_count++;
}

static bool pdh_sum(PDH_HCOUNTER counter, double *out) {
    if (!counter) return false;
    DWORD size = 0, count = 0;
    PDH_STATUS st = PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &size, &count, NULL);
    if (st != PDH_MORE_DATA || size == 0) return false;
    PPDH_FMT_COUNTERVALUE_ITEM_W arr = (PPDH_FMT_COUNTERVALUE_ITEM_W)malloc(size);
    if (!arr) return false;
    st = PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &size, &count, arr);
    double total = 0.0;
    bool ok = false;
    if (st == ERROR_SUCCESS) {
        for (DWORD i = 0; i < count; i++) {
            PDH_FMT_COUNTERVALUE *v = &arr[i].FmtValue;
            if (v->CStatus == PDH_CSTATUS_VALID_DATA || v->CStatus == PDH_CSTATUS_NEW_DATA) {
                total += v->doubleValue;
                ok = true;
            }
        }
    }
    free(arr);
    if (!ok) return false;
    *out = total;
    return true;
}

static void refresh_disks(app_state *s) {
    s->disk_count = 0;
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26 && s->disk_count < MAX_DISKS; i++) {
        if (!(mask & (1u << i))) continue;
        char root[4] = { (char)('A' + i), ':', '\\', 0 };
        UINT type = GetDriveTypeA(root);
        if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE && type != DRIVE_RAMDISK) continue;
        ULARGE_INTEGER avail, total, freeb;
        if (!GetDiskFreeSpaceExA(root, &avail, &total, &freeb) || total.QuadPart == 0) continue;
        disk_info *d = &s->disks[s->disk_count++];
        snprintf(d->name, sizeof d->name, "%c:", 'A' + i);
        d->kind = type == DRIVE_FIXED ? "Local disk" : type == DRIVE_REMOVABLE ? "Removable" : "RAM disk";
        double gb = 1024.0 * 1024.0 * 1024.0;
        d->total_gb = (double)total.QuadPart / gb;
        d->used_gb = (double)(total.QuadPart - freeb.QuadPart) / gb;
        d->pct = (float)((double)(total.QuadPart - freeb.QuadPart) / (double)total.QuadPart * 100.0);
    }
}

/* Total dedicated VRAM of all hardware adapters, in MB, through DXGI. */
static bool dxgi_vram_total_mb(float *out_mb) {
    IDXGIFactory1 *factory = NULL;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory)) || !factory) return false;
    double total = 0.0;
    bool ok = false;
    IDXGIAdapter1 *ad = NULL;
    for (UINT i = 0; factory->lpVtbl->EnumAdapters1(factory, i, &ad) != DXGI_ERROR_NOT_FOUND; i++) {
        DXGI_ADAPTER_DESC1 desc;
        if (SUCCEEDED(ad->lpVtbl->GetDesc1(ad, &desc))) {
            if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && desc.DedicatedVideoMemory > 0) {
                total += (double)desc.DedicatedVideoMemory;
                ok = true;
            }
        }
        ad->lpVtbl->Release(ad);
        ad = NULL;
    }
    factory->lpVtbl->Release(factory);
    if (!ok) return false;
    *out_mb = (float)(total / (1024.0 * 1024.0));
    return true;
}

static void metrics_init(app_state *s) {
    s->gpu_vram_ok = dxgi_vram_total_mb(&s->gpu_vram_total_mb);
    if (PdhOpenQueryW(NULL, 0, &g_pdh_query) != ERROR_SUCCESS) {
        g_pdh_query = NULL;
        return;
    }
    if (PdhAddEnglishCounterW(g_pdh_query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &g_pdh_gpu_util) != ERROR_SUCCESS)
        g_pdh_gpu_util = NULL;
    if (PdhAddEnglishCounterW(g_pdh_query, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &g_pdh_gpu_mem) != ERROR_SUCCESS)
        g_pdh_gpu_mem = NULL;
    PdhCollectQueryData(g_pdh_query);   /* prime the rate counters */
}

static void sample_metrics(app_state *s, double now) {
    double secs = s->last_sample > 0.0 ? (now - s->last_sample) / 1000.0 : 0.0;
    if (secs <= 0.0) secs = 1.0;

    /* CPU: idle time is included in kernel time */
    FILETIME ft_idle, ft_kernel, ft_user;
    if (GetSystemTimes(&ft_idle, &ft_kernel, &ft_user)) {
        ULONGLONG idle = filetime_u64(&ft_idle);
        ULONGLONG kernel = filetime_u64(&ft_kernel);
        ULONGLONG user = filetime_u64(&ft_user);
        if (s->have_cpu) {
            ULONGLONG d_idle = idle - s->prev_idle;
            ULONGLONG total = (kernel - s->prev_kernel) + (user - s->prev_user);
            double pct = total > 0 ? (double)(total > d_idle ? total - d_idle : 0) / (double)total * 100.0 : 0.0;
            if (pct < 0.0) pct = 0.0;
            if (pct > 100.0) pct = 100.0;
            s->cpu_pct = (float)pct;
        }
        s->prev_idle = idle;
        s->prev_kernel = kernel;
        s->prev_user = user;
        s->have_cpu = true;
    }

    /* Memory */
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms) && ms.ullTotalPhys > 0) {
        ULONGLONG used = ms.ullTotalPhys - ms.ullAvailPhys;
        s->mem_used_gb = (double)used / (1024.0 * 1024.0 * 1024.0);
        s->mem_total_gb = (double)ms.ullTotalPhys / (1024.0 * 1024.0 * 1024.0);
        s->mem_pct = (float)((double)used / (double)ms.ullTotalPhys * 100.0);
    }

    /* Network: sum octets of every active non-loopback, non-tunnel interface */
    PMIB_IF_TABLE2 table = NULL;
    if (GetIfTable2(&table) == NO_ERROR && table) {
        ULONGLONG in_octets = 0, out_octets = 0, link_in = 0, link_out = 0;
        for (ULONG i = 0; i < table->NumEntries; i++) {
            MIB_IF_ROW2 *row = &table->Table[i];
            if (row->OperStatus != IfOperStatusUp) continue;
            if (row->Type == IF_TYPE_SOFTWARE_LOOPBACK || row->Type == IF_TYPE_TUNNEL) continue;
            in_octets += row->InOctets;
            out_octets += row->OutOctets;
            link_in += row->ReceiveLinkSpeed;
            link_out += row->TransmitLinkSpeed;
        }
        FreeMibTable(table);
        /* Link speed in bits per second; charts use it as their fixed top value. */
        s->net_down_max_kbs = (float)((double)link_in / 8.0 / 1024.0);
        s->net_up_max_kbs = (float)((double)link_out / 8.0 / 1024.0);
        if (s->have_net) {
            double d_in = in_octets >= s->prev_in ? (double)(in_octets - s->prev_in) : 0.0;
            double d_out = out_octets >= s->prev_out ? (double)(out_octets - s->prev_out) : 0.0;
            s->down_kbs = (float)(d_in / 1024.0 / secs);
            s->up_kbs = (float)(d_out / 1024.0 / secs);
        }
        s->prev_in = in_octets;
        s->prev_out = out_octets;
        s->have_net = true;
    }

    refresh_disks(s);

    /* GPU through PDH counters (may be missing on older systems) */
    if (g_pdh_query) {
        PdhCollectQueryData(g_pdh_query);
        double v = 0.0;
        if (pdh_sum(g_pdh_gpu_util, &v)) {
            if (v < 0.0) v = 0.0;
            if (v > 100.0) v = 100.0;
            s->gpu_pct = (float)v;
            s->gpu_ok = true;
        }
        if (pdh_sum(g_pdh_gpu_mem, &v)) {
            s->gpu_mem_mb = (float)(v / (1024.0 * 1024.0));
            s->gpu_mem_ok = true;
        }
    }

    if (now > 0.0) {
        push_hist(s->cpu_hist, s->cpu_pct);
        push_hist(s->gpu_hist, s->gpu_ok ? s->gpu_pct : 0.0f);
        push_hist(s->mem_hist, s->mem_pct);
        push_hist(s->down_hist, s->down_kbs);
        push_hist(s->up_hist, s->up_kbs);
        if (s->hist_count < HISTORY) s->hist_count++;
    }
    s->last_sample = now;
}

/* ------------------------------------------------------------------------ */
/* Ping worker thread                                                       */
/* ------------------------------------------------------------------------ */

static bool resolve_ipv4(const char *host, IPAddr *out) {
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) return false;
    bool ok = false;
    if (res->ai_addr && res->ai_addrlen >= sizeof(struct sockaddr_in)) {
        *out = ((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr;
        ok = true;
    }
    freeaddrinfo(res);
    return ok;
}

static DWORD WINAPI ping_thread(LPVOID arg) {
    (void)arg;
    HANDLE icmp = IcmpCreateFile();
    unsigned char payload[32];
    memset(payload, 'a', sizeof payload);
    while (InterlockedCompareExchange(&g_ping_run, 1, 1)) {
        for (int i = 0; i < PING_COUNT; i++) {
            LONG status = 3, rtt = -1;
            IPAddr addr = 0;
            if (icmp != INVALID_HANDLE_VALUE && resolve_ipv4(g_ping_hosts[i], &addr)) {
                /* one retry hides an occasional dropped echo request */
                for (int attempt = 0; attempt < 2; attempt++) {
                    unsigned char reply[sizeof(ICMP_ECHO_REPLY) + sizeof(payload) + 16];
                    DWORD n = IcmpSendEcho(icmp, addr, payload, (WORD)sizeof payload, NULL,
                                           reply, (DWORD)sizeof reply, 800);
                    status = 2;   /* timeout or no reply */
                    if (n > 0) {
                        ICMP_ECHO_REPLY *echo = (ICMP_ECHO_REPLY *)reply;
                        if (echo->Status == IP_SUCCESS) {
                            status = 1;
                            rtt = (LONG)echo->RoundTripTime;
                        }
                    }
                    if (status == 1) break;
                    Sleep(50);
                }
            }
            InterlockedExchange(&g_ping[i].rtt_ms, rtt);
            InterlockedExchange(&g_ping[i].status, status);
        }
        Sleep(500);
    }
    if (icmp != INVALID_HANDLE_VALUE) IcmpCloseHandle(icmp);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Temperature worker thread                                                */
/* ------------------------------------------------------------------------ */

/* CPU temperature from the ACPI thermal zones (may be missing on some PCs). */
static bool wmi_cpu_temp(double *out_c) {
    IWbemLocator *loc = NULL;
    if (FAILED(CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IWbemLocator, (void **)&loc)) || !loc)
        return false;
    IWbemServices *svc = NULL;
    BSTR ns = SysAllocString(L"ROOT\\WMI");
    HRESULT hr = loc->lpVtbl->ConnectServer(loc, ns, NULL, NULL, NULL, 0, NULL, NULL, &svc);
    SysFreeString(ns);
    double best = -1000.0;
    if (SUCCEEDED(hr) && svc) {
        CoSetProxyBlanket((IUnknown *)svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL,
                          RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE);
        BSTR lang = SysAllocString(L"WQL");
        BSTR query = SysAllocString(L"SELECT CurrentTemperature FROM MSAcpi_ThermalZoneTemperature");
        IEnumWbemClassObject *en = NULL;
        hr = svc->lpVtbl->ExecQuery(svc, lang, query,
                                    WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, NULL, &en);
        SysFreeString(lang);
        SysFreeString(query);
        if (SUCCEEDED(hr) && en) {
            for (int n = 0; n < 16; n++) {
                IWbemClassObject *obj = NULL;
                ULONG got = 0;
                if (en->lpVtbl->Next(en, WBEM_INFINITE, 1, &obj, &got) != S_OK || got == 0 || !obj) break;
                VARIANT v;
                VariantInit(&v);
                if (SUCCEEDED(obj->lpVtbl->Get(obj, L"CurrentTemperature", 0, &v, NULL, NULL))) {
                    double raw = 0.0;
                    if (v.vt == VT_I4) raw = v.lVal;
                    else if (v.vt == VT_UI4) raw = v.ulVal;
                    else if (v.vt == VT_BSTR && v.bstrVal) raw = _wtof(v.bstrVal);
                    double c = raw / 10.0 - 273.15;
                    if (c > -40.0 && c < 150.0 && c > best) best = c;
                    VariantClear(&v);
                }
                obj->lpVtbl->Release(obj);
            }
            en->lpVtbl->Release(en);
        }
        svc->lpVtbl->Release(svc);
    }
    loc->lpVtbl->Release(loc);
    if (best > -40.0) {
        *out_c = best;
        return true;
    }
    return false;
}

/* GPU temperature through the NVIDIA driver library, when present. */
typedef int (*nvml_init_fn)(void);
typedef int (*nvml_count_fn)(unsigned int *);
typedef int (*nvml_handle_fn)(unsigned int, void **);
typedef int (*nvml_temp_fn)(void *, int, unsigned int *);

typedef struct {
    HMODULE lib;
    nvml_init_fn init;
    nvml_count_fn count;
    nvml_handle_fn handle;
    nvml_temp_fn temp;
    bool ready;
} nvml_api;

static void nvml_load(nvml_api *n) {
    memset(n, 0, sizeof *n);
    n->lib = LoadLibraryW(L"nvml.dll");
    if (!n->lib) return;
    n->init = (nvml_init_fn)(void *)GetProcAddress(n->lib, "nvmlInit_v2");
    n->count = (nvml_count_fn)(void *)GetProcAddress(n->lib, "nvmlDeviceGetCount_v2");
    n->handle = (nvml_handle_fn)(void *)GetProcAddress(n->lib, "nvmlDeviceGetHandleByIndex_v2");
    n->temp = (nvml_temp_fn)(void *)GetProcAddress(n->lib, "nvmlDeviceGetTemperature");
    if (n->init && n->count && n->handle && n->temp && n->init() == 0) n->ready = true;
}

static bool nvml_gpu_temp(const nvml_api *n, double *out_c) {
    if (!n->ready) return false;
    unsigned int count = 0;
    if (n->count(&count) != 0 || count == 0) return false;
    bool ok = false;
    double best = -1000.0;
    for (unsigned int i = 0; i < count; i++) {
        void *dev = NULL;
        unsigned int c = 0;
        if (n->handle(i, &dev) != 0 || !dev) continue;
        if (n->temp(dev, 0 /* GPU */, &c) == 0 && c > 0 && c < 150) {
            if ((double)c > best) best = c;
            ok = true;
        }
    }
    if (ok) *out_c = best;
    return ok;
}

static DWORD WINAPI temp_thread(LPVOID arg) {
    (void)arg;
    bool com = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
    nvml_api nvml;
    nvml_load(&nvml);
    while (InterlockedCompareExchange(&g_temp_run, 1, 1)) {
        LONG cpu10 = -1, gpu10 = -1;
        double c = 0.0;
        if (wmi_cpu_temp(&c)) cpu10 = (LONG)(c * 10.0 + 0.5);
        if (nvml_gpu_temp(&nvml, &c)) gpu10 = (LONG)(c * 10.0 + 0.5);
        InterlockedExchange(&g_cpu_temp10, cpu10);
        InterlockedExchange(&g_gpu_temp10, gpu10);
        for (int k = 0; k < 20 && InterlockedCompareExchange(&g_temp_run, 1, 1); k++) Sleep(100);
    }
    if (com) CoUninitialize();
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Internet speed test worker thread                                        */
/* ------------------------------------------------------------------------ */

static volatile LONG g_speed_run;

/* True while the app is running, so a test stops quickly on exit. */
static bool speed_alive(void) {
    return InterlockedCompareExchange(&g_speed_run, 1, 1) != 0;
}

/* A speed test server URL split into the parts WinHTTP needs. */
typedef struct {
    wchar_t host[128];
    wchar_t path[320];
    INTERNET_PORT port;
    bool https;
} speed_url;

static bool speed_parse_url(const char *url, speed_url *u) {
    wchar_t wurl[512], wpath[256], wextra[64];
    if (!MultiByteToWideChar(CP_UTF8, 0, url, -1, wurl, 512)) return false;
    URL_COMPONENTS uc;
    memset(&uc, 0, sizeof uc);
    uc.dwStructSize = sizeof uc;
    uc.lpszHostName = u->host;
    uc.dwHostNameLength = 128;
    uc.lpszUrlPath = wpath;
    uc.dwUrlPathLength = 256;
    uc.lpszExtraInfo = wextra;
    uc.dwExtraInfoLength = 64;
    if (!WinHttpCrackUrl(wurl, 0, 0, &uc)) return false;
    /* join path and query string */
    size_t n = wcslen(wpath);
    if (n > 319) n = 319;
    size_t e = wcslen(wextra);
    if (e > 319 - n) e = 319 - n;
    memcpy(u->path, wpath, n * sizeof(wchar_t));
    memcpy(u->path + n, wextra, e * sizeof(wchar_t));
    u->path[n + e] = 0;
    u->port = uc.nPort;
    u->https = uc.nScheme == INTERNET_SCHEME_HTTPS;
    return true;
}

static void speed_url_join(const speed_server *sv, const char *rel, const char *query,
                           char *out, size_t cap) {
    size_t len = strlen(sv->base);
    const char *sep = len > 0 && sv->base[len - 1] == '/' ? "" : "/";
    snprintf(out, cap, "%s%s%s%s", sv->base, sep, rel, query ? query : "");
}

static HINTERNET speed_session(void) {
    HINTERNET ses = WinHttpOpen(L"Serva/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (ses) WinHttpSetTimeouts(ses, 4000, 4000, 5000, 6000);
    return ses;
}

static HINTERNET speed_open_request(HINTERNET ses, const speed_url *u, const wchar_t *method) {
    HINTERNET con = WinHttpConnect(ses, u->host, u->port, 0);
    if (!con) return NULL;
    HINTERNET req = WinHttpOpenRequest(con, method, u->path, NULL, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES,
                                       u->https ? WINHTTP_FLAG_SECURE : 0);
    /* WinHTTP keeps the connection open with the request handle. */
    WinHttpCloseHandle(con);
    return req;
}

static bool speed_http_status(HINTERNET req, DWORD *status) {
    DWORD size = sizeof *status;
    *status = 0;
    if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, status, &size, WINHTTP_NO_HEADER_INDEX))
        return false;
    return *status == 200;
}

/* Ping a server: milliseconds from the request to the first response byte, or -1. */
static long speed_ping_server(HINTERNET ses, const speed_server *sv) {
    char url[512];
    speed_url_join(sv, sv->ul, NULL, url, sizeof url);
    speed_url u;
    if (!speed_parse_url(url, &u)) return -1;
    HINTERNET req = speed_open_request(ses, &u, L"GET");
    if (!req) return -1;
    long ms = -1;
    double t0 = now_ms();
    if (WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(req, NULL)) {
        DWORD status = 0;
        if (speed_http_status(req, &status)) {
            double el = now_ms() - t0;
            ms = el < 0.0 ? 0 : (long)(el + 0.5);
        }
    }
    WinHttpCloseHandle(req);
    return ms;
}

/* Downloads up to 100 MB for at most 10 s. Returns Mbps x 1000, or -1. */
static long speed_download(HINTERNET ses, app_state *s, const speed_server *sv) {
    const DWORD max_ms = 10000;
    const unsigned long long max_bytes = 100ull * 1024ull * 1024ull;
    char url[512];
    speed_url_join(sv, sv->dl, "?ckSize=100", url, sizeof url);
    speed_url u;
    if (!speed_parse_url(url, &u)) return -1;
    HINTERNET req = speed_open_request(ses, &u, L"GET");
    if (!req) return -1;
    long result = -1;
    if (WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(req, NULL)) {
        DWORD status = 0;
        if (speed_http_status(req, &status)) {
            static unsigned char buf[65536];
            unsigned long long total = 0;
            double t0 = 0.0, t1 = 0.0;
            bool timing = false;
            while (speed_alive()) {
                DWORD got = 0;
                if (!WinHttpReadData(req, buf, sizeof buf, &got) || got == 0) break;
                if (!timing) {
                    t0 = now_ms();
                    timing = true;
                }
                total += got;
                t1 = now_ms();
                double el = t1 - t0;
                InterlockedExchange(&s->speed_progress,
                                    el >= (double)max_ms ? 1000 : (LONG)(el / (double)max_ms * 1000.0));
                if (total >= max_bytes || el >= (double)max_ms) break;
            }
            double el = t1 - t0;
            if (timing && total > 0 && el > 0.0) {
                double mbps = (double)total * 8.0 / (el / 1000.0) / 1000000.0;
                result = (long)(mbps * 1000.0 + 0.5);
                if (result < 1) result = 1;
            }
        }
    }
    WinHttpCloseHandle(req);
    return result;
}

/* Uploads up to 50 MB for at most 10 s. Returns Mbps x 1000, or -1. */
static long speed_upload(HINTERNET ses, app_state *s, const speed_server *sv) {
    const DWORD max_ms = 10000;
    const unsigned long long total_size = 50000000ull;
    char url[512];
    speed_url_join(sv, sv->ul, NULL, url, sizeof url);
    speed_url u;
    if (!speed_parse_url(url, &u)) return -1;
    HINTERNET req = speed_open_request(ses, &u, L"POST");
    if (!req) return -1;
    long result = -1;
    static const wchar_t headers[] = L"Content-Type: application/octet-stream\r\n";
    if (WinHttpSendRequest(req, headers, (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0,
                          (DWORD)total_size, 0)) {
        static unsigned char buf[16384];
        memset(buf, 0x5A, sizeof buf);
        unsigned long long sent = 0;
        double t0 = 0.0, t1 = 0.0;
        bool timing = false;
        while (speed_alive() && sent < total_size) {
            DWORD chunk = (DWORD)((total_size - sent) < sizeof buf ? (total_size - sent) : sizeof buf);
            DWORD wrote = 0;
            if (!WinHttpWriteData(req, buf, chunk, &wrote) || wrote == 0) break;
            if (!timing) {
                t0 = now_ms();
                timing = true;
            }
            sent += wrote;
            t1 = now_ms();
            double el = t1 - t0;
            InterlockedExchange(&s->speed_progress,
                                el >= (double)max_ms ? 1000 : (LONG)(el / (double)max_ms * 1000.0));
            if (el >= (double)max_ms) break;
        }
        double el = t1 - t0;
        if (timing && sent > 0 && el > 0.0) {
            if (sent >= total_size) {
                /* full body sent: wait for the server reply */
                DWORD status = 0;
                WinHttpReceiveResponse(req, NULL);
                if (!speed_http_status(req, &status)) sent = 0;
            }
            if (sent > 0) {
                double mbps = (double)sent * 8.0 / (el / 1000.0) / 1000000.0;
                result = (long)(mbps * 1000.0 + 0.5);
                if (result < 1) result = 1;
            }
        }
    }
    WinHttpCloseHandle(req);
    return result;
}

static void speed_fail(app_state *s, LONG err) {
    InterlockedExchange(&s->speed_error, err);
    InterlockedExchange(&s->speed_phase, SPEED_FAILED);
    InterlockedExchange(&s->speed_progress, 0);
}

/* Runs one full test: pick a server, download, upload. */
static void speed_run(app_state *s) {
    InterlockedExchange(&s->speed_down1000, 0);
    InterlockedExchange(&s->speed_up1000, 0);
    InterlockedExchange(&s->speed_ping_ms, -1);
    InterlockedExchange(&s->speed_error, SPEED_ERR_NONE);
    InterlockedExchange(&s->speed_server, -1);
    InterlockedExchange(&s->speed_progress, 0);
    InterlockedExchange(&s->speed_phase, SPEED_FINDING);

    HINTERNET ses = speed_session();
    if (!ses) {
        speed_fail(s, SPEED_ERR_NO_SERVER);
        return;
    }

    LONG choice = InterlockedCompareExchange(&s->speed_choice, 0, 0);
    int best = -1;
    long best_ms = -1;
    if (choice >= 0 && choice < SPEED_SERVER_COUNT) {
        best = (int)choice;
        InterlockedExchange(&s->speed_server, best);
        best_ms = speed_ping_server(ses, &g_speed_servers[best]);
        InterlockedExchange(&s->speed_ping_ms, best_ms);
        InterlockedExchange(&s->speed_progress, 1000);
    } else {
        /* ping every server and keep the one with the lowest time */
        for (int i = 0; i < SPEED_SERVER_COUNT && speed_alive(); i++) {
            long ms = speed_ping_server(ses, &g_speed_servers[i]);
            if (ms >= 0 && (best < 0 || ms < best_ms)) {
                best = i;
                best_ms = ms;
            }
            InterlockedExchange(&s->speed_progress, (LONG)((i + 1) * 1000 / SPEED_SERVER_COUNT));
        }
        if (best < 0) {
            WinHttpCloseHandle(ses);
            speed_fail(s, SPEED_ERR_NO_SERVER);
            return;
        }
        InterlockedExchange(&s->speed_server, best);
        InterlockedExchange(&s->speed_ping_ms, best_ms);
    }
    if (!speed_alive()) {
        WinHttpCloseHandle(ses);
        return;
    }

    InterlockedExchange(&s->speed_phase, SPEED_DOWNLOAD);
    InterlockedExchange(&s->speed_progress, 0);
    long down = speed_download(ses, s, &g_speed_servers[best]);
    if (!speed_alive()) {
        WinHttpCloseHandle(ses);
        return;
    }
    if (down < 0) {
        WinHttpCloseHandle(ses);
        speed_fail(s, SPEED_ERR_DOWNLOAD);
        return;
    }
    InterlockedExchange(&s->speed_down1000, down);

    InterlockedExchange(&s->speed_phase, SPEED_UPLOAD);
    InterlockedExchange(&s->speed_progress, 0);
    long up = speed_upload(ses, s, &g_speed_servers[best]);
    WinHttpCloseHandle(ses);
    if (!speed_alive()) return;
    if (up < 0) {
        speed_fail(s, SPEED_ERR_UPLOAD);
        return;
    }
    InterlockedExchange(&s->speed_up1000, up);
    InterlockedExchange(&s->speed_progress, 1000);
    InterlockedExchange(&s->speed_phase, SPEED_DONE);
}

static DWORD WINAPI speed_thread(LPVOID arg) {
    app_state *s = arg;
    while (speed_alive()) {
        if (InterlockedCompareExchange(&s->speed_start, 0, 0)) {
            InterlockedExchange(&s->speed_start, 0);
            InterlockedExchange(&s->speed_running, 1);
            speed_run(s);
            InterlockedExchange(&s->speed_running, 0);
        }
        Sleep(40);
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Hot reload (Debug builds only)                                           */
/* ------------------------------------------------------------------------ */

#ifdef SERVA_HOT_RELOAD

typedef struct {
    HMODULE mod;
    serva_ui_frame_fn frame;
} ui_module;

static ui_module g_ui;
static volatile LONG g_hot_run;
static volatile LONG g_hot_ready;
static volatile LONG g_hot_serial;
static CRITICAL_SECTION g_hot_lock;
static char g_hot_pending[MAX_PATH];

static void hot_error(const char *msg) {
    MessageBoxA(NULL, msg, "Serva hot reload", MB_OK | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
}

static bool ui_module_open(const char *path, ui_module *out, char *err, size_t errcap) {
    HMODULE mod = LoadLibraryA(path);
    if (!mod) {
        snprintf(err, errcap, "Could not load the UI library:\n%s", path);
        return false;
    }
    serva_ui_frame_fn fn = (serva_ui_frame_fn)(void *)GetProcAddress(mod, "serva_ui_frame");
    unsigned int (*abi_fn)(void) = (unsigned int (*)(void))(void *)GetProcAddress(mod, "serva_ui_abi");
    unsigned int (*size_fn)(void) = (unsigned int (*)(void))(void *)GetProcAddress(mod, "serva_ui_state_size");
    if (!fn || !abi_fn || !size_fn) {
        FreeLibrary(mod);
        snprintf(err, errcap, "The UI library is missing its exports:\n%s", path);
        return false;
    }
    if (abi_fn() != SERVA_UI_ABI || size_fn() != (unsigned int)sizeof(app_state)) {
        FreeLibrary(mod);
        snprintf(err, errcap, "This change modifies data that the app keeps in memory.\nRestart the app to apply it.");
        return false;
    }
    out->mod = mod;
    out->frame = fn;
    return true;
}

static bool file_mtime(const char *path, FILETIME *out) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &d)) return false;
    *out = d.ftLastWriteTime;
    return true;
}

/* Runs: cmake --build <build dir> --config Debug --target serva_ui -- /p:OutDir=<hot dir>/ */
static void hot_build(void) {
    LONG n = InterlockedIncrement(&g_hot_serial);
    char root[MAX_PATH], outdir[MAX_PATH], cmd[3072], dll_path[MAX_PATH];
    snprintf(root, sizeof root, "%s/Debug/hot", SERVA_BUILD_DIR);
    snprintf(outdir, sizeof outdir, "%s/%ld", root, (long)n);
    CreateDirectoryA(root, NULL);
    CreateDirectoryA(outdir, NULL);
    snprintf(dll_path, sizeof dll_path, "%s/serva_ui.dll", outdir);
    /* OutDir is relative to the build folder. Each build gets its own folder so
     * the debugger cannot lock the DLL or PDB of the next build. */
    snprintf(cmd, sizeof cmd,
             "\"%s\" --build \"%s\" --config Debug --target serva_ui_hot -- -p:OutDir=Debug/hot/%ld/ -p:BuildProjectReferences=false",
             SERVA_CMAKE_COMMAND, SERVA_BUILD_DIR, (long)n);

    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE rd = NULL, wr = NULL, nul = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        hot_error("Hot reload: could not create a pipe for the build output.");
        return;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    nul = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);

    STARTUPINFOA si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = wr;
    si.hStdError = wr;
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    BOOL ok = CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) {
        CloseHandle(rd);
        hot_error("Hot reload: could not start the build.\nCheck the CMake path and the build folder.");
        return;
    }

    char log[4096];
    size_t len = 0;
    for (;;) {
        char buf[512];
        DWORD got = 0;
        if (!ReadFile(rd, buf, sizeof buf, &got, NULL) || got == 0) break;
        size_t space = sizeof log - 1 - len;
        if (space > 0) {
            size_t c = got < space ? got : space;
            memcpy(log + len, buf, c);
            len += c;
        }
    }
    log[len] = 0;
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (code != 0) {
        char msg[4096];
        const char *tail = len > 3000 ? log + len - 3000 : log;
        snprintf(msg, sizeof msg, "Hot reload: the build failed.\n\nThe old UI is still shown.\n\n%s", tail);
        hot_error(msg);
        return;
    }
    if (GetFileAttributesA(dll_path) == INVALID_FILE_ATTRIBUTES) {
        hot_error("Hot reload: the build finished but serva_ui.dll is missing.");
        return;
    }
    EnterCriticalSection(&g_hot_lock);
    snprintf(g_hot_pending, sizeof g_hot_pending, "%s", dll_path);
    LeaveCriticalSection(&g_hot_lock);
    InterlockedExchange(&g_hot_ready, 1);
}

static DWORD WINAPI hot_thread(LPVOID arg) {
    (void)arg;
    const char *files[] = { SERVA_SOURCE_DIR "/ui.c", SERVA_SOURCE_DIR "/app.h" };
    enum { FILE_COUNT = 2 };
    FILETIME seen[FILE_COUNT];
    bool have[FILE_COUNT];
    for (int i = 0; i < FILE_COUNT; i++) have[i] = file_mtime(files[i], &seen[i]);

    while (InterlockedCompareExchange(&g_hot_run, 1, 1)) {
        Sleep(300);
        bool changed = false;
        for (int i = 0; i < FILE_COUNT; i++) {
            FILETIME ft;
            if (!file_mtime(files[i], &ft)) continue;
            if (!have[i]) {
                have[i] = true;
                seen[i] = ft;
                changed = true;
            } else if (CompareFileTime(&ft, &seen[i]) != 0) {
                seen[i] = ft;
                changed = true;
            }
        }
        if (!changed) continue;

        /* Wait until the file stops changing (editors may save in steps). */
        for (;;) {
            Sleep(250);
            bool busy = false;
            for (int i = 0; i < FILE_COUNT; i++) {
                FILETIME ft;
                if (file_mtime(files[i], &ft) && CompareFileTime(&ft, &seen[i]) != 0) {
                    seen[i] = ft;
                    busy = true;
                }
            }
            if (!busy) break;
        }
        hot_build();
    }
    return 0;
}

/* Called at the start of each frame, before the UI draws. */
static void hot_swap_ui(void) {
    if (InterlockedCompareExchange(&g_hot_ready, 0, 0) == 0) return;
    char path[MAX_PATH];
    EnterCriticalSection(&g_hot_lock);
    snprintf(path, sizeof path, "%s", g_hot_pending);
    InterlockedExchange(&g_hot_ready, 0);
    LeaveCriticalSection(&g_hot_lock);

    ui_module next;
    char err[512];
    if (!ui_module_open(path, &next, err, sizeof err)) {
        hot_error(err);
        return;
    }
    ui_module old = g_ui;
    g_ui = next;
    if (old.mod) FreeLibrary(old.mod);
}

#endif /* SERVA_HOT_RELOAD */

/* Sets the window icon from the app icon resource (images/logo.ico).
 * The CUI app layer creates the window itself, so find it by its title once. */
static void apply_window_icon(void) {
    static bool done = false;
    if (done) return;
    HWND hwnd = FindWindowA(NULL, "Serva " SERVA_VERSION " - System Monitor");
    if (!hwnd) return;
    HINSTANCE inst = GetModuleHandleA(NULL);
    HICON hicon_big = (HICON)LoadImageA(inst, MAKEINTRESOURCEA(IDI_APP_ICON), IMAGE_ICON,
                                        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
    HICON hicon_small = (HICON)LoadImageA(inst, MAKEINTRESOURCEA(IDI_APP_ICON), IMAGE_ICON,
                                          GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    if (hicon_big) SendMessageA(hwnd, WM_SETICON, ICON_BIG, (LPARAM)hicon_big);
    if (hicon_small) SendMessageA(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)hicon_small);
    if (hicon_big || hicon_small) done = true;
}

/* Sampling and wakeups stay in the exe; the drawing is in ui.c. */
static void frame(cui_ctx *ui, void *user) {
    app_state *s = user;
    apply_window_icon();

    double tick_ms = g_tick_ms[s->tick_index];
    double now = now_ms();
    if (s->force_sample || s->last_sample <= 0.0 || now - s->last_sample >= tick_ms) {
        s->force_sample = false;
        sample_metrics(s, now);
    }

    /* keep the long-term history at one sample per second */
    if (!s->have_sec || now - s->last_sec >= 1000.0) {
        record_long(s);
        s->last_sec = now;
        s->have_sec = true;
    }

    /* wake up for the next sample or the next history second */
    double next = s->last_sample + tick_ms;
    double next_sec = s->last_sec + 1000.0;
    if (next_sec < next) next = next_sec;
    float wait = next > now ? (float)((next - now) / 1000.0) : 0.0f;
    cui_request_wakeup(ui, wait);

#ifdef SERVA_HOT_RELOAD
    hot_swap_ui();
    if (g_ui.frame) g_ui.frame(ui, s, &g_ui_env);
#else
    serva_ui_frame(ui, s, &g_ui_env);
#endif
}

int main(void) {
    static app_state s = { .tick_index = DEFAULT_TICK, .range_index = DEFAULT_RANGE,
                           .speed_choice = -1, .speed_server = -1, .speed_ping_ms = -1 };
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    s.cores = (int)si.dwNumberOfProcessors;

    metrics_init(&s);

#ifdef SERVA_HOT_RELOAD
    /* Debug builds: the UI is in serva_ui.dll and can be reloaded while running. */
    InitializeCriticalSection(&g_hot_lock);
    char ui_path[MAX_PATH], ui_err[512];
    snprintf(ui_path, sizeof ui_path, "%s/Debug/serva_ui.dll", SERVA_BUILD_DIR);
    if (!ui_module_open(ui_path, &g_ui, ui_err, sizeof ui_err)) {
        MessageBoxA(NULL, ui_err, "Serva", MB_OK | MB_ICONERROR);
        return 1;
    }
    InterlockedExchange(&g_hot_run, 1);
    HANDLE hot_handle = CreateThread(NULL, 0, hot_thread, NULL, 0, NULL);
#endif

    WSADATA wsa;
    bool wsa_ok = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    HANDLE ping_handle = NULL;
    if (wsa_ok) {
        InterlockedExchange(&g_ping_run, 1);
        ping_handle = CreateThread(NULL, 0, ping_thread, NULL, 0, NULL);
    }

    InterlockedExchange(&g_temp_run, 1);
    HANDLE temp_handle = CreateThread(NULL, 0, temp_thread, NULL, 0, NULL);

    InterlockedExchange(&g_speed_run, 1);
    HANDLE speed_handle = CreateThread(NULL, 0, speed_thread, &s, 0, NULL);

    int rc = cui_app_run(&(cui_app_desc){
        .title = "Serva " SERVA_VERSION " - System Monitor",
        .width = 1120, .height = 820,
        .theme = CUI_THEME_DARK,
        .accent = CUI_ACCENT_BLUE,
    }, frame, &s);

    InterlockedExchange(&g_ping_run, 0);
    if (ping_handle) {
        WaitForSingleObject(ping_handle, 5000);
        CloseHandle(ping_handle);
    }
    InterlockedExchange(&g_temp_run, 0);
    if (temp_handle) {
        WaitForSingleObject(temp_handle, 5000);
        CloseHandle(temp_handle);
    }
    InterlockedExchange(&g_speed_run, 0);
    if (speed_handle) {
        WaitForSingleObject(speed_handle, 8000);
        CloseHandle(speed_handle);
    }
    if (g_pdh_query) PdhCloseQuery(g_pdh_query);
    if (wsa_ok) WSACleanup();
#ifdef SERVA_HOT_RELOAD
    InterlockedExchange(&g_hot_run, 0);
    if (hot_handle) {
        WaitForSingleObject(hot_handle, 10000);
        CloseHandle(hot_handle);
    }
    if (g_ui.mod) FreeLibrary(g_ui.mod);
    DeleteCriticalSection(&g_hot_lock);
#endif
    return rc;
}
