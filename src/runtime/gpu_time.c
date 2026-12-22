/*
 * gpu_time.c - where the GPU's time goes, pass by pass (NFSU2_GPU_TIME=1; 2026-12-22, the 4K work).
 *
 * A Direct3D 9 timestamp query is issued at each change of the main render target (SetRenderTarget, index 0) and at
 * each Present; the time between two marks is the GPU time of the pass drawn into the first target. Passes are
 * grouped by their target's size and format (the back buffer, the game's effect targets, its shadow and reflection
 * maps), with the call ordinal of the first one of each group. A frame's queries are read four frames later, without
 * flushing, so measuring does not stall the pipeline; a frame whose results are not in yet, or whose clock was
 * disjoint, is skipped. Logged every 5 s: GPU ms a frame by group, and the GPU frame total.
 */
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nfs_log.h"

#define FRAMES 6
#define MARKS 128
typedef struct { uint32_t w, h, fmt, ord; } label_t;
typedef struct {
    IDirect3DQuery9 *disjoint, *freq, *ts[MARKS];
    label_t lab[MARKS];
    int n, open;
} frame_t;
static frame_t g_f[FRAMES];
static int g_cur, g_on = -1, g_failed;
static IDirect3DDevice9 *g_dev;
static label_t g_lab;   /* the target being drawn into since the last mark */
static int g_ord;

typedef struct { label_t l; double ms; unsigned passes; } group_t;
static group_t g_grp[64];
static int g_ngrp;
static double g_total_ms;
static unsigned g_frames;
static DWORD g_last_log;

static int on(void) {
    if (g_on < 0) { const char *e = getenv("NFSU2_GPU_TIME"); g_on = e && *e == '1'; }
    return g_on && !g_failed;
}

static IDirect3DQuery9 *mk(D3DQUERYTYPE t) {
    IDirect3DQuery9 *q = NULL;
    if (FAILED(IDirect3DDevice9_CreateQuery(g_dev, t, &q))) {
        g_failed = 1;
        NFS_LOG(D3D9, "GPU time: CreateQuery(%d) failed: off", (int)t);
    }
    return q;
}

static void label_of(IDirect3DSurface9 *s, label_t *l) {
    D3DSURFACE_DESC d;
    memset(l, 0, sizeof *l);
    if (s && SUCCEEDED(IDirect3DSurface9_GetDesc(s, &d))) l->w = d.Width, l->h = d.Height, l->fmt = (uint32_t)d.Format;
}

static void mark(void) {
    frame_t *f = &g_f[g_cur];
    if (!f->open || f->n >= MARKS) return;
    if (!f->ts[f->n] && !(f->ts[f->n] = mk(D3DQUERYTYPE_TIMESTAMP))) return;
    IDirect3DQuery9_Issue(f->ts[f->n], D3DISSUE_END);
    f->lab[f->n] = g_lab;
    f->n++;
}

static void add(const label_t *l, double ms) {
    int i;
    for (i = 0; i < g_ngrp; i++)
        if (g_grp[i].l.w == l->w && g_grp[i].l.h == l->h && g_grp[i].l.fmt == l->fmt && g_grp[i].l.ord == l->ord) break;
    if (i == g_ngrp) { if (g_ngrp == 64) return; memset(&g_grp[i], 0, sizeof g_grp[i]); g_grp[i].l = *l; g_ngrp++; }
    g_grp[i].ms += ms;
    g_grp[i].passes++;
}

/* the frame issued FRAMES-1 frames ago, if its results are in */
static void collect(frame_t *f) {
    if (!f->open || f->n < 2) { f->open = 0; return; }
    BOOL dj = TRUE;
    UINT64 freq = 0, t[MARKS];
    if (IDirect3DQuery9_GetData(f->disjoint, &dj, sizeof dj, 0) != S_OK || dj) { f->open = 0; return; }
    if (IDirect3DQuery9_GetData(f->freq, &freq, sizeof freq, 0) != S_OK || !freq) { f->open = 0; return; }
    for (int i = 0; i < f->n; i++)
        if (IDirect3DQuery9_GetData(f->ts[i], &t[i], sizeof t[i], 0) != S_OK) { f->open = 0; return; }
    for (int i = 0; i + 1 < f->n; i++) add(&f->lab[i], (double)(t[i + 1] - t[i]) * 1000.0 / (double)freq);
    g_total_ms += (double)(t[f->n - 1] - t[0]) * 1000.0 / (double)freq;
    g_frames++;
    f->open = 0;
}

static int cmp(const void *a, const void *b) {
    double x = ((const group_t *)a)->ms, y = ((const group_t *)b)->ms;
    return x < y ? 1 : x > y ? -1 : 0;
}

