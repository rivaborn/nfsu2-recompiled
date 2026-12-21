/*
 * guide_block.c - the controller's Xbox / PS / Home button kept for the game (the game template's rule 8).
 *
 * Ported on 2026-12-20 from nxrecomp's runtime/guide_block.c (50609aa), itself from psrecomp's and ps3recomp's: the
 * same two layers, with Win32 threads, the host's log and settings, and this recompiler's own state file.
 *
 * In the game the button opens the host's menu (src/ui/menu.cpp); nothing else should happen. Two layers, both on
 * unless the menu's Advanced > "Xbox button only for the game" is off (LARECOMP_GUIDE_BLOCK=0 for a run; live):
 *
 * 1. Xbox Game Bar. Windows opens Game Bar (and through it the Xbox app) on a Guide press when the per-user setting
 *    "Open Xbox Game Bar using this button on a controller" is on: HKCU\Software\Microsoft\GameBar, DWORD
 *    UseNexusForGameBarEnabled (absent: on). Once the game's window (or the start screen) appears it is set to 0,
 *    the old state (the value or "absent") written first to %LOCALAPPDATA%\nfsu2-recompiled\guide_block.state with
 *    this process's id. Every clean end puts it back and deletes the file (guide_block_end: the game's ExitProcess,
 *    the menu's Quit, the start screen's QUIT). A run that ended without that (killed, crashed) leaves the file: the
 *    next start restores from it first, unless the process it names is still a running NFSU2 Recompiled.
 *
 * 2. The focus. Steam (Big Picture, "Guide button focuses Steam") has no setting a game may change while it runs, so
 *    a window that takes the foreground from the game is answered: while the game window is in front,
 *    LockSetForegroundWindow(LSFW_LOCK) refuses other processes' SetForegroundWindow (renewed every second: Windows
 *    lifts it at the user's own Alt or click); and when the foreground still goes to one of Steam's, Game Bar's or
 *    the Xbox app's processes within 3 s of a Guide press (XInputGetStateEx's 0x0400 on any slot, or
 *    guide_block_press from SDL, src/runtime/sdl_pad.c: a DualSense's PS button), the game window is brought back to
 *    the front, for up to 3 s. Every event is logged ([guide] lines). Steam itself is never touched.
 *
 * Switches: LARECOMP_GUIDE_GAMEBAR=0 the focus layer only; LARECOMP_GUIDE_FOCUS=0 the registry layer only. Tests:
 * LARECOMP_GUIDE_TEST_PRESS=<s>, LARECOMP_GUIDE_TEST_PRESS_FILE=<path>, LARECOMP_GUIDE_TEST_FOREGROUND=<s>,
 * LARECOMP_GUIDE_TEST_TAKERS=<a.exe,b.exe> (as in nxrecomp).
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#include "nfs_log.h"
#include "settings.h"
#define LOG(...) nfs_guide_log(__VA_ARGS__)
static void nfs_guide_log(const char *fmt, ...) {   /* (nxrecomp's LOG lines end in \n; NFS_LOG adds its own) */
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    size_t n = strlen(b);
    if (n && b[n - 1] == '\n') b[n - 1] = 0;
    NFS_LOG(BOOT, "%s", b);
}

void guide_block_begin(void);
void guide_block_end(void);
void guide_block_press(void);

static bool env_is(const char *n, char c) {
    const char *e = getenv(n);
    return e && *e == c;
}

static double now_s(void) { return GetTickCount64() / 1000.0; }

// ---------------------------------------------------------------- 1. the Game Bar setting
#define GB_KEY L"Software\\Microsoft\\GameBar"
#define GB_VALUE L"UseNexusForGameBarEnabled"
static SRWLOCK g_mu = SRWLOCK_INIT;
static bool g_reg_changed;  // this run set the value (and owns the state file)
static bool g_reg_layer;    // this run may change it (guide_block_begin)
static char g_state_path[MAX_PATH];

