/*
 * perf.c - frame profiler (NFSU2_PERF=1; off otherwise, one flag test per native call).
 *
 * Every NFSU2_PERF_SEC seconds (default 5) the log gets [perf] lines:
 *   frames   Present-to-Present periods: fps, median, p95, p99, max, share over 16.7 / 33 / 50 ms; time in Present
 *            (Present blocks when the GPU is three frames behind: a long time there means the GPU limits the frame)
 *   native   calls through the bridge a frame and their time on the presenting thread; the top targets by time
 *   lock     native32's machine lock per thread: held, waited (% of the window), handovers a frame
 *   threads  CPU time per thread of this process (% of one core)
 *   mem      working set, private bytes, page faults a second
 * The method is coding_workflow's book chapter 33 ("Per-frame stage times", "Frame-time distributions"): find what
 * limits the frame before changing anything; compare medians of runs that carry the same aids.
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <intrin.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native32.h"
#include "nfs_log.h"
extern uint32_t g_cur_func;
#pragma comment(lib, "psapi.lib")

int g_nfs_perf, g_nfs_perf_full;
extern uint64_t g_direct_ticks[], g_direct_calls[];
const char *nfs_d3d9_method_name(int i);

/* ---- native calls: count and ticks per target, two tables flipped by the reporter ---- */
#define NTAB 2048
typedef struct { uint32_t fn, tid; uint32_t n; uint64_t ticks; } ent_t;
static ent_t g_tab[2][NTAB];
static volatile LONG g_side;
static __declspec(thread) uint64_t t_stack[16];
static __declspec(thread) int t_depth;
static DWORD g_render_tid;
static uint64_t g_render_native[2];   /* ticks in native calls on the presenting thread */
static uint32_t g_render_calls[2];

/* ---- frames ---- */
#define NFRAMES 8192
static uint64_t g_frame_at, g_present_in;
static uint32_t g_period[2][NFRAMES], g_nperiod[2];   /* microseconds */
static uint64_t g_in_present[2];

static double g_tsc_per_us = 1000.0;

/* The render thread's waits by call site: the lifted function that called, the handle (or Sleep's ms), the time. */
#define NWAIT 256
typedef struct { uint32_t fn, from, handle, n; uint64_t ticks; } wait_t;
static wait_t g_wait[2][NWAIT];
static __declspec(thread) uint32_t t_from[16], t_a0[16];
static uint32_t g_fn_wfso, g_fn_wfmo, g_fn_sleep;

/* NFSU2_PERF=2: frame times only. The full aid costs ~5% of the frame itself (two rdtsc and a table entry per
 * native call, the lock statistics); this mode times Present to Present and nothing else, to measure the game's
 * own speed. */
static int g_frames_only;

void nfs_perf_pre(uint32_t fn, const uint32_t *a) {
    if (g_frames_only) return;
    if (t_depth < 16) { t_from[t_depth] = g_cur_func; t_a0[t_depth] = a[0]; t_stack[t_depth] = __rdtsc(); }
    t_depth++;
}

/* A native target outside every module (code made at run time?): say once what memory it is and who calls it. */
static void name_unknown_target(uint32_t fn, uint32_t from) {
    HMODULE mod;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(uintptr_t)fn, &mod))
        return;   /* (inside a module: d3d9_trace.c names it) */
    MEMORY_BASIC_INFORMATION mbi;
    char what[160] = "?";
    if (VirtualQuery((void *)(uintptr_t)fn, &mbi, sizeof mbi))
        snprintf(what, sizeof what, "region %08X+%X (allocation %08X), protect %lX, type %s", (unsigned)(uintptr_t)mbi.BaseAddress,
                 (unsigned)mbi.RegionSize, (unsigned)(uintptr_t)mbi.AllocationBase, mbi.Protect,
                 mbi.Type == MEM_IMAGE ? "image" : mbi.Type == MEM_PRIVATE ? "private" : mbi.Type == MEM_MAPPED ? "mapped" : "?");
    const uint8_t *b = (const uint8_t *)(uintptr_t)fn;
    NFS_LOG(CPU, "[perf] unnamed native target %08X from sub_%08X on t%lu: %s; bytes %02X %02X %02X %02X %02X %02X %02X %02X",
            fn, from, GetCurrentThreadId(), what, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
/* (d3d9_trace.c's post, which runs next, names it) */
}

/* Sound starvation: each thread's DirectSound calls. A sound thread writes ahead into a looping buffer a few calls
 * each time it runs; if it makes none for longer than the buffer holds, the sound runs dry (a cut-out). Every silence
 * over 100 ms is logged with its time since start. */
