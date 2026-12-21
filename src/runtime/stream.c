/*
 * stream.c - Stream to TV through MyScreen's local API (nfs_stream.h).
 *
 * Ported from nxrecomp runtime/stream.c (the workspace's reference for every
 * recompiler; coding_workflow knowledge/general/08-hdr-output.md), with Win32
 * threads instead of pthreads and without the HDR check (NFSU2 renders SDR
 * through Direct3D 9). The client is MyScreen's own C header,
 * third_party/myscreen/myscreen.h (WinHTTP).
 *
 *  - MyScreen's calls block (a stream start takes about 5 s, the TV a few more),
 *    so they run on one worker thread. Only nfs_stream_begin (before the game
 *    starts) and nfs_stream_end (on exit) wait for them.
 *  - The stream is MyScreen's "desktop" mode: Sunshine streams the main display
 *    (MyScreen's Stream layout makes the virtual display the main one), and the
 *    game's window is put borderless over that display. focusPid is this
 *    process, the one with the game's window (main.c's launcher runs the game
 *    in a child process), so MyScreen also ends the stream if the game crashes.
 *  - The game ends only a stream it started: one already on (started from
 *    Moonlight) is used and left on.
 *  - A failed start is not final: while streaming is wanted the worker asks
 *    MyScreen every 3 s whether a stream is on, so Moonlight started from the
 *    TV later still gets the game, and a stream ended from the TV and
 *    reconnected is picked up again.
 *  - LARECOMP_STREAM_BLANK=1 blacks out this PC's screens while the game is on
 *    the TV (POST /screen/blank). Off by default: the player can work on the PC
 *    monitor while the TV shows the game (the game template's rules 11-12).
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MYSCREEN_IMPLEMENTATION
#include "myscreen.h"
#include "nfs_stream.h"
#include "nfs_log.h"

#define PRODUCT_NAME "Need for Speed Underground 2"

enum { ST_OFF, ST_STARTING, ST_ACTIVE, ST_FAILED };
static CRITICAL_SECTION mu;
static CONDITION_VARIABLE cv;
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static int state = ST_OFF;
static int want, owned, blanked, start_req, stop_req, worker_up, note;
static char note_title[128], note_text[256];
static int note_secs;
static HWND g_window;

static BOOL CALLBACK init_sync(PINIT_ONCE o, PVOID p, PVOID *c) {
    (void)o; (void)p; (void)c;
    InitializeCriticalSection(&mu);
    InitializeConditionVariable(&cv);
    return TRUE;
}
static void lock(void) { InitOnceExecuteOnce(&g_once, init_sync, NULL, NULL); EnterCriticalSection(&mu); }
static void unlock(void) { LeaveCriticalSection(&mu); }
static void broadcast(void) { WakeAllConditionVariable(&cv); }
static void wait_ms(DWORD ms) { SleepConditionVariableCS(&cv, &mu, ms); }   /* (mu held) */

static const char *why(int r) {
    switch (r) {
    case MYSCREEN_E_TOKEN: return "no API token: MyScreen has not run on this PC";
    case MYSCREEN_E_CONNECT: return "MyScreen is not running";
    case MYSCREEN_E_REQUEST: return "the request failed";
    case MYSCREEN_E_ARGUMENT: return "bad argument";
    case 408: return "the TV did not connect within 45 s";
    default: return "refused";
    }
}

static void log_result(const char *what, int r, const myscreen_client *c) {
    if (r == MYSCREEN_OK) NFS_LOG(STREAM, "%s: ok", what);
    else if (r < 0 || r == 408) NFS_LOG(STREAM, "%s: %s", what, why(r));
    else NFS_LOG(STREAM, "%s: HTTP %d %.300s", what, r, c->response);
    nfs_log_flush();
}

/* ---- the window: borderless over the main display ---- */
void nfs_stream_main_display(int *x, int *y, int *w, int *h) {
    POINT origin = { 0, 0 };
    MONITORINFO mi = { sizeof mi };
    HMONITOR m = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    if (m && GetMonitorInfoA(m, &mi)) {
        *x = mi.rcMonitor.left; *y = mi.rcMonitor.top;
        *w = mi.rcMonitor.right - mi.rcMonitor.left; *h = mi.rcMonitor.bottom - mi.rcMonitor.top;
    } else {
        *x = 0; *y = 0; *w = GetSystemMetrics(SM_CXSCREEN); *h = GetSystemMetrics(SM_CYSCREEN);
    }
}

static void place_window(void) {
    HWND h;
    lock();
    h = g_window;
    unlock();
    if (!h || !IsWindow(h)) return;
    int x, y, w, ht;
    nfs_stream_main_display(&x, &y, &w, &ht);
    SetWindowLongA(h, GWL_STYLE, WS_POPUP | WS_VISIBLE);
    SetWindowLongA(h, GWL_EXSTYLE, 0);
    /* SWP_ASYNCWINDOWPOS: the window belongs to the game's thread, which may be
     * busy; this must not wait for it. */
    SetWindowPos(h, HWND_TOP, x, y, w, ht, SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_ASYNCWINDOWPOS);
    NFS_LOG(STREAM, "window: borderless on the main display, %dx%d at %d,%d", w, ht, x, y);
}