static const char *state_path(void) {
    if (!g_state_path[0]) {
        // (the shell's folder, not %LOCALAPPDATA%: a launch from an MSYS2 login shell can have that variable empty)
        char la[MAX_PATH] = "";
        if (SHGetFolderPathA(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, la) != S_OK || !la[0]) {
            const char *e = getenv("LOCALAPPDATA");
            snprintf(la, sizeof la, "%s", e && *e ? e : ".");
        }
        char dir[MAX_PATH];
        snprintf(dir, sizeof dir, "%s\\nfsu2-recompiled", la);
        CreateDirectoryA(dir, NULL);
        snprintf(g_state_path, sizeof g_state_path, "%s\\guide_block.state", dir);
    }
    return g_state_path;
}

// the value now: true and *v when present, false when absent
static bool reg_get(DWORD *v) {
    DWORD type = 0, size = sizeof *v;
    return RegGetValueW(HKEY_CURRENT_USER, GB_KEY, GB_VALUE, RRF_RT_REG_DWORD, &type, v, &size) == ERROR_SUCCESS;
}
static bool reg_set(bool present, DWORD v) {
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, GB_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS)
        return false;
    LONG r = present ? RegSetValueExW(k, GB_VALUE, 0, REG_DWORD, (const BYTE *)&v, sizeof v)
                     : RegDeleteValueW(k, GB_VALUE);
    RegCloseKey(k);
    return r == ERROR_SUCCESS || (!present && r == ERROR_FILE_NOT_FOUND);
}

// the state file: "pid <n>\nvalue absent|<n>\n"
static bool state_read(DWORD *pid, bool *present, DWORD *v) {
    FILE *f = fopen(state_path(), "r");
    if (!f) return false;
    char w[32];
    unsigned long p = 0, x = 0;
    bool ok = fscanf(f, "pid %lu\nvalue %31s", &p, w) == 2;
    fclose(f);
    if (!ok) return false;
    *pid = (DWORD)p;
    *present = strcmp(w, "absent") != 0;
    if (*present) x = strtoul(w, NULL, 0);
    *v = (DWORD)x;
    return true;
}

static bool pid_running(DWORD pid) {
    if (!pid || pid == GetCurrentProcessId()) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    DWORD code = 0;
    bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    // (the process must be a recompiled game: a pid can be reused by anything after a crash)
    char name[MAX_PATH];
    DWORD n = sizeof name;
    if (alive && QueryFullProcessImageNameA(h, 0, name, &n)) alive = strstr(name, "NFSU2-Recompiled") != NULL;
    CloseHandle(h);
    return alive;
}

// a run that ended without putting the value back: its state file
static void recover(void) {
    DWORD pid, v;
    bool present;
    if (!state_read(&pid, &present, &v)) return;
    if (pid_running(pid)) {
        LOG("[guide] another run (process %lu) holds the Game Bar setting: left to it\n", (unsigned long)pid);
        return;
    }
    const bool ok = reg_set(present, v);
    LOG("[guide] a run that did not end cleanly (process %lu) left Game Bar's Guide button off: put back to %s%s\n",
        (unsigned long)pid, present ? (v ? "on (1)" : "off (0)") : "unset (on)", ok ? "" : " (FAILED)");
    if (ok) DeleteFileA(state_path());
}

static void gamebar_off(void) {
    AcquireSRWLockExclusive(&g_mu);
    if (!g_reg_changed) {
        DWORD v = 0, pid, v0;
        bool present0;
        const bool present = reg_get(&v);
        if (state_read(&pid, &present0, &v0) && pid_running(pid)) {
            // (another run changed it and will put it back)
        } else if (present && v == 0) {
            LOG("[guide] Game Bar's Guide button is already off in Windows' settings: nothing to change\n");
        } else {
            FILE *f = fopen(state_path(), "w");
            if (!f) {
                LOG("[guide] cannot write %s: Game Bar's setting left alone\n", state_path());
            } else {
                fprintf(f, "pid %lu\nvalue ", (unsigned long)GetCurrentProcessId());
                if (present) fprintf(f, "%lu\n", (unsigned long)v);
                else fprintf(f, "absent\n");
                fclose(f);
                if (reg_set(true, 0)) {
                    g_reg_changed = true;
                    LOG("[guide] Game Bar's Guide button off while the game runs (UseNexusForGameBarEnabled was %s; "
                        "put back at the end, or at the next start after a crash: %s)\n",
                        present ? (v ? "1" : "0") : "unset", state_path());
                } else {
                    DeleteFileA(state_path());
                    LOG("[guide] could not set UseNexusForGameBarEnabled\n");
                }
            }
        }
    }
    ReleaseSRWLockExclusive(&g_mu);
}

