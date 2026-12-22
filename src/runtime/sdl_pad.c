/*
 * sdl_pad.c - controllers through SDL3, handed to the game as its DirectInput joystick.
 *
 * The game reads controllers with DirectInput 8 only (GetDeviceState into a DIJOYSTATE2 per pad
 * slot, axes set to -10000..10000) and applies its own button setup. DirectInput alone misses
 * controllers that need a start-up handshake, such as the Switch Pro Controller over USB: Windows
 * lists it, but it never reports anything. SDL3 talks to those directly (and to Xbox, PlayStation
 * and Joy-Con controllers), so a thread here reads every controller SDL3 opens and keeps one merged
 * state in the standard Xbox layout:
 *
 *   lX lY   left stick          lRx lRy   right stick
 *   lZ      triggers: left pushes it up, right down (as the Xbox controller's DirectInput driver does)
 *   POV 0   D-pad               buttons 0-9: A B X Y LB RB Back Start LS RS
 *
 * The face buttons go by their labels: a Switch controller's A (the right-hand one) is A. With the
 * menu's Controls > Face buttons "By position" (or NFSU2_PAD_POSITIONAL=1, settings.c) they go by
 * position instead (the bottom one is A, as on an Xbox pad). The menu (src/ui/menu.cpp) reads the same
 * merged state, with the D-pad and the Guide button, through nfs_pad_menu_state.
 *
 * dinput_trace.c's GetDeviceState hook calls nfs_pad_fill for every joystick the game reads: the
 * first DirectInput device that is one of SDL's controllers (matched by USB vendor and product id)
 * gets the merged state, the others that are SDL's controllers get a neutral state (so no
 * controller counts twice), and any other device (a wheel, say) is left to DirectInput. Because SDL
 * reads in the background, the controller keeps driving the game when another window has the focus.
 *
 * SDL3.dll (32-bit) is loaded at run time from the exe's folder. Without it, or with
 * NFSU2_SDL_PAD=0, nothing here runs and the game reads its controllers as it always did.
 * Sticks have a 15 % dead zone (Controls > Stick dead zone; NFSU2_PAD_DEADZONE=<percent>).
 * NFSU2_PAD_LOG=1 logs every change of the merged buttons and D-pad, and large stick moves.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "nfs_log.h"

/* ---- the SDL3 functions used (SDL 3.4, SDLCALL = __cdecl) ---- */
typedef struct SDL_Gamepad SDL_Gamepad;
typedef uint32_t SDL_JoystickID;
enum { SDL_INIT_GAMEPAD = 0x2000 };
enum { B_SOUTH, B_EAST, B_WEST, B_NORTH, B_BACK, B_GUIDE, B_START, B_LSTICK, B_RSTICK, B_LSHOULDER,
       B_RSHOULDER, B_DUP, B_DDOWN, B_DLEFT, B_DRIGHT };
enum { A_LEFTX, A_LEFTY, A_RIGHTX, A_RIGHTY, A_LTRIGGER, A_RTRIGGER };
enum { L_UNKNOWN, L_A, L_B, L_X, L_Y, L_CROSS, L_CIRCLE, L_SQUARE, L_TRIANGLE };

static struct {
    unsigned char (__cdecl *Init)(uint32_t);
    unsigned char (__cdecl *SetHint)(const char *, const char *);
    const char *(__cdecl *GetError)(void);
    void (__cdecl *PumpEvents)(void);
    void (__cdecl *FlushEvents)(uint32_t, uint32_t);
    SDL_JoystickID *(__cdecl *GetGamepads)(int *);
    void (__cdecl *free)(void *);
    SDL_Gamepad *(__cdecl *OpenGamepad)(SDL_JoystickID);
    void (__cdecl *CloseGamepad)(SDL_Gamepad *);
    unsigned char (__cdecl *GamepadConnected)(SDL_Gamepad *);
    SDL_JoystickID (__cdecl *GetGamepadID)(SDL_Gamepad *);
    const char *(__cdecl *GetGamepadName)(SDL_Gamepad *);
    uint16_t (__cdecl *GetGamepadVendor)(SDL_Gamepad *);
    uint16_t (__cdecl *GetGamepadProduct)(SDL_Gamepad *);
    int (__cdecl *GetGamepadButtonLabel)(SDL_Gamepad *, int);
    int16_t (__cdecl *GetGamepadAxis)(SDL_Gamepad *, int);
    unsigned char (__cdecl *GetGamepadButton)(SDL_Gamepad *, int);
} S;

