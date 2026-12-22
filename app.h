/* Serva: shared types and constants for the app (main.c) and the UI (ui.c). */
#ifndef SERVA_APP_H
#define SERVA_APP_H

#define SERVA_VERSION "0.1"
#define SERVA_REPO_URL "https://github.com/anesdiaf/serva"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include <cui/cui.h>

#define HISTORY 60
#define PING_COUNT 7

/* Long-term history: one sample per second, kept for up to 12 hours. */
#define LONG_SECONDS (12 * 3600)
#define LONG_POINTS 120

/* History ranges the user can view. Only ranges within the app uptime show. */
#define RANGE_COUNT 7
static const char *const g_range_labels[RANGE_COUNT] = {
    "1 min", "10 min", "30 min", "1 hour", "2 hours", "6 hours", "12 hours"
};
static const int g_range_sec[RANGE_COUNT] = { 60, 600, 1800, 3600, 7200, 21600, 43200 };
#define DEFAULT_RANGE 0

/* Update intervals the user can choose. Pings keep their own fixed pace. */
#define TICK_COUNT 5
static const char *const g_tick_labels[TICK_COUNT] = { "0.1 s", "1 s", "10 s", "20 s", "60 s" };
static const double g_tick_ms[TICK_COUNT] = {
    100.0, 1000.0, 10000.0, 20000.0, 60000.0
};
#define DEFAULT_TICK 1

/* Ping test servers. Change them here; host names work too. */
static const char *const g_ping_names[PING_COUNT] = { "Spain", "Italy", "Texas", "California", "Saudi Arabia", "UK", "Germany" };
static const char *const g_ping_hosts[PING_COUNT] = {
    "62.14.196.46",    /* Telefonica DNS, Spain */
    "212.216.112.112", /* Telecom Italia DNS, Italy */
    "129.7.1.66",      /* University of Houston time server, Texas */
    "66.109.6.12",     /* Cox DNS, California */
    "94.230.192.1",    /* Mobily DNS, Saudi Arabia */
    "195.92.195.94",   /* BT DNS, UK */
    "217.237.150.51",  /* Deutsche Telekom DNS, Germany */
};
static const char *const g_ping_desc[PING_COUNT] = {
    "Telefonica DNS server, Spain",
    "Telecom Italia DNS server, Italy",
    "University of Houston time server, Texas",
    "Cox DNS server, California",
    "Mobily DNS server, Saudi Arabia",
    "BT DNS server, United Kingdom",
    "Deutsche Telekom DNS server, Germany",
};

typedef struct {
    volatile LONG status;  /* 0 pinging, 1 ok, 2 timeout, 3 error */
    volatile LONG rtt_ms;
} ping_slot;

/* Speed test servers (LibreSpeed compatible). The app tests the download and
 * upload speed against one of them. "Nearest" picks the server with the
 * lowest ping when a test starts. */
#define SPEED_SERVER_COUNT 10
typedef struct {
    const char *name;   /* shown in the server list */
    const char *base;   /* base URL of the server */
    const char *dl;     /* download path, relative to base */
    const char *ul;     /* upload and ping path, relative to base */
} speed_server;
static const speed_server g_speed_servers[SPEED_SERVER_COUNT] = {
    { "Amsterdam, Netherlands (Clouvider)", "https://ams.speedtest.clouvider.net/backend", "garbage.php", "empty.php" },
    { "Belgrade, Serbia (SOX)", "https://speedtest1.sox.rs/librespeed/", "backend/garbage.php", "backend/empty.php" },
    { "Frankfurt, Germany (Clouvider)", "https://fra.speedtest.clouvider.net/backend", "garbage.php", "empty.php" },
    { "Frankfurt, Germany (FS IT-Systeme)", "https://speed.fs-it.systems/", "backend/garbage.php", "backend/empty.php" },
    { "Helsinki, Finland (Hetzner)", "https://www.librespeed.fi/", "backend/garbage.php", "backend/empty.php" },
    { "London, England (Clouvider)", "https://lon.speedtest.clouvider.net/backend", "garbage.php", "empty.php" },
    { "New York, USA (Clouvider)", "https://nyc.speedtest.clouvider.net/backend", "garbage.php", "empty.php" },
    { "Los Angeles, USA (Sharktech)", "https://laxspeed.sharktech.net", "backend/garbage.php", "backend/empty.php" },
    { "Chicago, USA (Sharktech)", "https://chispeed.sharktech.net", "backend/garbage.php", "backend/empty.php" },
    { "Tokyo, Japan (A573)", "https://librespeed.a573.net/", "backend/garbage.php", "backend/empty.php" },
};