static uint32_t g_ds_lo, g_ds_hi, g_ds_probe;
static uint64_t g_t0;
static struct { DWORD tid; uint64_t last; volatile LONG n; } g_ds[8];
static void sound_gap(uint32_t fn, DWORD me, uint64_t now) {
    if (!g_ds_hi) {
        if ((g_ds_probe++ & 255) != 0) return;
        HMODULE m = GetModuleHandleA("dsound.dll");
        if (!m) return;
        g_ds_lo = (uint32_t)(uintptr_t)m;
        g_ds_hi = g_ds_lo + ((IMAGE_NT_HEADERS32 *)((char *)m + ((IMAGE_DOS_HEADER *)m)->e_lfanew))->OptionalHeader.SizeOfImage;
    }
    if (fn < g_ds_lo || fn >= g_ds_hi) return;
    int k;
    for (k = 0; k < 8 && g_ds[k].tid && g_ds[k].tid != me; k++) ;
    if (k == 8) return;
    if (g_ds[k].tid == me && g_ds[k].last) {
        double ms = (now - g_ds[k].last) / g_tsc_per_us / 1e3;
        if (ms > 100) NFS_LOG(CPU, "[perf] sound: t%lu made no DirectSound call for %.0f ms (until %.1f s after start)",
                              me, ms, (now - g_t0) / g_tsc_per_us / 1e6);
    }
    g_ds[k].tid = me; g_ds[k].last = now; InterlockedIncrement(&g_ds[k].n);
}

void nfs_perf_post(uint32_t fn, int is_present) {
    uint64_t now = __rdtsc();
    if (g_frames_only) {
        if (is_present) {
            int s = g_side;
            if (g_frame_at && g_nperiod[s] < NFRAMES) g_period[s][g_nperiod[s]++] = (uint32_t)((now - g_frame_at) / g_tsc_per_us);
            g_frame_at = now;
        }
        return;
    }
    if (--t_depth < 0) { t_depth = 0; return; }
    if (t_depth >= 16) return;
    uint64_t dt = now - t_stack[t_depth];
    int s = g_side;
    /* (post runs with the machine held: the tables need no lock of their own) */
    DWORD me = GetCurrentThreadId();
    if (is_present) g_render_tid = me;
    sound_gap(fn, me, now);
    if (!native32_name(fn)) name_unknown_target(fn, t_from[t_depth]);
    uint32_t h = ((fn ^ me) * 2654435761u) >> 21;
    for (int k = 0; k < NTAB; k++, h = (h + 1) & (NTAB - 1)) {
        ent_t *e = &g_tab[s][h];
        if ((e->fn == fn && e->tid == me) || !e->fn) { e->fn = fn; e->tid = me; e->n++; e->ticks += dt; break; }
    }
    if (is_present) {
        g_in_present[s] += dt;
        if (g_frame_at && g_nperiod[s] < NFRAMES)
            g_period[s][g_nperiod[s]++] = (uint32_t)((now - g_frame_at) / g_tsc_per_us);
        g_frame_at = now;
    }
    if (me == g_render_tid) {
        g_render_native[s] += dt; g_render_calls[s]++;
        if (!g_fn_wfso) {
            HMODULE k32 = GetModuleHandleA("kernel32.dll");
            g_fn_wfso = (uint32_t)(uintptr_t)GetProcAddress(k32, "WaitForSingleObject");
            g_fn_wfmo = (uint32_t)(uintptr_t)GetProcAddress(k32, "WaitForMultipleObjects");
            g_fn_sleep = (uint32_t)(uintptr_t)GetProcAddress(k32, "Sleep");
        }
        if (fn == g_fn_wfso || fn == g_fn_wfmo || fn == g_fn_sleep) {
            uint32_t from = t_from[t_depth], hd = t_a0[t_depth];
            for (uint32_t k = 0, i = ((from ^ hd ^ fn) * 2654435761u) >> 24; k < NWAIT; k++, i = (i + 1) & (NWAIT - 1)) {
                wait_t *w = &g_wait[s][i];
                if ((w->fn == fn && w->from == from && w->handle == hd) || !w->fn) {
                    w->fn = fn; w->from = from; w->handle = hd; w->n++; w->ticks += dt; break;
                }
            }
        }
    }
}

static int cmp_wait(const void *a, const void *b) {
    const wait_t *x = a, *y = b;
    return x->ticks < y->ticks ? 1 : x->ticks > y->ticks ? -1 : 0;
}
static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}
static int cmp_n(const void *a, const void *b) {
    const ent_t *x = a, *y = b;
    return x->n < y->n ? 1 : x->n > y->n ? -1 : 0;
}
static int cmp_ticks(const void *a, const void *b) {
    const ent_t *x = a, *y = b;
    return x->ticks < y->ticks ? 1 : x->ticks > y->ticks ? -1 : 0;
}