static int load_sdl(void) {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, path, MAX_PATH);
    while (n && path[n - 1] != L'\\') n--;
    if (!n || n + 9 >= MAX_PATH) return 0;
    wcscpy(path + n, L"SDL3.dll");
    HMODULE h = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!h) { NFS_LOG(BOOT, "pad: no SDL3.dll beside the exe: controllers are read by DirectInput only"); return 0; }
#define GET(field, name) if (!(*(FARPROC *)&S.field = GetProcAddress(h, name))) { \
        NFS_LOG(BOOT, "pad: SDL3.dll has no %s: controllers are read by DirectInput only", name); return 0; }
    GET(Init, "SDL_Init") GET(SetHint, "SDL_SetHint") GET(GetError, "SDL_GetError")
    GET(PumpEvents, "SDL_PumpEvents") GET(FlushEvents, "SDL_FlushEvents") GET(GetGamepads, "SDL_GetGamepads")
    GET(free, "SDL_free") GET(OpenGamepad, "SDL_OpenGamepad") GET(CloseGamepad, "SDL_CloseGamepad")
    GET(GamepadConnected, "SDL_GamepadConnected") GET(GetGamepadID, "SDL_GetGamepadID")
    GET(GetGamepadName, "SDL_GetGamepadName") GET(GetGamepadVendor, "SDL_GetGamepadVendor")
    GET(GetGamepadProduct, "SDL_GetGamepadProduct") GET(GetGamepadButtonLabel, "SDL_GetGamepadButtonLabel")
    GET(GetGamepadAxis, "SDL_GetGamepadAxis") GET(GetGamepadButton, "SDL_GetGamepadButton")
#undef GET
    return 1;
}

/* ---- the merged state, written by the SDL thread, read by the game's thread ---- */
#define MAXPADS 8
typedef struct {
    int count;                       /* SDL controllers open */
    uint32_t vidpid[MAXPADS];        /* vendor | product << 16, as DIPROP_VIDPID gives it */
    int32_t axis[5];                 /* lX lY lZ lRx lRy, -10000..10000 */
    uint32_t pov;                    /* hundredths of a degree, 0xFFFFFFFF centred */
    uint32_t buttons;                /* bit n = button n (0-9: the game's); 10-13 D-pad up down left right, 14 Guide */
    int32_t menu_lx, menu_ly;        /* the left stick without the dead zone's rescaling, for the menu */
    char names[MAXPADS][48];
} snap_t;
static SRWLOCK g_lock = SRWLOCK_INIT;
static snap_t g_snap;
static volatile LONG g_running;

static int32_t scale(int v) {        /* SDL -32768..32767 to -10000..10000 */
    int32_t r = (int32_t)v * 10000 / 32767;
    return r < -10000 ? -10000 : r > 10000 ? 10000 : r;
}

/* A stick at rest is rarely at 0 (the Switch Pro Controller here rests about 10 % off): a radial dead
 * zone of 15 % keeps a resting stick from steering, and the rest of the travel is rescaled to the
 * full range. NFSU2_PAD_DEADZONE=<percent> changes it. */
static int g_deadzone = 15;
static void stick(int x, int y, int32_t *ox, int32_t *oy) {
    double fx = x / 32767.0, fy = y / 32767.0, m = sqrt(fx * fx + fy * fy), dz = g_deadzone / 100.0;
    if (m <= dz || m == 0) { *ox = *oy = 0; return; }
    double k = (m > 1 ? 1 : (m - dz) / (1 - dz)) / m;
    *ox = scale((int)(fx * k * 32767)); *oy = scale((int)(fy * k * 32767));
}