static void report(void) {
    DWORD now = GetTickCount();
    if (!g_last_log) g_last_log = now;
    if (now - g_last_log < 5000 || !g_frames) return;
    g_last_log = now;
    qsort(g_grp, (size_t)g_ngrp, sizeof g_grp[0], cmp);
    char line[2000]; int o = 0;
    for (int i = 0; i < g_ngrp && i < 16 && o < 1500; i++)
        o += snprintf(line + o, sizeof line - o, " | pass #%u into %ux%u fmt %u: %.2f ms (in %.0f%% of frames)",
                      g_grp[i].l.ord, g_grp[i].l.w, g_grp[i].l.h, g_grp[i].l.fmt, g_grp[i].ms / g_frames,
                      100.0 * g_grp[i].passes / g_frames);
    NFS_LOG(D3D9, "[gpu 5 s] %u frames, GPU %.2f ms a frame (first mark to Present)%s", g_frames, g_total_ms / g_frames, line);
    g_ngrp = 0; g_total_ms = 0; g_frames = 0;
}

/* (NFSU2_GPU_PASS=<n>[@<frame>]: once, after 2000 frames or <frame>, the bridged device calls made in pass n are logged with their
 * arguments; draws and other direct calls do not pass here) */
static int g_pass_log = -2, g_pass_last = -1, g_pass_frame = 2000, g_frames_seen, g_pass_logged;
static int pass_log_now(void) {
    if (g_pass_log == -2) { const char *e = getenv("NFSU2_GPU_PASS"), *at = e ? strchr(e, '@') : NULL; g_pass_log = e ? atoi(e) : -1; if (at) g_pass_frame = atoi(at + 1);
        const char *dash = e ? strchr(e, '-') : NULL; g_pass_last = dash && (!at || dash < at) ? atoi(dash + 1) : g_pass_log; }
    return g_pass_log >= 0 && !g_pass_logged && g_frames_seen == g_pass_frame && g_ord >= g_pass_log && g_ord <= g_pass_last;
}
void nfs_gpu_call(const char *name, const uint32_t *a, uint32_t ret) {
    if (!on() || !pass_log_now()) return;
    char sd[96] = "";
    uint32_t s = !strcmp(name, "SetDepthStencilSurface") ? a[1] : !strcmp(name, "SetRenderTarget") ? a[2] : 0;
    D3DSURFACE_DESC d;
    if (s && SUCCEEDED(IDirect3DSurface9_GetDesc((IDirect3DSurface9 *)(uintptr_t)s, &d)))
        snprintf(sd, sizeof sd, " [%ux%u fmt %u msaa %u q %u]", d.Width, d.Height, (unsigned)d.Format, (unsigned)d.MultiSampleType, (unsigned)d.MultiSampleQuality);
    NFS_LOG(D3D9, "pass %d: %s(%08X %08X %08X %08X %08X %08X) -> %08X%s", g_ord, name, a[1], a[2], a[3], a[4], a[5], a[6], ret, sd);
}

/* a named point in our own post-processing (post_fx.cpp): what follows is labelled pass #<900 + id> */
void nfs_gpu_post_mark(int id) {
    if (!on() || !g_dev) return;
    mark();
    g_lab.w = g_lab.h = g_lab.fmt = 0;
    g_lab.ord = (uint32_t)(900 + id);
}

/* SetRenderTarget(index 0, surface) just succeeded */
void nfs_gpu_rt(void *dev, uint32_t index, void *surface) {
    if (!on() || index || !dev) return;
    g_dev = (IDirect3DDevice9 *)dev;
    mark();
    label_of((IDirect3DSurface9 *)surface, &g_lab);
    g_lab.ord = (uint32_t)++g_ord;
}

/* before the real Present */
void nfs_gpu_present(void *dev) {
    if (!on() || !dev) return;
    g_dev = (IDirect3DDevice9 *)dev;
    frame_t *f = &g_f[g_cur];
    if (f->open) {
        mark();
        IDirect3DQuery9_Issue(f->disjoint, D3DISSUE_END);
        IDirect3DQuery9_Issue(f->freq, D3DISSUE_END);
    }
    if (g_frames_seen++ == g_pass_frame && g_pass_log >= 0) g_pass_logged = 1;
    g_cur = (g_cur + 1) % FRAMES;
    collect(&g_f[g_cur]);   /* (the oldest frame: FRAMES-1 Presents ago) */
    report();
    /* open the next frame: its first mark labels the back buffer until the game switches target */
    f = &g_f[g_cur];
    if (!f->disjoint && !(f->disjoint = mk(D3DQUERYTYPE_TIMESTAMPDISJOINT))) return;
    if (!f->freq && !(f->freq = mk(D3DQUERYTYPE_TIMESTAMPFREQ))) return;
    IDirect3DQuery9_Issue(f->disjoint, D3DISSUE_BEGIN);
    f->n = 0; f->open = 1; g_ord = 0;
    IDirect3DSurface9 *bb = NULL;
    if (SUCCEEDED(IDirect3DDevice9_GetRenderTarget(g_dev, 0, &bb))) { label_of(bb, &g_lab); IDirect3DSurface9_Release(bb); }
    g_lab.ord = 0;
    mark();
}

/* before Reset: the queries are lost with the device's default-pool objects (they are not; queries survive Reset in
 * D3D9, but results across it are meaningless) */
void nfs_gpu_reset(void) {
    for (int i = 0; i < FRAMES; i++) g_f[i].open = 0;
}