/* per-thread CPU time */
#define NTHR 64
static struct { DWORD tid; uint64_t cpu; } g_thr[NTHR];
static int g_nthr;

static void report_threads(double secs, char *out, size_t cap) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    struct { DWORD tid; double pct; } row[NTHR];
    int nrow = 0;
    THREADENTRY32 te = { sizeof te };
    DWORD pid = GetCurrentProcessId();
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid) continue;
        HANDLE th = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
        if (!th) continue;
        FILETIME c, x, k, u;
        if (GetThreadTimes(th, &c, &x, &k, &u)) {
            uint64_t cpu = ((uint64_t)k.dwHighDateTime << 32 | k.dwLowDateTime) +
                           ((uint64_t)u.dwHighDateTime << 32 | u.dwLowDateTime);
            int i;
            for (i = 0; i < g_nthr; i++) if (g_thr[i].tid == te.th32ThreadID) break;
            if (i == g_nthr && g_nthr < NTHR) { g_thr[g_nthr].tid = te.th32ThreadID; g_thr[g_nthr].cpu = cpu; g_nthr++; }
            else if (i < g_nthr) {
                double pct = (cpu - g_thr[i].cpu) / 1e5 / secs;   /* 100 ns units -> % of one core */
                g_thr[i].cpu = cpu;
                if (pct >= 1.0 && nrow < NTHR) { row[nrow].tid = te.th32ThreadID; row[nrow].pct = pct; nrow++; }
            }
        }
        CloseHandle(th);
    }
    CloseHandle(snap);
    for (int a = 0; a < nrow; a++)        /* (few rows: a selection sort) */
        for (int b = a + 1; b < nrow; b++)
            if (row[b].pct > row[a].pct) { DWORD t = row[a].tid; double p = row[a].pct; row[a] = row[b]; row[b].tid = t; row[b].pct = p; }
    size_t len = 0;
    for (int a = 0; a < nrow && a < 10 && len + 40 < cap; a++)
        len += snprintf(out + len, cap - len, " t%lu%s %.0f%%", row[a].tid, row[a].tid == g_render_tid ? "(render)" : "", row[a].pct);
}