static struct { SDL_Gamepad *pad; int face[4]; } g_pads[MAXPADS];   /* face[k]: the SDL button labelled A B X Y */
static volatile LONG g_positional;   /* face buttons by position (the menu's setting; NFSU2_PAD_POSITIONAL) */
static int g_npads;

static void open_new_pads(int positional) {
    int n = 0;
    SDL_JoystickID *ids = S.GetGamepads(&n);
    for (int i = 0; ids && i < n && g_npads < MAXPADS; i++) {
        int open = 0;
        for (int k = 0; k < g_npads; k++) if (S.GetGamepadID(g_pads[k].pad) == ids[i]) open = 1;
        if (open) continue;
        SDL_Gamepad *p = S.OpenGamepad(ids[i]);
        if (!p) { NFS_LOG(BOOT, "pad: SDL could not open controller %u: %s", ids[i], S.GetError()); continue; }
        int face[4] = { B_SOUTH, B_EAST, B_WEST, B_NORTH }, by_label = 0;
        for (int b = B_SOUTH; b <= B_NORTH; b++) {
            int l = S.GetGamepadButtonLabel(p, b), x = -1;
            if (l == L_A || l == L_CROSS) x = 0; else if (l == L_B || l == L_CIRCLE) x = 1;
            else if (l == L_X || l == L_SQUARE) x = 2; else if (l == L_Y || l == L_TRIANGLE) x = 3;
            if (x >= 0) face[x] = b;
        }
        by_label = face[0] != B_SOUTH;
        (void)positional;
        memcpy(g_pads[g_npads].face, face, sizeof face);
        g_pads[g_npads++].pad = p;
        NFS_LOG(BOOT, "pad: controller \"%s\" (%04X:%04X) is read by SDL%s", S.GetGamepadName(p),
                S.GetGamepadVendor(p), S.GetGamepadProduct(p), by_label ? "; its labels differ from an Xbox pad's" : "");
    }
    if (ids) S.free(ids);
}

static void close_gone_pads(void) {
    for (int k = 0; k < g_npads; k++)
        if (!S.GamepadConnected(g_pads[k].pad)) {
            NFS_LOG(BOOT, "pad: controller \"%s\" disconnected", S.GetGamepadName(g_pads[k].pad));
            S.CloseGamepad(g_pads[k].pad);
            g_pads[k] = g_pads[--g_npads];
            k--;
        }
}

static void read_pads(snap_t *s) {
    memset(s, 0, sizeof *s);
    s->pov = 0xFFFFFFFFu;
    s->count = g_npads;
    int up = 0, down = 0, left = 0, right = 0;
    for (int k = 0; k < g_npads; k++) {
        SDL_Gamepad *p = g_pads[k].pad;
        s->vidpid[k] = S.GetGamepadVendor(p) | (uint32_t)S.GetGamepadProduct(p) << 16;
        const char *nm = S.GetGamepadName(p);
        strncpy(s->names[k], nm ? nm : "Controller", sizeof s->names[k] - 1);
        { int mx = S.GetGamepadAxis(p, A_LEFTX), my = S.GetGamepadAxis(p, A_LEFTY);
          if (abs(mx) > abs(s->menu_lx)) s->menu_lx = mx;
          if (abs(my) > abs(s->menu_ly)) s->menu_ly = my; }
        int32_t a[5];
        stick(S.GetGamepadAxis(p, A_LEFTX), S.GetGamepadAxis(p, A_LEFTY), &a[0], &a[1]);
        stick(S.GetGamepadAxis(p, A_RIGHTX), S.GetGamepadAxis(p, A_RIGHTY), &a[3], &a[4]);
        a[2] = scale(S.GetGamepadAxis(p, A_LTRIGGER) - S.GetGamepadAxis(p, A_RTRIGGER));
        for (int i = 0; i < 5; i++) if (abs(a[i]) > abs(s->axis[i])) s->axis[i] = a[i];   /* the one pushed furthest */
        static const int rest[6] = { B_LSHOULDER, B_RSHOULDER, B_BACK, B_START, B_LSTICK, B_RSTICK };
        static const int pos[4] = { B_SOUTH, B_EAST, B_WEST, B_NORTH };
        const int *face = g_positional ? pos : g_pads[k].face;
        for (int i = 0; i < 4; i++) if (S.GetGamepadButton(p, face[i])) s->buttons |= 1u << i;
        if (S.GetGamepadButton(p, B_GUIDE)) s->buttons |= 1u << 14;
        for (int i = 0; i < 6; i++) if (S.GetGamepadButton(p, rest[i])) s->buttons |= 1u << (4 + i);
        up |= S.GetGamepadButton(p, B_DUP); down |= S.GetGamepadButton(p, B_DDOWN);
        left |= S.GetGamepadButton(p, B_DLEFT); right |= S.GetGamepadButton(p, B_DRIGHT);
    }
    s->buttons |= (uint32_t)up << 10 | (uint32_t)down << 11 | (uint32_t)left << 12 | (uint32_t)right << 13;
    int dx = right - left, dy = down - up;
    static const uint32_t pov[3][3] = { { 31500, 0, 4500 }, { 27000, 0xFFFFFFFFu, 9000 }, { 22500, 18000, 13500 } };
    s->pov = pov[dy + 1][dx + 1];
}

