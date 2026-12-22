/* Serva: all draw code and UI text.
 * Debug builds compile this file into serva_ui.dll, which the app can reload
 * while it runs. Release builds compile it directly into serva.exe. */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cui/cui.h>
#include <cui/cui_app.h>
#include "app.h"
#include "resource.h"
#include <time.h>

/* Value from k seconds ago (0 = newest). */
static int long_index(const app_state *s, int k) {
    int i = (s->l_head - 1 - k) % LONG_SECONDS;
    return i < 0 ? i + LONG_SECONDS : i;
}

/* Averages the long-term history into up to LONG_POINTS points, oldest first. */
static int build_range(const app_state *s, int range_sec, float *cpu, float *gpu, float *mem) {
    int avail = s->l_count < range_sec ? s->l_count : range_sec;
    if (avail <= 0) return 0;
    int bucket = avail > LONG_POINTS ? (avail + LONG_POINTS - 1) / LONG_POINTS : 1;
    int n = (avail + bucket - 1) / bucket;
    for (int j = 0; j < n; j++) {
        int k0 = j * bucket;
        int k1 = k0 + bucket;
        if (k1 > avail) k1 = avail;
        int count = k1 - k0;
        double sc = 0.0, sg = 0.0, sm = 0.0;
        for (int k = k0; k < k1; k++) {
            int i = long_index(s, k);
            sc += s->l_cpu[i];
            sg += s->l_gpu[i];
            sm += s->l_mem[i];
        }
        int out = n - 1 - j;   /* oldest first */
        cpu[out] = (float)(sc / count);
        gpu[out] = (float)(sg / count);
        mem[out] = (float)(sm / count);
    }
    return n;
}

static const float *hist_tail(const float *h, int count) {
    count = count < 0 ? 0 : count > HISTORY ? HISTORY : count;
    return h + (HISTORY - count);
}

/* Copies a chart series for display. Fast ticks give short, noisy samples, so
 * the line is calmed with a moving average of about half a second of samples.
 * Slow ticks (1 s or more) show the raw values. Do not spring-animate a
 * shifting history by index: every new sample moves all points and the curve
 * never settles. */
static void chart_series(const float *in, float *out, int count, double tick_ms) {
    int win = (int)(500.0 / tick_ms + 0.5);
    if (win < 1) win = 1;
    if (win > 9) win = 9;
    for (int i = 0; i < count; i++) {
        int lo = i - win / 2;
        int hi = lo + win;
        if (lo < 0) lo = 0;
        if (hi > count) hi = count;
        double sum = 0.0;
        for (int j = lo; j < hi; j++) sum += in[j];
        out[i] = (float)(sum / (hi - lo));
    }
}

static void fmt_duration(int ms, char *out, size_t cap) {
    if (ms >= 60000 && ms % 60000 == 0) snprintf(out, cap, "%d min", ms / 60000);
    else if (ms >= 1000 && ms % 1000 == 0) snprintf(out, cap, "%d s", ms / 1000);
    else snprintf(out, cap, "%.1f s", ms / 1000.0);
}

/* Network rates come in KB/s. Pick KB/s, MB/s, GB/s or TB/s at 1024 steps so the
 * numbers stay short and easy to read. */
static const char *const g_rate_units[4] = { "KB/s", "MB/s", "GB/s", "TB/s" };
static const double g_rate_div[4] = { 1.0, 1024.0, 1024.0 * 1024.0, 1024.0 * 1024.0 * 1024.0 };

static int rate_unit(double kbs) {
    int u = 0;
    while (kbs >= 1024.0 && u < 3) { kbs /= 1024.0; u++; }
    return u;
}

static void fmt_rate(double kbs, char *out, size_t cap) {
    int u = rate_unit(kbs);
    double v = kbs / g_rate_div[u];
    if (u == 0 && v < 100.0) snprintf(out, cap, "%.1f %s", v, g_rate_units[u]);
    else if (u == 0) snprintf(out, cap, "%.0f %s", v, g_rate_units[u]);
    else snprintf(out, cap, "%.2f %s", v, g_rate_units[u]);
}

/* Sparkline with a fixed top value (0..max), like the built-in one but the shape
 * moves inside a stable scale instead of being rescaled to its own highest value. */