void nfs_stream_set_window(void *hwnd) {
    lock();
    g_window = (HWND)hwnd;
    unlock();
}

/* ---- MyScreen calls (worker thread, or begin/end) ---- */

/* Ask for the stream: ST_ACTIVE, or ST_FAILED (the game then plays on this
 * screen). *own: the game started it. */
static int do_start(int *own) {
    myscreen_client c;
    int r = myscreen_init(&c, NULL);
    if (r == MYSCREEN_OK) r = myscreen_health(&c);
    if (r != MYSCREEN_OK) {
        NFS_LOG(STREAM, "%s: playing on this screen", why(r));
        myscreen_close(&c);
        return ST_FAILED;
    }
    int active = 0;
    if (myscreen_stream_active(&c, &active) == MYSCREEN_OK && active) {
        NFS_LOG(STREAM, "a stream to the TV is already on: using it (it stays on when the game ends)");
        myscreen_close(&c);
        return ST_ACTIVE;
    }
    AllowSetForegroundWindow(ASFW_ANY);   /* (so MyScreen may bring the game's window to the front: focusPid) */
    NFS_LOG(STREAM, "asking MyScreen to stream the main display to the TV (focus pid %lu)", GetCurrentProcessId());
    r = myscreen_stream_start_desktop(&c, GetCurrentProcessId());
    log_result("start", r, &c);
    if (r != MYSCREEN_OK) {
        myscreen_close(&c);
        return ST_FAILED;
    }
    *own = 1;   /* (from here on the game ends it, even if the TV never connects) */
    r = myscreen_wait_for_stream(&c, 45000);
    log_result("TV connected", r, &c);
    myscreen_close(&c);
    return r == MYSCREEN_OK ? ST_ACTIVE : ST_FAILED;
}

static void do_stop(void) {
    myscreen_client c;
    int r = myscreen_init(&c, NULL);
    if (r == MYSCREEN_OK) {
        /* (about 8 s when MyScreen has no Sunshine login stored and restarts Sunshine instead; at most 15 s here) */
        WinHttpSetTimeouts(c.session, 2000, 2000, 15000, 15000);
        NFS_LOG(STREAM, "ending the stream");
        r = myscreen_stream_stop(&c);
    }
    log_result("stop", r, &c);
    myscreen_close(&c);
}

#define BLANK_SECONDS 86400   /* MyScreen's longest */

static int do_blank(int on) {
    myscreen_client c;
    int r = myscreen_init(&c, NULL);
    if (r == MYSCREEN_OK) {
        WinHttpSetTimeouts(c.session, 2000, 2000, 5000, 5000);   /* (the exit path waits for this) */
        r = on ? myscreen_screen_blank(&c, BLANK_SECONDS) : myscreen_screen_unblank(&c);
    }
    log_result(on ? "blank this PC's screens" : "unblank this PC's screens", r, &c);
    myscreen_close(&c);
    return r == MYSCREEN_OK;
}

static int blank_wanted(void) {
    const char *bl = getenv("LARECOMP_STREAM_BLANK");
    return bl && bl[0] == '1';
}

#define WATCH_MS 3000

static int watching(void) {   /* (mu held) */
    return want && (state == ST_FAILED || (state == ST_ACTIVE && !owned));
}

static int stream_on_now(void) {   /* 1 on, 0 off, -1 MyScreen not answering */
    myscreen_client c;
    int active = 0;
    int r = myscreen_init(&c, NULL);
    if (r == MYSCREEN_OK) {
        WinHttpSetTimeouts(c.session, 1000, 1000, 2000, 2000);
        r = myscreen_stream_active(&c, &active);
    }
    myscreen_close(&c);
    return r == MYSCREEN_OK ? active != 0 : -1;
}

static void queue_note(const char *title, const char *text, int secs) {   /* (mu held) */
    snprintf(note_title, sizeof note_title, "%s", title);
    snprintf(note_text, sizeof note_text, "%s", text);
    note_secs = secs;
    note = 1;
}