static void log_changes(const snap_t *s) {
    static snap_t last;
    int moved = 0;
    for (int i = 0; i < 5; i++) if (abs(s->axis[i] - last.axis[i]) >= 2500) moved = 1;
    if (s->buttons != last.buttons || s->pov != last.pov || moved) {
        NFS_LOG(BOOT, "pad: buttons %03X pov %d  X %d Y %d Z %d Rx %d Ry %d", s->buttons, (int)s->pov,
                s->axis[0], s->axis[1], s->axis[2], s->axis[3], s->axis[4]);
        last = *s;
    }
}

/* Back / Start (- / + on a Switch controller, Share / Options on a PlayStation one) are the game's Select and Start:
 * they reach it as its own keyboard actions (dinput_trace.c nfs_dinput_pad_key), not as joystick buttons. Its joypad
 * configuration has no Pause and puts Shift Down / Shift Up on buttons 7 and 8, where an Xbox layout has Back / Start.
 * Each acts when it is let go, unless the other was pressed meanwhile (Back + Start together open our menu). */
static volatile LONG g_hold, g_menu_open;   /* (set below: nfs_pad_hold_until_release, nfs_pad_set_menu_open) */
static void select_start_keys(uint32_t now, uint32_t was) {
    extern void nfs_dinput_pad_key(int start);
    static int chord;
    const uint32_t BACK = 1u << 6, START = 1u << 7;
    if ((now & BACK) && (now & START)) chord = 1;
    if (g_menu_open || g_hold) chord = 1;
    if ((was & BACK) && !(now & BACK) && !chord) nfs_dinput_pad_key(0);
    if ((was & START) && !(now & START) && !chord) nfs_dinput_pad_key(1);
    if (!(now & (BACK | START))) chord = 0;
}