typedef struct {
    float values[HISTORY];
    int count;
    cui_color color;
    float max;
} spark_data;

static void paint_spark(cui_ctx *ui, cui_rect r, void *user) {
    const spark_data *p = user;
    if (p->count < 2) return;
    float lo = 0.0f, hi = p->max;
    if (hi <= lo) {   /* no known top: fit the data like the built-in sparkline */
        hi = lo + 1.0f;
        for (int i = 0; i < p->count; i++)
            if (p->values[i] > hi) hi = p->values[i];
    }
    cui_vec2 pts[HISTORY];
    for (int i = 0; i < p->count; i++) {
        float v = p->values[i];
        if (v < lo) v = lo;
        if (v > hi) v = hi;
        pts[i].x = r.x + 2 + (r.w - 4) * (float)i / (float)(p->count - 1);
        pts[i].y = r.y + 3 + (r.h - 6) * (1 - (v - lo) / (hi - lo));
    }
    cui_draw_polyline(ui, pts, p->count, 1.75f, p->color, false);
    cui_draw_circle(ui, pts[p->count - 1], 3, p->color);
}

static void stat_card(cui_ctx *ui, const char *title, const char *icon, cui_color series,
                      const char *value, const char *detail, const float *hist, int count,
                      const char *badge, cui_tone badge_tone, double tick_ms, float hist_max) {
    cui_card(ui, .pad = 16, .gap = 6, .width = CUI_GROW(1), .min_width = 195) {
        cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER, .width = CUI_FILL) {
            cui_icon(ui, icon, 15, CUI_COLOR_TEXT_SECONDARY);
            cui_text(ui, title, .font = CUI_FONT_MEDIUM, .size = 13, .color = CUI_COLOR_TEXT_SECONDARY,
                     .nowrap = true, .width = CUI_FILL);
            if (badge) cui_badge(ui, badge, .size = CUI_SIZE_SM, .tone = badge_tone);
        }
        cui_text(ui, value, .font = CUI_FONT_DISPLAY, .size = 26, .tabular = true, .nowrap = true);
        if (detail && detail[0])
            cui_text(ui, detail, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
        if (hist && count >= 2) {
            float shown[HISTORY];
            chart_series(hist, shown, count, tick_ms);
            spark_data sd;
            memcpy(sd.values, shown, sizeof(float) * (size_t)count);
            sd.count = count;
            sd.color = cui_color_of(ui, series);
            sd.max = hist_max;
            char id[32];
            snprintf(id, sizeof id, "spark_%s", title);
            cui_canvas(ui, id, CUI_FILL, CUI_PX(28), paint_spark, &sd, sizeof sd);
        }
    }
}

static void info_row(cui_ctx *ui, const char *key, const char *val) {
    cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER, .width = CUI_FILL) {
        cui_text(ui, key, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY,
                 .nowrap = true, .width = CUI_PX(86));
        cui_text(ui, val, .size = 12, .font = CUI_FONT_MEDIUM,
                 .nowrap = true, .tabular = true, .width = CUI_FILL);
    }
}