static void gamebar_restore(void) {
    AcquireSRWLockExclusive(&g_mu);
    if (g_reg_changed) {
        DWORD pid, v;
        bool present;
        if (state_read(&pid, &present, &v)) {
            const bool ok = reg_set(present, v);
            if (ok) DeleteFileA(state_path());
            LOG("[guide] Game Bar's Guide button setting put back (%s)%s\n", present ? (v ? "1" : "0") : "unset",
                ok ? "" : ": FAILED (the state file stays for the next start)");
        }
        g_reg_changed = false;
    }
    ReleaseSRWLockExclusive(&g_mu);
}

// ---------------------------------------------------------------- 2. the focus
typedef struct { DWORD packet; WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; } XState;
typedef DWORD(WINAPI *XGetState)(DWORD, XState *);

// the game window: this process's largest visible top-level window (the game's, or the start screen's)
typedef struct { HWND best; LONG area; } WinPick;
static BOOL CALLBACK pick_window(HWND h, LPARAM lp) {
    WinPick *p = (WinPick *)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
    RECT r;
    if (!GetWindowRect(h, &r)) return TRUE;
    const LONG a = (r.right - r.left) * (r.bottom - r.top);
    if (a > p->area) p->best = h, p->area = a;
    return TRUE;
}
static HWND game_window(void) {
    static HWND w;
    if (w && IsWindow(w) && IsWindowVisible(w)) return w;
    WinPick p = {NULL, 0};
    EnumWindows(pick_window, (LPARAM)&p);
    return w = p.area >= 320 * 200 ? p.best : NULL;
}

static void exe_of(HWND h, char *out, size_t n, DWORD *pid_out) {
    DWORD pid = 0;
    out[0] = 0;
    GetWindowThreadProcessId(h, &pid);
    *pid_out = pid;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return;
    char full[MAX_PATH];
    DWORD sz = sizeof full;
    if (QueryFullProcessImageNameA(p, 0, full, &sz)) {
        const char *b = strrchr(full, '\\');
        snprintf(out, n, "%s", b ? b + 1 : full);
    }
    CloseHandle(p);
}

static bool is_thief(const char *exe) {
    static const char *names[] = {"steam.exe", "steamwebhelper.exe", "gamebar", "xboxpcapp", "gamingservicesui.exe",
                                  "xboxappservices", "gamebarftserver"};
    char lo[MAX_PATH];
    size_t i = 0;
    for (; exe[i] && i + 1 < sizeof lo; i++) lo[i] = (char)tolower((unsigned char)exe[i]);
    lo[i] = 0;
    for (size_t k = 0; k < sizeof names / sizeof *names; k++)
        if (strstr(lo, names[k])) return true;
    const char *t = getenv("LARECOMP_GUIDE_TEST_TAKERS");
    if (t && *t) {
        char list[512];
        snprintf(list, sizeof list, "%s", t);
        for (char *s = strtok(list, ","); s; s = strtok(NULL, ","))
            if (!_stricmp(s, exe)) return true;
    }
    return false;
}

// the window to the front from a background process: through the thief's input queue (its permission), else plain
static bool take_front(HWND game, HWND thief) {
    const DWORD me = GetCurrentThreadId(), other = GetWindowThreadProcessId(thief, NULL);
    bool attached = other && other != me && AttachThreadInput(me, other, TRUE);
    if (IsIconic(game)) ShowWindow(game, SW_RESTORE);
    BringWindowToTop(game);
    bool ok = SetForegroundWindow(game) != 0;
    SetFocus(game);
    if (attached) AttachThreadInput(me, other, FALSE);
    return ok && GetForegroundWindow() == game;
}