static DWORD WINAPI pad_thread(void *arg) {
    (void)arg;
    const char *lg = getenv("NFSU2_PAD_LOG");
    int positional = g_positional, logging = lg && *lg == '1';
    S.SetHint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1");   /* the game's window need not have the focus */
    if (!S.Init(SDL_INIT_GAMEPAD)) { NFS_LOG(BOOT, "pad: SDL_Init failed: %s", S.GetError()); return 0; }
    NFS_LOG(BOOT, "pad: SDL3 reads the controllers (face buttons %s, stick dead zone %d %%)",
            positional ? "by position" : "by label", g_deadzone);
    InterlockedExchange(&g_running, 1);
    for (DWORD tick = 0;; tick++) {
        MSG m;                                    /* (SDL's hidden windows live on this thread) */
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        S.PumpEvents();                           /* updates the controllers, finds new ones */
        S.FlushEvents(0, 0xFFFFFFFFu);            /* (nobody reads SDL's event queue) */
        if (tick % 125 == 0) { close_gone_pads(); open_new_pads(positional); }   /* twice a second */
        snap_t s;
        read_pads(&s);
        if (logging) log_changes(&s);
        { static uint32_t was; extern void guide_block_press(void);
          if ((s.buttons & ~was) & (1u << 14)) guide_block_press();   /* (a DualSense's PS button never reaches XInput) */
          select_start_keys(s.buttons, was);
          { /* tests: NFSU2_PAD_KEYS=start@ms,back@ms (ms since the controllers started): Start / Back let go */
            static DWORD t0; static int done;
            const char *e = getenv("NFSU2_PAD_KEYS");
            extern void nfs_dinput_pad_key(int start);
            if (!t0) t0 = GetTickCount();
            for (int i = 0; e && *e && i < 32; i++) {
                const char *at = strchr(e, '@');
                if (!at) break;
                if (!(done & (1 << i)) && GetTickCount() - t0 >= (DWORD)atoi(at + 1)) {
                    done |= 1 << i;
                    nfs_dinput_pad_key(*e == 's');
                }
                e = strchr(at, ',');
                if (e) e++;
            }
          }
          was = s.buttons; }
        AcquireSRWLockExclusive(&g_lock);
        g_snap = s;
        ReleaseSRWLockExclusive(&g_lock);
        Sleep(4);
    }
}

/* the menu's settings, live */
void nfs_pad_set_positional(int on) { InterlockedExchange(&g_positional, on != 0); }
void nfs_pad_set_deadzone(int pct) { g_deadzone = pct < 0 ? 0 : pct > 90 ? 90 : pct; }

/* for the menu: the merged buttons (bits as snap_t's), the left stick (SDL's -32768..32767), and the
 * controllers' names; returns how many controllers SDL has open (0: none, or SDL not running) */
int nfs_pad_menu_state(uint32_t *buttons, int *lx, int *ly, char (*names)[48], int max) {
    snap_t s;
    AcquireSRWLockShared(&g_lock);
    s = g_snap;
    ReleaseSRWLockShared(&g_lock);
    if (!g_running) { *buttons = 0; *lx = *ly = 0; return 0; }
    *buttons = s.buttons; *lx = s.menu_lx; *ly = s.menu_ly;
    for (int k = 0; k < s.count && k < max && names; k++) memcpy(names[k], s.names[k], sizeof names[k]);
    return s.count;
}

/* After the menu closes, the game sees no controller input until every button is let go (the B that
 * closed it would otherwise reach the game as its own Back). */
void nfs_pad_hold_until_release(void) { InterlockedExchange(&g_hold, 1); }
void nfs_pad_set_menu_open(int open) { InterlockedExchange(&g_menu_open, open != 0); }
/* fe_pad_nav.c: 1 = a screen where D-pad down moves onto the help bar (down is not the game's there); 2 = on the help
 * bar (the D-pad, A, B and the left stick are the navigation's) */
static volatile LONG g_fe_mask;
void nfs_pad_set_fe_mask(int mask) { InterlockedExchange(&g_fe_mask, mask); }

void nfs_pad_start(void) {
    const char *e = getenv("NFSU2_SDL_PAD");
    if (e && *e == '0') { NFS_LOG(BOOT, "pad: NFSU2_SDL_PAD=0: controllers are read by DirectInput only"); return; }
    if (!load_sdl()) return;
    HANDLE t = CreateThread(NULL, 0, pad_thread, NULL, 0, NULL);
    if (t) CloseHandle(t);
}

/* ---- called from the GetDeviceState hook ---- */
#define MAXDEV 8
static struct { const void *dev; uint32_t vidpid; int known; } g_devs[MAXDEV];
static int g_ndevs;