static void ping_row(cui_ctx *ui, int i, const ui_env *env) {
    LONG status = InterlockedCompareExchange(&env->ping[i].status, 0, 0);
    LONG rtt = InterlockedCompareExchange(&env->ping[i].rtt_ms, 0, 0);

    char badge[32], rtt_text[32], status_text[32], card_id[24], hover_id[24];
    cui_tone tone;
    if (status == 1 && rtt >= 0) {
        if (rtt == 0) snprintf(badge, sizeof badge, "<1 ms");
        else snprintf(badge, sizeof badge, "%ld ms", rtt);
        tone = rtt < 60 ? CUI_TONE_SUCCESS : rtt < 150 ? CUI_TONE_WARNING : CUI_TONE_DANGER;
        snprintf(status_text, sizeof status_text, "Online");
        snprintf(rtt_text, sizeof rtt_text, "%s", badge);
    } else if (status == 0) {
        snprintf(badge, sizeof badge, "Pinging...");
        tone = CUI_TONE_INFO;
        snprintf(status_text, sizeof status_text, "Pinging...");
        snprintf(rtt_text, sizeof rtt_text, "n/a");
    } else if (status == 2) {
        snprintf(badge, sizeof badge, "Timeout");
        tone = CUI_TONE_DANGER;
        snprintf(status_text, sizeof status_text, "Timeout (no reply)");
        snprintf(rtt_text, sizeof rtt_text, "n/a");
    } else {
        snprintf(badge, sizeof badge, "Error");
        tone = CUI_TONE_DANGER;
        snprintf(status_text, sizeof status_text, "Error (could not ping)");
        snprintf(rtt_text, sizeof rtt_text, "n/a");
    }
    snprintf(card_id, sizeof card_id, "pingrow%d", i);
    snprintf(hover_id, sizeof hover_id, "pinginfo%d", i);

    cui_card(ui, .id = card_id, .pad_x = 8, .pad_y = 4, .gap = 8, .dir = CUI_ROW,
             .align = CUI_ALIGN_CENTER, .width = CUI_FILL, .muted = true, .hoverable = true) {
        cui_icon(ui, CUI_ICON_MAP_PIN, 14, CUI_COLOR_TEXT_SECONDARY);
        cui_text(ui, g_ping_names[i], .font = CUI_FONT_MEDIUM, .nowrap = true);
        cui_text(ui, g_ping_hosts[i], .size = 12, .color = CUI_COLOR_TEXT_SECONDARY,
                 .nowrap = true, .tabular = true, .width = CUI_FILL);
        cui_badge(ui, badge, .dot = true, .size = CUI_SIZE_SM, .tone = tone);
    }

    /* Popover with the server details, shown while the pointer rests on the row. */
    cui_hover_card(ui, hover_id, .width = 300, .delay = 0.25f, .placement = CUI_PLACE_LEFT) {
        cui_column(ui, .gap = 8, .width = CUI_FILL) {
            cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER, .width = CUI_FILL) {
                cui_icon(ui, CUI_ICON_MAP_PIN, 14, CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, g_ping_names[i], .font = CUI_FONT_MEDIUM, .nowrap = true, .width = CUI_FILL);
                cui_badge(ui, status_text, .dot = true, .size = CUI_SIZE_SM, .tone = tone);
            }
            cui_secondary(ui, g_ping_desc[i]);
            cui_separator(ui);
            info_row(ui, "Server", g_ping_hosts[i]);
            info_row(ui, "Location", g_ping_names[i]);
            info_row(ui, "Protocol", "ICMP echo (ping)");
            info_row(ui, "Round-trip", rtt_text);
        }
    }
}

/* Title logo: images/logo.png, embedded as raw RGBA in the app resources. */
static cui_texture g_logo_tex = 0;
static bool g_logo_tried = false;

static void load_logo(cui_ctx *ui) {
    if (g_logo_tried) return;
    g_logo_tried = true;
    HRSRC res = FindResourceA(NULL, MAKEINTRESOURCEA(IDR_LOGO_RGBA), RT_RCDATA);
    if (!res || SizeofResource(NULL, res) != SERVA_LOGO_SIZE * SERVA_LOGO_SIZE * 4) return;
    HGLOBAL h = LoadResource(NULL, res);
    const void *px = h ? LockResource(h) : NULL;
    if (!px) return;
    g_logo_tex = cui_image_create(ui, SERVA_LOGO_SIZE, SERVA_LOGO_SIZE, px);
}

/* About dialog: shown while its open flag is true. */
static bool g_about_open = false;

static void about_dialog(cui_ctx *ui) {
    if (!g_about_open) return;
    load_logo(ui);
    cui_dialog(ui, "About Serva", &g_about_open, .width = 420) {
        cui_column(ui, .gap = 8, .align = CUI_ALIGN_CENTER, .width = CUI_FILL) {
            if (g_logo_tex) cui_image(ui, g_logo_tex, .width = CUI_PX(88), .height = CUI_PX(88), .radius = 18);
            cui_heading(ui, "Serva", 2);
            cui_secondary(ui, "Version " SERVA_VERSION " - System Monitor");
            cui_text(ui, "Real-time system monitor for Windows: CPU, GPU, memory, disk, network, ping and speed test.",
                     .size = 13, .color = CUI_COLOR_TEXT_SECONDARY);
            if (cui_link(ui, SERVA_REPO_URL)) cui_app_open_url(SERVA_REPO_URL);
            time_t now = time(NULL);
            struct tm *lt = localtime(&now);
            int year = lt ? lt->tm_year + 1900 : 2026;
            char copyright[64];
            snprintf(copyright, sizeof copyright, "Copyright (c) %d Anes Diaf", year);
            cui_muted(ui, copyright);
        }
        cui_dialog_footer(ui) {
            if (cui_button(ui, "Close")) g_about_open = false;
        }
    }
}