static bool block_on(void) { return nfs_setting(SET_GUIDE_BLOCK) != 0; }
extern volatile LONG g_ss_handoff;   // (src/ui/menu.cpp: 1 while the start screen hands the front to the game)

// a Guide / PS press seen by SDL (the menu's event handler): a DualSense's PS button never reaches XInput
static volatile LONG64 g_sdl_press_ms;
void guide_block_press(void) { InterlockedExchange64(&g_sdl_press_ms, (LONG64)GetTickCount64()); }

static DWORD WINAPI guide_watch(void *arg) {
    (void)arg;
    HMODULE m = LoadLibraryA("xinput1_4.dll");
    XGetState xget = m ? (XGetState)(void *)GetProcAddress(m, (LPCSTR)100) : NULL;  // (XInputGetStateEx: Guide bit)
    const double t0 = now_s();
    const char *tp = getenv("LARECOMP_GUIDE_TEST_PRESS"), *tf = getenv("LARECOMP_GUIDE_TEST_FOREGROUND");
    double test_press = tp && *tp ? atof(tp) : -1, test_front = tf && *tf ? atof(tf) : -1;
    const char *test_file = getenv("LARECOMP_GUIDE_TEST_PRESS_FILE");
    if (test_file && !*test_file) test_file = NULL;
    const bool focus_layer = !env_is("LARECOMP_GUIDE_FOCUS", '0');
    bool was_down = false, ours_before = false, on_before = block_on();
    double guide_at = -1e12, lost_at = -10, lock_at = -10;
    LONG64 sdl_seen = 0;
    char thief_exe[MAX_PATH] = "";
    int reclaims = 0;
    bool lost_by_pad = false, gave_up = false, window_seen = false;
    for (;;) {
        Sleep(50);
        const double now = now_s();
        // (the menu's row, live: off puts Game Bar's setting back at once; on again changes it again)
        const bool on = block_on();
        HWND game = game_window();
        // (Game Bar's setting is changed once the game window exists, not at the process start)
        if (game && !window_seen) {
            window_seen = true;
            if (on && g_reg_layer) gamebar_off();
        }
        if (on != on_before) {
            on_before = on;
            LOG("[guide] Xbox button only for the game: %s (from the menu)\n", on ? "on" : "off");
            if (g_reg_layer && window_seen) {
                if (on) gamebar_off();
                else gamebar_restore();
            }
        }
        if (!on || !focus_layer || !game) continue;
        if (test_front >= 0 && now - t0 >= test_front) {
            test_front = -1;
            HWND fg = GetForegroundWindow();
            const bool ok = fg == game || take_front(game, fg);
            LOG("[guide] (test) the game window brought to the front: %s\n", ok ? "ok" : "refused");
        }
        // the Guide button (any XInput slot, or SDL's press) and the test presses
        bool down = false;
        for (DWORD i = 0; xget && i < 4; i++) {
            XState s;
            if (xget(i, &s) == ERROR_SUCCESS && (s.buttons & 0x0400)) down = true;
        }
        const LONG64 sp = g_sdl_press_ms;
        if (sp != sdl_seen) {
            sdl_seen = sp;
            guide_at = now;
            LOG("[guide] Guide / PS pressed (SDL; game window %s)\n", GetForegroundWindow() == game ? "in front" : "behind");
        }
        if (test_press >= 0 && now - t0 >= test_press) {
            test_press = -1;
            guide_at = now;
            LOG("[guide] (test) a Guide press at %.1f s\n", now - t0);
        }
        if (test_file && GetFileAttributesA(test_file) != INVALID_FILE_ATTRIBUTES) {  // (a script's press, timed)
            DeleteFileA(test_file);
            guide_at = now;
            LOG("[guide] (test) a Guide press (%s appeared) at %.1f s\n", test_file, now - t0);
        }
        if (down && !was_down) {
            guide_at = now;
            LOG("[guide] Guide pressed (XInput; game window %s)\n", GetForegroundWindow() == game ? "in front" : "behind");
        }
        was_down = down;
        HWND fg = GetForegroundWindow();
        if (fg == game) {
            // (not while the start screen hands the front to the game's window, src/ui/menu.cpp: locked then, the
            // game's window would open behind and the game crash at start-up)
            if (g_ss_handoff) { ours_before = false; continue; }
            if (now - lock_at >= 1.0) {  // (Windows lifts the lock at the user's Alt or click: renewed)
                LockSetForegroundWindow(LSFW_LOCK);
                lock_at = now;
            }
            if (!ours_before && lost_by_pad) LOG("[guide] the game window is in front again\n");
            lost_by_pad = false;
            ours_before = true;
            continue;
        }
        if (ours_before) {  // (just lost: who took it, and was it the controller?)
            ours_before = false;
            lost_at = now;
            DWORD pid = 0;
            exe_of(fg, thief_exe, sizeof thief_exe, &pid);
            LASTINPUTINFO li = {sizeof li, 0};
            GetLastInputInfo(&li);
            const double idle = (GetTickCount() - li.dwTime) / 1000.0;
            // (ps3recomp found the "no keyboard or mouse input for a second" rule never fired: Windows counts the
            // pad's own input too; the Guide press within 3 s is the rule that works)
            lost_by_pad = now - guide_at < 3.0;
            char press[32] = "none yet";
            if (guide_at > 0) snprintf(press, sizeof press, "%.1f s ago", now - guide_at);
            LOG("[guide] the focus went to %s (process %lu)%s; last Guide press %s, last keyboard/mouse input "
                "%.1f s ago: %s\n", thief_exe[0] ? thief_exe : "(no window)", (unsigned long)pid,
                fg && is_thief(thief_exe) ? ", one of Steam / Game Bar / the Xbox app" : "", press, idle,
                lost_by_pad ? "the controller's doing: a thief is answered for 3 s" : "the player's own switch: left");
            reclaims = 0;
            gave_up = false;
        }
        // (for 3 s after a loss the controller caused, whichever thief comes to the front is answered: the focus can
        // pass through another window first, and a thief can come back once more)
        if (lost_by_pad && now - lost_at < 3.0) {
            if (!fg) continue;
            char exe[MAX_PATH];
            DWORD pid;
            exe_of(fg, exe, sizeof exe, &pid);
            if (!is_thief(exe)) continue;
            const bool ok = take_front(game, fg);
            reclaims++;
            if (reclaims <= 3 || ok) LOG("[guide] taking the focus back from %s: %s\n", exe, ok ? "ok" : "refused");
            if (ok) {
                ours_before = true;
                lost_by_pad = false;
            }
        } else if (lost_by_pad && !gave_up) {
            gave_up = true;
            LOG("[guide] the focus stayed away 3 s after the controller's switch (%d attempts): left\n", reclaims);
        }
    }
    return 0;
}

void guide_block_end(void) { gamebar_restore(); }

void guide_block_begin(void) {
    static bool done;
    if (done) return;
    done = true;
    recover();  // (always: a crashed run's change is put back even when the block is off now)
    // (scripted runs - NFSU2_TAP, the tests' NFSU2_BACKGROUND=1 - leave the registry alone unless LARECOMP_GUIDE_BLOCK=1)
    const bool scripted = getenv("NFSU2_TAP") || env_is("NFSU2_BACKGROUND", '1');
    g_reg_layer = !env_is("LARECOMP_GUIDE_GAMEBAR", '0') && (!scripted || env_is("LARECOMP_GUIDE_BLOCK", '1'));
    atexit(guide_block_end);
    if (!block_on()) LOG("[guide] Xbox button block off (the menu's setting, or LARECOMP_GUIDE_BLOCK=0)\n");
    else if (!g_reg_layer && scripted)
        LOG("[guide] scripted run: Game Bar's setting left alone (LARECOMP_GUIDE_BLOCK=1 changes it here too)\n");
    // (the watcher runs either way: the menu's row can switch the block on or off while the game runs)
    HANDLE t = CreateThread(NULL, 0, guide_watch, NULL, 0, NULL);
    if (t) CloseHandle(t);
}