/* Fills a DIJOYSTATE2 (272 bytes) for the DirectInput joystick `dev` and returns 1, or returns 0 to
 * leave the device to DirectInput. vidpid() gives the device's USB ids (DIPROP_VIDPID; 0 if none). */
int nfs_pad_fill(const void *dev, void *state, uint32_t (*vidpid)(const void *dev)) {
    if (!g_running) return 0;
    int d;
    for (d = 0; d < g_ndevs; d++) if (g_devs[d].dev == dev) break;
    if (d == g_ndevs) {
        if (g_ndevs == MAXDEV) return 0;
        g_devs[d].dev = dev;
        g_devs[d].vidpid = vidpid(dev);
        g_ndevs++;
        NFS_LOG(BOOT, "pad: DirectInput joystick %p is %04X:%04X", dev, g_devs[d].vidpid & 0xFFFF, g_devs[d].vidpid >> 16);
    }
    snap_t s;
    AcquireSRWLockShared(&g_lock);
    s = g_snap;
    ReleaseSRWLockShared(&g_lock);
    int ours = 0;
    for (int k = 0; k < s.count; k++) if (s.vidpid[k] == g_devs[d].vidpid) ours = 1;
    if (!ours) return 0;
    /* the first of SDL's controllers in the order the game reads them carries the merged state */
    int carrier = 1;
    for (int i = 0; i < d; i++)
        for (int k = 0; k < s.count; k++) if (s.vidpid[k] == g_devs[i].vidpid) carrier = 0;
    if (g_devs[d].known != 1 + carrier) {
        g_devs[d].known = 1 + carrier;
        NFS_LOG(BOOT, "pad: DirectInput joystick %p (%04X:%04X): %s", dev, g_devs[d].vidpid & 0xFFFF,
                g_devs[d].vidpid >> 16, carrier ? "carries every SDL controller" : "neutral (its input comes through the first)");
    }
    /* DIJOYSTATE2: lX lY lZ lRx lRy lRz, rglSlider[2], rgdwPOV[4], rgbButtons[128], then velocities... */
    uint8_t *b = (uint8_t *)state;
    int32_t *l = (int32_t *)state;
    memset(state, 0, 272);
    l[8] = l[9] = l[10] = l[11] = -1;                  /* every POV centred */
    if (g_hold && !(s.buttons & 0x3FFFu) && s.pov == 0xFFFFFFFFu) InterlockedExchange(&g_hold, 0);
    if (carrier && !g_hold && !g_menu_open) {
        for (int i = 0; i < 5; i++) l[i] = s.axis[i];
        l[5] = s.axis[2];   /* the triggers on Z Rotation too: the game's Throttle and Brake read it */
        l[8] = (int32_t)s.pov;
        for (int i = 0; i < 10; i++)   /* (Back and Start, 6 and 7, are keys: select_start_keys) */
            if (i != 6 && i != 7 && (s.buttons & (1u << i))) b[48 + i] = 0x80;
        if (g_fe_mask == 2) { l[0] = l[1] = 0; l[8] = -1; b[48] = b[49] = 0; }
        else if (g_fe_mask == 1 && (s.pov == 13500 || s.pov == 18000 || s.pov == 22500)) l[8] = -1;
    }
    if (carrier) {   /* tests: NFSU2_PAD_INJECT=button@ms[,button@ms...] presses DirectInput button n (0-based) for 300 ms */
        static DWORD t0;
        if (!t0) t0 = GetTickCount();
        const char *e = getenv("NFSU2_PAD_INJECT");
        for (; e && *e; ) {
            int n = atoi(e);
            const char *at = strchr(e, '@');
            if (!at) break;
            DWORD ms = (DWORD)atoi(at + 1), now = GetTickCount() - t0;
            if (n >= 0 && n < 128 && now >= ms && now < ms + 300) {
                if (!b[48 + n]) NFS_LOG(BOOT, "pad: test press of DirectInput button %d", n);
                b[48 + n] = 0x80;
            }
            e = strchr(at, ',');
            if (e) e++;
        }
    }
    return 1;
}