static void header(cui_ctx *ui, app_state *s) {
    load_logo(ui);
    cui_row(ui, .gap = 12, .align = CUI_ALIGN_CENTER, .wrap = true, .width = CUI_FILL) {
        if (g_logo_tex) cui_image(ui, g_logo_tex, .width = CUI_PX(44), .height = CUI_PX(44), .radius = 10);
        cui_column(ui, .gap = 2, .width = CUI_GROW(1), .min_width = 260) {
            cui_heading(ui, "Serva", 2);
            cui_secondary(ui, "System Monitor - CPU, GPU, memory, network, ping and speed test, live");
        }
        cui_row(ui, .gap = 10, .align = CUI_ALIGN_CENTER) {
            cui_text(ui, "Update every", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
            if (cui_segmented(ui, "tick", g_tick_labels, TICK_COUNT, &s->tick_index, .size = CUI_SIZE_SM)) {
                reset_history(s);
                s->force_sample = true;
            }
        }
        char live[48];
        snprintf(live, sizeof live, "Live, %s", g_tick_labels[s->tick_index]);
        cui_badge(ui, live, .tone = CUI_TONE_SUCCESS, .dot = true);
        if (cui_icon_button(ui, CUI_ICON_INFO, .variant = CUI_BUTTON_GHOST, .tooltip = "About Serva")) g_about_open = true;
    }
    about_dialog(ui);
}

/* Formats a temperature x10 into a badge string; shows "Temp n/a" when unknown. */
static const char *temp_badge(LONG t10, char *buf, size_t cap, cui_tone *tone) {
    if (t10 <= 0) {
        *tone = CUI_TONE_NEUTRAL;
        snprintf(buf, cap, "Temp n/a");
        return buf;
    }
    double c = (double)t10 / 10.0;
    snprintf(buf, cap, "%.0f\xC2\xB0" "C", c);
    *tone = c >= 80.0 ? CUI_TONE_DANGER : c >= 60.0 ? CUI_TONE_WARNING : CUI_TONE_SUCCESS;
    return buf;
}

static void stat_cards(cui_ctx *ui, const app_state *s, const ui_env *env) {
    int n = s->hist_count;
    double tick_ms = g_tick_ms[s->tick_index];
    char val[64], det[64], tbuf[16];
    cui_tone ttone = CUI_TONE_NEUTRAL;

    LONG cpu_t = InterlockedCompareExchange(env->cpu_temp10, 0, 0);
    LONG gpu_t = InterlockedCompareExchange(env->gpu_temp10, 0, 0);
    const char *cpu_badge = temp_badge(cpu_t, tbuf, sizeof tbuf, &ttone);
    char cpu_buf[16];
    if (cpu_badge) snprintf(cpu_buf, sizeof cpu_buf, "%s", cpu_badge);
    cui_tone cpu_tone = ttone;
    const char *gpu_badge = temp_badge(gpu_t, tbuf, sizeof tbuf, &ttone);
    char gpu_buf[16];
    if (gpu_badge) snprintf(gpu_buf, sizeof gpu_buf, "%s", gpu_badge);
    cui_tone gpu_tone = ttone;

    cui_row(ui, .gap = 12, .wrap = true, .align = CUI_ALIGN_STRETCH, .width = CUI_FILL) {
        snprintf(val, sizeof val, "%.1f%%", (double)s->cpu_pct);
        snprintf(det, sizeof det, "%d logical processors", s->cores);
        stat_card(ui, "CPU", CUI_ICON_CPU, CUI_COLOR_SERIES(0), val, det, hist_tail(s->cpu_hist, n), n,
                  cpu_badge ? cpu_buf : NULL, cpu_tone, tick_ms, 100.0f);

        if (s->gpu_ok) snprintf(val, sizeof val, "%.1f%%", (double)s->gpu_pct);
        else snprintf(val, sizeof val, "n/a");
        if (s->gpu_mem_ok && s->gpu_vram_ok && s->gpu_vram_total_mb > 0.0f)
            snprintf(det, sizeof det, "%.1f / %.1f GB VRAM", (double)s->gpu_mem_mb / 1024.0, (double)s->gpu_vram_total_mb / 1024.0);
        else if (s->gpu_mem_ok) snprintf(det, sizeof det, "%.0f MB dedicated", (double)s->gpu_mem_mb);
        else snprintf(det, sizeof det, "GPU counters unavailable");
        stat_card(ui, "GPU", CUI_ICON_ZAP, CUI_COLOR_SERIES(1), val, det,
                  s->gpu_ok ? hist_tail(s->gpu_hist, n) : NULL, s->gpu_ok ? n : 0,
                  gpu_badge ? gpu_buf : NULL, gpu_tone, tick_ms, 100.0f);

        snprintf(val, sizeof val, "%.1f%%", (double)s->mem_pct);
        snprintf(det, sizeof det, "%.1f of %.1f GB", s->mem_used_gb, s->mem_total_gb);
        stat_card(ui, "Memory", CUI_ICON_DATABASE, CUI_COLOR_SERIES(2), val, det, hist_tail(s->mem_hist, n), n,
                  NULL, CUI_TONE_NEUTRAL, tick_ms, 100.0f);

        fmt_rate(s->down_kbs, val, sizeof val);
        stat_card(ui, "Download", CUI_ICON_DOWNLOAD, CUI_COLOR_SERIES(3), val, "", hist_tail(s->down_hist, n), n,
                  NULL, CUI_TONE_NEUTRAL, tick_ms, s->net_down_max_kbs);

        fmt_rate(s->up_kbs, val, sizeof val);
        stat_card(ui, "Upload", CUI_ICON_UPLOAD, CUI_COLOR_SERIES(4), val, "", hist_tail(s->up_hist, n), n,
                  NULL, CUI_TONE_NEUTRAL, tick_ms, s->net_up_max_kbs);
    }
}

static void resource_chart(cui_ctx *ui, app_state *s) {
    static float r_cpu[LONG_POINTS], r_gpu[LONG_POINTS], r_mem[LONG_POINTS];

    /* Show only ranges the app uptime can cover (at least 1 min). */
    int avail_ranges = 1;
    for (int i = 1; i < RANGE_COUNT; i++)
        if (s->l_count >= g_range_sec[i]) avail_ranges = i + 1;
    if (s->range_index >= avail_ranges) s->range_index = avail_ranges - 1;

    int range_sec = g_range_sec[s->range_index];
    int avail = s->l_count < range_sec ? s->l_count : range_sec;
    int n = build_range(s, range_sec, r_cpu, r_gpu, r_mem);

    char span[24], sub[128];
    fmt_duration(avail * 1000, span, sizeof span);
    if (avail < range_sec)
        snprintf(sub, sizeof sub, "CPU, GPU and memory since start (%s)", span);
    else
        snprintf(sub, sizeof sub, "CPU, GPU and memory over the last %s", g_range_labels[s->range_index]);

    cui_card(ui, .pad = 16, .gap = 10, .width = CUI_FILL) {
        cui_row(ui, .gap = 12, .align = CUI_ALIGN_CENTER, .wrap = true, .width = CUI_FILL) {
            cui_column(ui, .gap = 2, .width = CUI_GROW(1), .min_width = 220) {
                cui_label(ui, "Resource history");
                cui_secondary(ui, sub);
            }
            cui_segmented(ui, "range", g_range_labels, avail_ranges, &s->range_index, .size = CUI_SIZE_SM);
        }
        if (n >= 2) {
            /* Long-term history is one sample per second already, so show it as is. */
            cui_series series[3] = {
                { "CPU", r_cpu, n, CUI_COLOR_SERIES(0) },
                { "GPU", r_gpu, n, CUI_COLOR_SERIES(1) },
                { "Memory", r_mem, n, CUI_COLOR_SERIES(2) },
            };
            cui_line_chart(ui, "resources", series, 3, .height = 150, .min = 0, .max = 100,
                           .smooth = true, .format = "%.0f%%");
        } else {
            cui_muted(ui, "Collecting samples...");
        }
    }
}

static void disk_card(cui_ctx *ui, const app_state *s) {
    cui_card(ui, .pad = 16, .gap = 10, .width = CUI_FILL) {
        cui_column(ui, .gap = 2) {
            cui_label(ui, "Disks");
            cui_secondary(ui, "Used space on each disk");
        }
        if (s->disk_count == 0) {
            cui_muted(ui, "No disks found");
        } else {
            for (int i = 0; i < s->disk_count; i++) {
                const disk_info *d = &s->disks[i];
                char use[64];
                snprintf(use, sizeof use, "%.1f / %.1f GB  (%.0f%%)", d->used_gb, d->total_gb, (double)d->pct);
                cui_row(ui, .gap = 10, .align = CUI_ALIGN_CENTER, .width = CUI_FILL, .pad_y = 3) {
                    cui_icon(ui, CUI_ICON_SERVER, 14, CUI_COLOR_TEXT_SECONDARY);
                    cui_text(ui, d->name, .font = CUI_FONT_MEDIUM, .nowrap = true);
                    cui_text(ui, d->kind, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY,
                             .nowrap = true, .width = CUI_PX(78));
                    cui_progress(ui, d->pct / 100.0f, .width = CUI_GROW(1), .height = 8,
                                 .tone = d->pct >= 90.0f ? CUI_TONE_DANGER
                                       : d->pct >= 75.0f ? CUI_TONE_WARNING : CUI_TONE_INFO);
                    cui_text(ui, use, .size = 12, .tabular = true, .nowrap = true);
                }
            }
        }
    }
}

static void network_chart(cui_ctx *ui, const app_state *s) {
    int n = s->hist_count;
    double tick_ms = g_tick_ms[s->tick_index];
    char span[24], sub[128];
    fmt_duration((int)(HISTORY * tick_ms + 0.5), span, sizeof span);
    cui_card(ui, .pad = 16, .gap = 10, .width = CUI_GROW(2), .min_width = 320) {
        static float dn[HISTORY], up[HISTORY];
        const char *unit = g_rate_units[0];
        const char *format = "%.0f";
        float nmax = 0.0f;
        if (n >= 2) {
            chart_series(hist_tail(s->down_hist, n), dn, n, tick_ms);
            chart_series(hist_tail(s->up_hist, n), up, n, tick_ms);
            /* Fixed top: the link speed of the active adapters (0 = unknown, fit data). */
            nmax = s->net_down_max_kbs > s->net_up_max_kbs ? s->net_down_max_kbs : s->net_up_max_kbs;
            /* Pick one unit for the whole chart from its top value (or the data when
             * the link speed is unknown), so the axis and the tooltip stay readable. */
            double ref = nmax;
            if (ref <= 0.0) {
                for (int i = 0; i < n; i++) {
                    if (dn[i] > ref) ref = dn[i];
                    if (up[i] > ref) ref = up[i];
                }
            }
            int u = rate_unit(ref);
            double div = g_rate_div[u];
            unit = g_rate_units[u];
            if (u > 0 && ref / div < 10.0) format = "%.2f";
            for (int i = 0; i < n; i++) {
                dn[i] = (float)(dn[i] / div);
                up[i] = (float)(up[i] / div);
                if (nmax > 0.0f) {
                    if (dn[i] > nmax / div) dn[i] = (float)(nmax / div);
                    if (up[i] > nmax / div) up[i] = (float)(nmax / div);
                }
            }
            nmax = (float)(nmax / div);
        }
        snprintf(sub, sizeof sub, "%s over the last %s (one sample every %s)", unit, span,
                 g_tick_labels[s->tick_index]);
        cui_column(ui, .gap = 2) {
            cui_label(ui, "Network throughput");
            cui_secondary(ui, sub);
        }
        if (n >= 2) {
            char dn_name[32], up_name[32];
            snprintf(dn_name, sizeof dn_name, "Down (%s)", unit);
            snprintf(up_name, sizeof up_name, "Up (%s)", unit);
            cui_series series[2] = {
                { dn_name, dn, n, CUI_COLOR_SERIES(3) },
                { up_name, up, n, CUI_COLOR_SERIES(4) },
            };
            cui_line_chart(ui, "network", series, 2, .height = 150, .min = 0, .max = nmax,
                           .smooth = true, .format = format);
        } else {
            cui_muted(ui, "Collecting samples...");
        }
    }
}

static void fmt_mbps(LONG v1000, char *out, size_t cap) {
    if (v1000 <= 0) {
        snprintf(out, cap, "-");
        return;
    }
    double mbps = (double)v1000 / 1000.0;
    if (mbps >= 100.0) snprintf(out, cap, "%.0f Mbps", mbps);
    else if (mbps >= 10.0) snprintf(out, cap, "%.1f Mbps", mbps);
    else snprintf(out, cap, "%.2f Mbps", mbps);
}

static void speed_result(cui_ctx *ui, const char *label, const char *icon, cui_color color,
                         const char *value, const char *detail) {
    cui_column(ui, .gap = 4, .width = CUI_GROW(1), .min_width = 170) {
        cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER, .width = CUI_FILL) {
            cui_icon(ui, icon, 14, color);
            cui_text(ui, label, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
        }
        cui_text(ui, value, .font = CUI_FONT_DISPLAY, .size = 24, .tabular = true, .nowrap = true);
        cui_text(ui, detail, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
    }
}

static void speed_card(cui_ctx *ui, app_state *s) {
    static const char *items[SPEED_SERVER_COUNT + 1];
    static bool items_ready = false;
    if (!items_ready) {
        items[0] = "Nearest (auto)";
        for (int i = 0; i < SPEED_SERVER_COUNT; i++) items[i + 1] = g_speed_servers[i].name;
        items_ready = true;
    }

    LONG running = InterlockedCompareExchange(&s->speed_running, 0, 0);
    LONG phase = InterlockedCompareExchange(&s->speed_phase, 0, 0);
    LONG prog = InterlockedCompareExchange(&s->speed_progress, 0, 0);
    LONG which = InterlockedCompareExchange(&s->speed_server, 0, 0);
    LONG ping_ms = InterlockedCompareExchange(&s->speed_ping_ms, 0, 0);
    LONG down = InterlockedCompareExchange(&s->speed_down1000, 0, 0);
    LONG up = InterlockedCompareExchange(&s->speed_up1000, 0, 0);
    LONG err = InterlockedCompareExchange(&s->speed_error, 0, 0);
    LONG choice = InterlockedCompareExchange(&s->speed_choice, 0, 0);

    char down_txt[32], up_txt[32], down_sub[32], up_sub[32];
    fmt_mbps(down, down_txt, sizeof down_txt);
    fmt_mbps(up, up_txt, sizeof up_txt);
    if (down > 0) snprintf(down_sub, sizeof down_sub, "%.1f MB/s", (double)down / 8000.0);
    else snprintf(down_sub, sizeof down_sub, "Not tested yet");
    if (up > 0) snprintf(up_sub, sizeof up_sub, "%.1f MB/s", (double)up / 8000.0);
    else snprintf(up_sub, sizeof up_sub, "Not tested yet");

    /* server name and state line */
    char srv_name[80], srv_sub[64];
    const char *choice_name = choice >= 0 && choice < SPEED_SERVER_COUNT
                                  ? g_speed_servers[choice].name : "Nearest (auto)";
    if (which >= 0 && which < SPEED_SERVER_COUNT) {
        snprintf(srv_name, sizeof srv_name, "%s", g_speed_servers[which].name);
        if (ping_ms >= 0) snprintf(srv_sub, sizeof srv_sub, "Ping %ld ms", ping_ms);
        else snprintf(srv_sub, sizeof srv_sub, "Ping n/a");
    } else if (running && choice < 0) {
        snprintf(srv_name, sizeof srv_name, "Nearest (auto)");
        snprintf(srv_sub, sizeof srv_sub, "Finding the nearest server...");
    } else {
        snprintf(srv_name, sizeof srv_name, "%s", choice_name);
        snprintf(srv_sub, sizeof srv_sub, "%s", choice < 0 ? "Picked when the test starts" : "Chosen by you");
    }

    const char *phase_text = phase == SPEED_FINDING ? "Finding the nearest server"
                            : phase == SPEED_DOWNLOAD ? "Testing download"
                            : phase == SPEED_UPLOAD ? "Testing upload" : "";
    const char *err_text = err == SPEED_ERR_NO_SERVER ? "No test server answered. Check your Internet connection and try again."
                           : err == SPEED_ERR_DOWNLOAD ? "The download test failed. Try again or pick another server."
                           : err == SPEED_ERR_UPLOAD ? "The upload test failed. Try again or pick another server."
                           : NULL;

    int sel = (int)choice + 1;
    if (sel < 0) sel = 0;
    if (sel > SPEED_SERVER_COUNT) sel = SPEED_SERVER_COUNT;

    cui_card(ui, .pad = 16, .gap = 10, .width = CUI_FILL) {
        cui_row(ui, .gap = 12, .align = CUI_ALIGN_CENTER, .wrap = true, .width = CUI_FILL) {
            cui_icon(ui, CUI_ICON_GLOBE, 16, CUI_COLOR_TEXT_SECONDARY);
            cui_column(ui, .gap = 2, .width = CUI_GROW(1), .min_width = 220) {
                cui_label(ui, "Internet speed");
                cui_secondary(ui, "Max download and upload speed to a test server");
            }
            if (cui_select(ui, "speedserver", items, SPEED_SERVER_COUNT + 1, &sel,
                           .width = CUI_PX(280), .disabled = running != 0)) {
                InterlockedExchange(&s->speed_choice, (LONG)(sel - 1));
            }
            if (cui_button(ui, running ? "Testing..." : "Start test", .icon = CUI_ICON_PLAY,
                           .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                           .loading = running != 0, .disabled = running != 0)) {
                InterlockedExchange(&s->speed_start, 1);
            }
        }
        if (running && phase_text[0]) {
            cui_progress(ui, (float)prog / 1000.0f, .width = CUI_FILL, .height = 8,
                         .tone = CUI_TONE_INFO, .label = phase_text);
        }
        if (!running && err_text) {
            cui_alert(ui, "Speed test failed", .description = err_text, .tone = CUI_TONE_DANGER);
        }
        cui_separator(ui);
        cui_row(ui, .gap = 16, .wrap = true, .align = CUI_ALIGN_STRETCH, .width = CUI_FILL) {
            speed_result(ui, "Download", CUI_ICON_DOWNLOAD, CUI_COLOR_SERIES(3), down_txt, down_sub);
            speed_result(ui, "Upload", CUI_ICON_UPLOAD, CUI_COLOR_SERIES(4), up_txt, up_sub);
            cui_column(ui, .gap = 4, .width = CUI_GROW(1), .min_width = 220) {
                cui_label(ui, "Test server");
                cui_text(ui, srv_name, .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
                cui_secondary(ui, srv_sub);
            }
        }
    }
}

static void ping_card(cui_ctx *ui, const ui_env *env) {
    cui_card(ui, .pad = 16, .gap = 8, .width = CUI_GROW(1), .min_width = 280) {
        cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER, .width = CUI_FILL) {
            cui_label(ui, "Ping");
            cui_secondary(ui, "Round-trip time, about once a second");
        }
        for (int i = 0; i < PING_COUNT; i++) ping_row(ui, i, env);
    }
}

/* Draws one frame of the UI. */
SERVA_UI_API void serva_ui_frame(cui_ctx *ui, app_state *s, const ui_env *env) {
    cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .bg = CUI_COLOR_BACKGROUND) {
        cui_scroll(ui, .id = "main", .width = CUI_FILL, .height = CUI_FILL, .pad = 18, .gap = 10, .fade_edges = true) {
            header(ui, s);
            stat_cards(ui, s, env);
            resource_chart(ui, s);
            disk_card(ui, s);
            cui_row(ui, .gap = 12, .wrap = true, .align = CUI_ALIGN_STRETCH, .width = CUI_FILL) {
                network_chart(ui, s);
                ping_card(ui, env);
            }
            speed_card(ui, s);
        }
    }
}

SERVA_UI_API unsigned int serva_ui_abi(void) {
    return SERVA_UI_ABI;
}

SERVA_UI_API unsigned int serva_ui_state_size(void) {
    return (unsigned int)sizeof(app_state);
}