static DWORD WINAPI stream_worker(void *arg) {
    (void)arg;
    lock();
    for (;;) {
        while (!start_req && !stop_req && !(note && state == ST_ACTIVE)) {
            if (!watching()) { wait_ms(INFINITE); continue; }
            wait_ms(WATCH_MS);
            if (start_req || stop_req || !watching()) continue;
            int was = state;
            unlock();
            int on = stream_on_now();
            int b = 0;
            if (was == ST_FAILED && on == 1) {
                NFS_LOG(STREAM, "the TV connected: the game is on the TV (the stream stays on when the game ends)");
                place_window();
                b = blank_wanted() && do_blank(1);
            } else if (was == ST_ACTIVE && on == 0) {
                NFS_LOG(STREAM, "the stream to the TV ended: watching for the TV to connect again");
            }
            lock();
            if (state != was || !watching()) {   /* (changed meanwhile: keep a blank just made only while still wanted) */
                if (b && want) blanked = 1;
                else if (b) { unlock(); do_blank(0); lock(); }
                continue;
            }
            if (was == ST_FAILED && on == 1) {
                state = ST_ACTIVE;
                blanked = b;
                queue_note(PRODUCT_NAME, "is on the TV", 5);
                broadcast();
            } else if (was == ST_ACTIVE && on == 0) {
                state = ST_FAILED;
                blanked = 0;   /* (MyScreen ends the blanking with the stream) */
                broadcast();
            }
        }
        if (start_req) {
            start_req = 0;
            unlock();
            int own = 0;
            int st = do_start(&own);
            if (st == ST_ACTIVE) place_window();
            int b = st == ST_ACTIVE && blank_wanted() && do_blank(1);
            lock();
            if (own) owned = 1;
            blanked = b;
            state = st;
            if (st == ST_ACTIVE && want) queue_note(PRODUCT_NAME, "is on the TV", 5);
            if (!want && (st == ST_ACTIVE || owned)) stop_req = 1;   /* (turned off while it was starting) */
            broadcast();
        } else if (stop_req) {
            stop_req = 0;
            int o = owned, b = blanked;
            owned = blanked = 0;
            state = ST_OFF;
            unlock();
            if (b) do_blank(0);
            if (o) do_stop();
            else NFS_LOG(STREAM, "streaming off (the stream was not started by the game: left on)");
            lock();
            broadcast();
        } else {
            char t[sizeof note_title], x[sizeof note_text];
            int secs = note_secs;
            memcpy(t, note_title, sizeof t);
            memcpy(x, note_text, sizeof x);
            note = 0;
            unlock();
            myscreen_client c;
            int r = myscreen_init(&c, NULL);
            if (r == MYSCREEN_OK) r = myscreen_notify(&c, t, x, secs);
            if (r != MYSCREEN_OK) log_result("message on the TV", r, &c);
            myscreen_close(&c);
            lock();
        }
    }
}

static void kick(void) {   /* (mu held) */
    if (!worker_up) {
        HANDLE t = CreateThread(NULL, 0, stream_worker, NULL, 0, NULL);
        if (!t) {
            NFS_LOG(STREAM, "no worker thread: playing on this screen");
            start_req = stop_req = 0;
            state = ST_FAILED;
            broadcast();
            return;
        }
        CloseHandle(t);
        worker_up = 1;
    }
    broadcast();
}

static void wait_while_starting(DWORD ms) {   /* (mu held) */
    ULONGLONG until = GetTickCount64() + ms;
    while (state == ST_STARTING) {
        ULONGLONG now = GetTickCount64();
        if (now >= until) break;
        wait_ms((DWORD)(until - now));
    }
}

int nfs_stream_wanted(void) {
    lock();
    int w = want;
    unlock();
    return w;
}

int nfs_stream_active(void) {
    lock();
    int a = want && state == ST_ACTIVE;
    unlock();
    return a;
}

void nfs_stream_end(void) {
    lock();
    if (!want && !owned && !blanked) { unlock(); return; }
    want = 0;
    wait_while_starting(10000);   /* (a start still under way: let it finish, or it would be left on) */
    int o = owned, b = blanked;
    owned = blanked = 0;
    start_req = stop_req = note = 0;
    unlock();
    if (b) do_blank(0);
    if (o) do_stop();
    nfs_log_flush();
}

int nfs_stream_starting(void) {
    lock();
    int s = want && state == ST_STARTING;
    unlock();
    return s;
}

void nfs_stream_begin(int requested, int wait) {
    static int done;
    if (done) return;
    done = 1;
    const char *e = getenv("LARECOMP_STREAM");
    int on = requested || (e && atoi(e) != 0);
    if (!on) return;
    atexit(nfs_stream_end);
    NFS_LOG(STREAM, "streaming to the TV: %s%s",
            wait ? "waiting for it to connect before the game starts (at most 50 s)"
                 : "the start screen shows meanwhile and follows the display when the TV connects",
            blank_wanted() ? "; this PC's screens are blanked while it is on the TV" : "");
    nfs_log_flush();
    lock();
    want = 1;
    state = ST_STARTING;
    start_req = 1;
    kick();
    if (!wait) {   /* (the start screen waits instead, nfs_stream_starting, and only if PLAY comes first) */
        unlock();
        return;
    }
    wait_while_starting(50000);
    int ok = state == ST_ACTIVE;
    unlock();
    if (!ok) NFS_LOG(STREAM, "not on the TV yet: the game opens on the main display and moves there when the TV connects");
    nfs_log_flush();
}