static DWORD WINAPI reporter(void *p) {
    (void)p;
    const char *e = getenv("NFSU2_PERF_SEC");
    int sec = e ? atoi(e) : 5;
    if (sec < 1) sec = 5;
    LARGE_INTEGER qf, q0, q1;
    QueryPerformanceFrequency(&qf);
    QueryPerformanceCounter(&q0);
    uint64_t r0 = __rdtsc();
    native32_lockstat_t ls0[NATIVE32_LOCKSTAT_MAX];
    memcpy(ls0, (void *)native32_lockstat, sizeof ls0);
    PROCESS_MEMORY_COUNTERS_EX pm0 = { sizeof pm0 };
    GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pm0, sizeof pm0);
    char thr[600];
    report_threads(1, thr, sizeof thr);
    static uint32_t per[NFRAMES];
    static ent_t top[NTAB];
    for (;;) {
        Sleep(sec * 1000);
        QueryPerformanceCounter(&q1);
        uint64_t r1 = __rdtsc();
        double secs = (double)(q1.QuadPart - q0.QuadPart) / qf.QuadPart;
        g_tsc_per_us = (r1 - r0) / (secs * 1e6);
        q0 = q1; r0 = r1;
        int s = g_side;
        InterlockedExchange(&g_side, !s);
        Sleep(20);   /* (a post already past its g_side read finishes on the old side) */

        uint32_t n = g_nperiod[s];
        memcpy(per, g_period[s], n * sizeof *per);
        qsort(per, n, sizeof *per, cmp_u32);
        double sum = 0; uint32_t over16 = 0, over33 = 0, over50 = 0;
        for (uint32_t i = 0; i < n; i++) { sum += per[i]; over16 += per[i] > 16667; over33 += per[i] > 33333; over50 += per[i] > 50000; }
        double fr = n ? n : 1;
        NFS_LOG(CPU, "[perf] %.1f s: %u frames %.1f fps | ms median %.1f p95 %.1f p99 %.1f max %.1f | over 16.7 ms %.1f%%, over 33 ms %.1f%%, over 50 ms %.1f%% | in Present %.2f ms/frame",
                secs, n, n / secs, n ? per[n / 2] / 1e3 : 0, n ? per[n * 95 / 100] / 1e3 : 0, n ? per[n * 99 / 100] / 1e3 : 0,
                n ? per[n - 1] / 1e3 : 0, 100.0 * over16 / fr, 100.0 * over33 / fr, 100.0 * over50 / fr, g_in_present[s] / g_tsc_per_us / 1e3 / fr);
        if (g_frames_only) { g_nperiod[s] = 0; nfs_log_flush(); continue; }

        /* native calls: the render thread's by time and by count, the other threads' by time */
        uint64_t calls = 0;
        for (int i = 0; i < NTAB; i++) calls += g_tab[s][i].n;
        char line[1400]; size_t len;
        for (int pass = 0; pass < 3; pass++) {
            int nt = 0;
            for (int i = 0; i < NTAB; i++)
                if (g_tab[s][i].fn && (g_tab[s][i].tid == g_render_tid) == (pass < 2)) top[nt++] = g_tab[s][i];
            qsort(top, nt, sizeof *top, pass == 1 ? cmp_n : cmp_ticks);
            len = 0;
            if (pass == 0)
                len += snprintf(line, sizeof line, "[perf] native: %.0f calls/frame (%.0f/s); render thread %.1f ms/frame in %.0f calls; by time (ms/frame, calls/frame):",
                                calls / fr, calls / secs, g_render_native[s] / g_tsc_per_us / 1e3 / fr, g_render_calls[s] / fr);
            else len += snprintf(line, sizeof line, pass == 1 ? "[perf] native, render thread by count:" : "[perf] native, other threads by time:");
            for (int i = 0; i < nt && i < 14 && len + 100 < sizeof line; i++) {
                const char *nm = native32_name(top[i].fn);
                char un[16];
                if (!nm) { snprintf(un, sizeof un, "@%08X", top[i].fn); nm = un; }
                if (pass == 2) len += snprintf(line + len, sizeof line - len, " t%u", top[i].tid);
                len += snprintf(line + len, sizeof line - len, " %s %.2f/%.0f", nm, top[i].ticks / g_tsc_per_us / 1e3 / fr, top[i].n / fr);
            }
            NFS_LOG(CPU, "%s", line);
        }
        {   /* the direct device calls (no bridge, so not in the lines above): by time */
            static uint64_t dt0[122], dn0[122];
            struct { int i; uint64_t t, n; } d[122]; int nd = 0;
            for (int i = 0; i < 122; i++) {
                uint64_t ti = g_direct_ticks[i], ni = g_direct_calls[i];
                if (ni > dn0[i]) { d[nd].i = i; d[nd].t = ti - dt0[i]; d[nd].n = ni - dn0[i]; nd++; }
                dt0[i] = ti; dn0[i] = ni;
            }
            for (int a = 1; a < nd; a++) for (int b = a; b > 0 && d[b].t > d[b - 1].t; b--) { int ti = d[b].i; uint64_t tt = d[b].t, tn = d[b].n;
                d[b].i = d[b - 1].i; d[b].t = d[b - 1].t; d[b].n = d[b - 1].n; d[b - 1].i = ti; d[b - 1].t = tt; d[b - 1].n = tn; }
            uint64_t all = 0; for (int i = 0; i < nd; i++) all += d[i].t;
            len = snprintf(line, sizeof line, "[perf] direct device calls %.2f ms/frame (ms/frame, calls/frame):", all / g_tsc_per_us / 1e3 / fr);
            for (int i = 0; i < nd && i < 12 && len + 100 < sizeof line; i++)
                len += snprintf(line + len, sizeof line - len, " %s %.2f/%.0f", nfs_d3d9_method_name(d[i].i), d[i].t / g_tsc_per_us / 1e3 / fr, d[i].n / fr);
            NFS_LOG(CPU, "%s", line);
        }
        {   /* the render thread's waits by site */
            static wait_t w[NWAIT];
            int nw = 0;
            for (int i = 0; i < NWAIT; i++) if (g_wait[s][i].fn) w[nw++] = g_wait[s][i];
            qsort(w, nw, sizeof *w, cmp_wait);
            len = snprintf(line, sizeof line, "[perf] render thread waits (ms/frame, calls/frame):");
            for (int i = 0; i < nw && i < 10 && len + 100 < sizeof line; i++)
                len += snprintf(line + len, sizeof line - len, " %s(%X) from sub_%08X %.2f/%.1f",
                                w[i].fn == g_fn_sleep ? "Sleep" : w[i].fn == g_fn_wfmo ? "WFMO" : "WFSO", w[i].handle, w[i].from,
                                w[i].ticks / g_tsc_per_us / 1e3 / fr, w[i].n / fr);
            NFS_LOG(CPU, "%s", line);
            memset(g_wait[s], 0, sizeof g_wait[s]);
        }
        memset(g_tab[s], 0, sizeof g_tab[s]);
        g_nperiod[s] = 0; g_in_present[s] = 0; g_render_native[s] = 0; g_render_calls[s] = 0;

        /* the machine lock */
        len = 0;
        len += snprintf(line, sizeof line, "[perf] lock (held/waited %% of the window, takes and handovers a frame):");
        for (int i = 0; i < NATIVE32_LOCKSTAT_MAX && len + 90 < sizeof line; i++) {
            native32_lockstat_t c = native32_lockstat[i];
            if (!c.tid) continue;
            double held = (c.held - ls0[i].held) / g_tsc_per_us / 1e4 / secs, waited = (c.waited - ls0[i].waited) / g_tsc_per_us / 1e4 / secs;
            if (held + waited >= 0.5)
                len += snprintf(line + len, sizeof line - len, " t%u%s %.0f/%.0f%% %.0f/%.0f", c.tid, c.tid == g_render_tid ? "(render)" : "",
                                held, waited, (c.takes - ls0[i].takes) / fr, (c.handovers - ls0[i].handovers) / fr);
            ls0[i] = c;
        }
        NFS_LOG(CPU, "%s", line);

        /* DirectSound calls a second per thread (a sound thread that stops calling has stopped writing ahead) */
        len = snprintf(line, sizeof line, "[perf] sound: DirectSound calls/s by thread:");
        for (int i = 0; i < 8 && g_ds[i].tid; i++)
            len += snprintf(line + len, sizeof line - len, " t%lu %.0f", g_ds[i].tid, InterlockedExchange(&g_ds[i].n, 0) / secs);
        NFS_LOG(CPU, "%s", line);

        {   static LONG f0, p0;
            LONG f = native32_cb_faults, p = native32_cb_patched;
            NFS_LOG(CPU, "[perf] callbacks by fault %.0f/frame (%.0f/s); call sites patched %ld (+%ld)%s", (f - f0) / fr, (f - f0) / secs, p, p - p0,
                    native32_patch_calls ? "" : " (patching off)");
            f0 = f; p0 = p;
            static int reports;
            if (++reports == 20) {   /* once, in play: what the patched sites call */
                static uint32_t va[4096];
                int nv = native32_stub_targets(va, 4096);
                qsort(va, nv, sizeof *va, cmp_u32);
                len = snprintf(line, sizeof line, "[perf] patched call sites call %d lifted functions:", nv);
                for (int i = 0; i < nv && len + 12 < sizeof line; i++) len += snprintf(line + len, sizeof line - len, " %08X", va[i]);
                NFS_LOG(CPU, "%s", line);
            }
        }
        report_threads(secs, thr, sizeof thr);
        NFS_LOG(CPU, "[perf] threads (%% of one core):%s", thr);

        PROCESS_MEMORY_COUNTERS_EX pm = { sizeof pm };
        GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pm, sizeof pm);
        NFS_LOG(CPU, "[perf] mem: working set %u MB (peak %u), private %u MB, page faults %.0f/s",
                (unsigned)(pm.WorkingSetSize >> 20), (unsigned)(pm.PeakWorkingSetSize >> 20), (unsigned)(pm.PrivateUsage >> 20),
                (pm.PageFaultCount - pm0.PageFaultCount) / secs);
        pm0 = pm;
        nfs_log_flush();
    }
}

void nfs_perf_init(void) {
    const char *e = getenv("NFSU2_PERF");
    if (!e || (*e != '1' && *e != '2')) return;
    g_nfs_perf = 1;
    g_frames_only = *e == '2';
    g_nfs_perf_full = !g_frames_only;
    {   /* TSC ticks a microsecond now, not only at the first report: start-up gaps are timed too */
        LARGE_INTEGER qf, q0, q1; QueryPerformanceFrequency(&qf); QueryPerformanceCounter(&q0);
        uint64_t r0 = __rdtsc(); Sleep(20); QueryPerformanceCounter(&q1);
        g_tsc_per_us = (__rdtsc() - r0) / ((double)(q1.QuadPart - q0.QuadPart) * 1e6 / qf.QuadPart);
    }
    g_t0 = __rdtsc();
    native32_lockstat_on = !g_frames_only;
    CreateThread(NULL, 0, reporter, NULL, 0, NULL);
    NFS_LOG(CPU, g_frames_only ? "[perf] on (NFSU2_PERF=2): frame times only" : "[perf] on (NFSU2_PERF=1): frame times, native calls, the machine lock, threads, memory");
}