/* Phases of the internet speed test. */
enum {
    SPEED_IDLE = 0,
    SPEED_FINDING = 1,   /* ping every server to find the nearest */
    SPEED_DOWNLOAD = 2,
    SPEED_UPLOAD = 3,
    SPEED_DONE = 4,
    SPEED_FAILED = 5,
};
/* Reasons a speed test failed. */
enum {
    SPEED_ERR_NONE = 0,
    SPEED_ERR_NO_SERVER = 1,
    SPEED_ERR_DOWNLOAD = 2,
    SPEED_ERR_UPLOAD = 3,
};

#define MAX_DISKS 16
typedef struct {
    char name[8];        /* drive letter, e.g. "C:" */
    const char *kind;    /* Local disk, Removable, RAM disk */
    double used_gb;
    double total_gb;
    float pct;
} disk_info;

typedef struct {
    /* latest values */
    float cpu_pct;
    float gpu_pct;
    float gpu_mem_mb;
    float gpu_vram_total_mb;
    bool gpu_ok;
    bool gpu_mem_ok;
    bool gpu_vram_ok;
    float mem_pct;
    double mem_used_gb;
    double mem_total_gb;
    float down_kbs;
    float up_kbs;
    float net_down_max_kbs;  /* link speed of active adapters; 0 = unknown */
    float net_up_max_kbs;
    int cores;

    /* history: newest sample at the end, last hist_count values are valid */
    float cpu_hist[HISTORY];
    float gpu_hist[HISTORY];
    float mem_hist[HISTORY];
    float down_hist[HISTORY];
    float up_hist[HISTORY];
    int hist_count;

    /* long-term history ring buffer: one sample per second, newest at l_head - 1 */
    float l_cpu[LONG_SECONDS];
    float l_gpu[LONG_SECONDS];
    float l_mem[LONG_SECONDS];
    float l_down[LONG_SECONDS];
    float l_up[LONG_SECONDS];
    int l_head;
    int l_count;
    double last_sec;
    bool have_sec;
    int range_index;

    /* sampling state (times in milliseconds from the high-resolution clock) */
    int tick_index;
    bool force_sample;
    double last_sample;
    bool have_cpu;
    ULONGLONG prev_idle, prev_kernel, prev_user;
    bool have_net;
    ULONGLONG prev_in, prev_out;

    /* disk usage per drive */
    disk_info disks[MAX_DISKS];
    int disk_count;

    /* internet speed test: set by the UI, run by the speed test thread */
    volatile LONG speed_choice;    /* -1 = nearest (auto), else server index */
    volatile LONG speed_start;     /* 1 requests a test */
    volatile LONG speed_running;   /* 1 while a test runs */
    volatile LONG speed_phase;     /* SPEED_* values */
    volatile LONG speed_progress;  /* 0..1000 in the current phase */
    volatile LONG speed_server;    /* server index in use, -1 = none */
    volatile LONG speed_ping_ms;   /* ping to the server in use, -1 = unknown */
    volatile LONG speed_down1000;  /* download speed in Mbps x 1000 */
    volatile LONG speed_up1000;    /* upload speed in Mbps x 1000 */
    volatile LONG speed_error;     /* SPEED_ERR_* value */
} app_state;

/* Data owned by the exe that the UI reads. */
typedef struct {
    volatile LONG *cpu_temp10;
    volatile LONG *gpu_temp10;
    ping_slot *ping;   /* PING_COUNT slots */
} ui_env;

static void push_hist(float *h, float v) {
    memmove(h, h + 1, (HISTORY - 1) * sizeof(float));
    h[HISTORY - 1] = v;
}

/* Clears the history and starts it with one point from the current values. */
static void reset_history(app_state *s) {
    memset(s->cpu_hist, 0, sizeof s->cpu_hist);
    memset(s->gpu_hist, 0, sizeof s->gpu_hist);
    memset(s->mem_hist, 0, sizeof s->mem_hist);
    memset(s->down_hist, 0, sizeof s->down_hist);
    memset(s->up_hist, 0, sizeof s->up_hist);
    push_hist(s->cpu_hist, s->cpu_pct);
    push_hist(s->gpu_hist, s->gpu_ok ? s->gpu_pct : 0.0f);
    push_hist(s->mem_hist, s->mem_pct);
    push_hist(s->down_hist, s->down_kbs);
    push_hist(s->up_hist, s->up_kbs);
    s->hist_count = 1;
}

/* UI interface. Debug builds load ui.c from serva_ui.dll; Release links it in. */
#define SERVA_UI_ABI 1
#ifdef SERVA_UI_EXPORTS
#define SERVA_UI_API __declspec(dllexport)
#else
#define SERVA_UI_API
#endif
typedef void (*serva_ui_frame_fn)(cui_ctx *ui, app_state *s, const ui_env *env);
SERVA_UI_API void serva_ui_frame(cui_ctx *ui, app_state *s, const ui_env *env);

#endif /* SERVA_APP_H */
