/*
 * dinput_trace.c - name and watch the DirectInput 8 objects the game uses.
 *
 * Input goes through real dinput8.dll (keyboard/mouse/joystick devices,
 * SetCooperativeLevel on the game window, Acquire, GetDeviceState/Data).
 * Every call is logged the first few times and every failing HRESULT is
 * logged always, because a device that silently fails to acquire looks like
 * "the buttons do nothing".
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "native32.h"
#include "recomp_types.h"
#include "nfs_log.h"
#include "nfs_runtime.h"
#include "settings.h"
#include <stdlib.h>

/* ---- synthetic input (testing without focus) ----
 * NFSU2_TAP="appdata@ms[+holdms][,...]" (hex appdata, ms since start):
 * at that time the next GetDeviceData of the action-mapped device returns one
 * press event with that uAppData, and the release 150 ms later (or after
 * holdms: 01@100000+60000 holds Throttle for a minute). The
 * window needs no focus: a failing GetDeviceData is turned into S_OK. Enter is
 * appdata 0x20, Escape 0x1F in the tested build. */
static struct { uint32_t app, at, state, hold; } g_tap[64];
static int g_ntap;
static DWORD g_t0;
static void tap_init(void) {
    static int done; if (done) return; done = 1;
    g_t0 = GetTickCount();
    const char *e = getenv("NFSU2_TAP");
    while (e && *e && g_ntap < 64) {
        char *end; g_tap[g_ntap].app = strtoul(e, &end, 16);
        if (*end != '@') break;
        g_tap[g_ntap].at = strtoul(end + 1, &end, 10);
        g_tap[g_ntap].hold = *end == '+' ? strtoul(end + 1, &end, 10) : 150u;
        g_ntap++;
        e = *end == ',' ? end + 1 : NULL;
    }
    for (int i = 0; i < g_ntap; i++) NFS_LOG(WIN32, "NFSU2_TAP: appdata %02X at %u ms, held %u ms", g_tap[i].app, g_tap[i].at, g_tap[i].hold);
}
/* returns 1 if it wrote an event into the guest buffer */
static int tap_inject(const uint32_t *a) {
    DWORD now = GetTickCount() - g_t0;
    for (int i = 0; i < g_ntap; i++) {
        if (g_tap[i].state >= 2 || now < g_tap[i].at + (g_tap[i].state ? g_tap[i].hold : 0u)) continue;
        uint32_t *od = (uint32_t *)(uintptr_t)a[2], *cnt = (uint32_t *)(uintptr_t)a[3];
        if (!od || !cnt || *cnt == 0 && g_tap[i].state == 0 && 0) return 0;
        od[0] = 0; od[1] = g_tap[i].state == 0 ? 0x80 : 0; od[2] = GetTickCount(); od[3] = 0; od[4] = g_tap[i].app;
        *cnt = 1;
        NFS_LOG(WIN32, "NFSU2_TAP: injected appdata %02X %s at %u ms", g_tap[i].app, g_tap[i].state == 0 ? "press" : "release", now);
        g_tap[i].state++;
        return 1;
    }
    return 0;
}

static const char *k_di8[11] = { "QueryInterface", "AddRef", "Release", "CreateDevice", "EnumDevices",
    "GetDeviceStatus", "RunControlPanel", "Initialize", "FindDevice", "EnumDevicesBySemantics",
    "ConfigureDevices" };
#define NDEVM 32
static const char *k_did8[NDEVM] = { "QueryInterface", "AddRef", "Release", "GetCapabilities", "EnumObjects",
    "GetProperty", "SetProperty", "Acquire", "Unacquire", "GetDeviceState", "GetDeviceData",
    "SetDataFormat", "SetEventNotification", "SetCooperativeLevel", "GetObjectInfo", "GetDeviceInfo",
    "RunControlPanel", "Initialize", "CreateEffect", "EnumEffects", "GetEffectInfo",
    "GetForceFeedbackState", "SendForceFeedbackCommand", "EnumCreatedEffectObjects", "Escape", "Poll",
    "SendDeviceData", "EnumEffectsInFile", "WriteEffectToFile", "BuildActionMap", "SetActionMap",
    "GetImageInfo" };

static uint32_t g_di_vt[11];
#define MAXDEV 8
static struct { uint32_t obj, vt[NDEVM]; uint32_t calls[NDEVM], fails[NDEVM]; } g_dev[MAXDEV];
static int g_ndev;

void nfs_dinput_register(uint32_t di8) {
    const uint32_t *vt = *(const uint32_t **)(uintptr_t)di8;
    for (int i = 0; i < 11; i++) { g_di_vt[i] = vt[i]; native32_add_name(vt[i], "IDirectInput8", k_di8[i]); }
}

int nfs_dinput_post(uint32_t fn, const uint32_t *a, uint32_t ret) {
    if (g_di_vt[3] && fn == g_di_vt[3]) {                 /* IDirectInput8::CreateDevice(this, rguid, out, outer) */
        const uint32_t *g = (const uint32_t *)(uintptr_t)a[1];
        uint32_t dev = ret == 0 ? *(uint32_t *)(uintptr_t)a[2] : 0;
        NFS_LOG(WIN32, "DirectInput CreateDevice guid {%08X-...} -> %08X dev %08X", g ? g[0] : 0, ret, dev);
        if (dev && g_ndev < MAXDEV) {
            const uint32_t *vt = *(const uint32_t **)(uintptr_t)dev;
            g_dev[g_ndev].obj = dev;
            for (int i = 0; i < NDEVM; i++) { g_dev[g_ndev].vt[i] = vt[i]; native32_add_name(vt[i], "IDirectInputDevice8", k_did8[i]); }
            g_ndev++;
        }
        return 1;
    }
    for (int i = 0; i < 11; i++)
        if (g_di_vt[i] && fn == g_di_vt[i] && i != 1 && i != 2) {
            NFS_LOG(WIN32, "IDirectInput8 %08X %s(%08X %08X %08X %08X) -> %08X", a[0], k_di8[i], a[1], a[2], a[3], a[4], ret);
            return 1;
        }
    /* Devices handed to the game by EnumDevicesBySemantics' callback were never
     * returned by CreateDevice: recognise any object by its vtable, and give
     * each distinct `this` its own slot. */
    if (!g_ndev) return 0;
    int i;
    for (i = 0; i < NDEVM; i++) if (g_dev[0].vt[i] == fn) break;
    if (i == NDEVM) return 0;
    int d;
    for (d = 0; d < g_ndev; d++) if (g_dev[d].obj == a[0]) break;
    if (d == g_ndev) {
        if (g_ndev == MAXDEV) return 1;
        g_dev[d].obj = a[0];
        memcpy(g_dev[d].vt, g_dev[0].vt, sizeof g_dev[0].vt);
        g_ndev++;
        NFS_LOG(WIN32, "dinput: new device object dev%d = %08X (first call %s)", d, a[0], k_did8[i]);
    }
    uint32_t n = ++g_dev[d].calls[i];
    tap_init();
    if (i == 29 /* BuildActionMap */ || i == 30 /* SetActionMap */) {
        const uint32_t *f = (const uint32_t *)(uintptr_t)a[1];   /* DIACTIONFORMATA */
        /* dwSize, dwActionSize, dwDataSize, dwNumActions, rgoAction, guid[4], dwGenre,
         * dwBufferSize, lAxisMin, lAxisMax, hInstString, ftTimeStamp[2], dwCRC, tszActionMap */
        NFS_LOG(WIN32, "  DIACTIONFORMAT@%08X size %u actsize %u datasize %u n %u genre %08X buf %u hInstString %08X map \"%.40s\"",
                a[1], f[0], f[1], f[2], f[3], f[9], f[10], f[13], (const char *)&f[17]);
        const uint32_t *act = (const uint32_t *)(uintptr_t)f[4];   /* DIACTIONA: 40 bytes (dwActionSize) */
        for (uint32_t k = 0; k < f[3] && k < 3 && i == 29; k++, act += f[1] / 4)
            NFS_LOG(WIN32, "    action %u: appdata %08X semantic %08X flags %08X name/resid %08X how %08X",
                    k, act[0], act[1], act[2], act[3], act[9]);   /* dwHow is dword 9 */
    }
    /* The controller object (0x874C40 in the tested build) keeps an active-low
     * button mask at +8/+0xC, updated from the events right after
     * GetDeviceData. Log it on the call after any frame that had events. */
    /* pad event queue (0x865980: count, then 12-byte entries code/port/...),
     * logged while a synthetic tap is in flight */
    if (i == 25 /* Poll */ && g_ntap) {
        static uint32_t last_cnt = 0xFFFFFFFF; static int frames_after;
        uint32_t cnt = *(uint32_t *)(uintptr_t)0x865980;
        int active = 0;
        for (int k = 0; k < g_ntap; k++) if (g_tap[k].state == 1) active = 1;
        if (active) frames_after = 20;
        if ((frames_after > 0 || cnt != last_cnt) && cnt < 0x100) {
            const uint8_t *e = (const uint8_t *)(uintptr_t)(0x865980 + 4);
            if (cnt) NFS_LOG(WIN32, "padq: count %u%s first [code %04X port %02X src %02X %08X %08X]", cnt,
                    active ? " (key down)" : "", *(uint16_t *)e, e[2], e[3], *(uint32_t *)(e + 4), *(uint32_t *)(e + 8));
            if (frames_after > 0) frames_after--;
        }
        last_cnt = cnt;
    }
    static int s_pending;
    if (i == 25 /* Poll */ && s_pending) {
        s_pending = 0;
        uint32_t ctl = a[2];
        if (ctl >= 0x800000 && ctl < 0x932000)
            NFS_LOG(WIN32, "dinput: controller %08X mask after events: %08X %08X", ctl,
                    *(uint32_t *)(uintptr_t)(ctl + 8), *(uint32_t *)(uintptr_t)(ctl + 12));
    }
    if (i == 10 /* GetDeviceData */ && ret == 0 && a[3] && *(uint32_t *)(uintptr_t)a[3]) s_pending = 1;
    if (i == 10 /* GetDeviceData */ && ret == 0 && a[3] && *(uint32_t *)(uintptr_t)a[3]) {
        uint32_t cnt = *(uint32_t *)(uintptr_t)a[3];
        const uint32_t *od = (const uint32_t *)(uintptr_t)a[2];   /* DIDEVICEOBJECTDATA: ofs data stamp seq appdata */
        static uint32_t logged;
        if (logged++ < 64)
            NFS_LOG(WIN32, "dinput dev%d GetDeviceData -> %u events, first: ofs %08X data %08X appdata %08X",
                    d, cnt, od[0], od[1], od[4]);
    }
    if (ret & 0x80000000u) g_dev[d].fails[i]++;
    if (n <= 8 || ((ret & 0x80000000u) && g_dev[d].fails[i] <= 64))
        NFS_LOG(WIN32, "dinput dev%d %s(%08X %08X %08X) -> %08X%s", d, k_did8[i], a[1], a[2], a[3],
                ret, (ret & 0x80000000u) ? "  <-- FAILED" : "");
    return 1;
}


/* ---- GetDeviceData vtable hook: NFSU2_TAP for lifted and native guests ----
 * Every IDirectInputDevice8A in dinput8 shares one vtable, so a throwaway
 * keyboard device yields the slot the game's action-mapped device uses. */
typedef HRESULT (__stdcall *getdata_t)(void *, DWORD, void *, DWORD *, DWORD);
static getdata_t g_orig_getdata;
/* Keys pressed while our menu was open (src/ui/menu.cpp) wait in DirectInput's buffer: they are
 * dropped for a moment after it closes, so the Enter that chose a menu row doesn't also reach the game. */
static volatile DWORD g_drop_until;
static void *volatile g_mouse;       /* the game's mouse (read as DIMOUSESTATE2, 20 bytes) */
void nfs_dinput_menu(int open) {
    if (open) {
        void *m = g_mouse;           /* (an exclusive mouse hides the pointer and takes its messages: let go) */
        if (m) ((HRESULT (__stdcall *)(void *))(uintptr_t)(*(uint32_t **)m)[8])(m);   /* Unacquire */
    } else {
        g_drop_until = GetTickCount() + 300;
    }
}
/* The controller's Back / Start as the game's own keys (sdl_pad.c select_start_keys): Start is Menu Select in the
 * menus (Enter's action), Back is Menu Back (Esc's); in a race both are Pause (Esc's action there). The action is
 * looked up in the action format the game uses now, by its keyboard semantic, and handed to the game as a press and
 * a release in the keyboard's next reads. */
#define RACE_FORMAT 0x86F348u
static const uint32_t *volatile g_active_format;     /* DIACTIONFORMATA the game set last (hk_setmap) */
static uint32_t format_app_for_key(const uint32_t *f, uint32_t dik) {
    if (!f || !f[4] || f[1] < 40) return 0;
    for (uint32_t i = 0; i < f[3]; i++) {
        const uint32_t *a = (const uint32_t *)(uintptr_t)(f[4] + i * f[1]);
        if (a[1] == (0x81000400u | dik)) return a[0] ? a[0] : 0xFFFFFFFFu;
    }
    return 0;
}
static SRWLOCK g_padkey_lock = SRWLOCK_INIT;
static uint32_t g_padkey_q[8];   /* appdata, the release with bit 31 set */
static int g_padkey_n;
void nfs_dinput_pad_key(int start) {
    const uint32_t *f = g_active_format;
    int race = f && (uint32_t)(uintptr_t)f == RACE_FORMAT;
    uint32_t app = format_app_for_key(f, start && !race ? 0x1C /* DIK_RETURN */ : 0x01 /* DIK_ESCAPE */);
    if (!app) return;
    if (app == 0xFFFFFFFFu) app = 0;
    NFS_LOG(WIN32, "pad: %s -> the game's action %02X (%s)", start ? "Start (+)" : "Back (-)", app,
            race ? "race: Pause" : start ? "Menu Select" : "Menu Back");
    AcquireSRWLockExclusive(&g_padkey_lock);
    if (g_padkey_n <= 6) { g_padkey_q[g_padkey_n++] = app; g_padkey_q[g_padkey_n++] = app | 0x80000000u; }
    ReleaseSRWLockExclusive(&g_padkey_lock);
}
/* appends at most one queued event (a press, or later its release) to a read: one change per read, as a key gives */
static int padkey_inject(uint32_t *od, DWORD *cnt, DWORD want) {
    if (!g_padkey_n || *cnt >= want) return 0;
    static DWORD last;
    if (GetTickCount() - last < 60) return 0;   /* (a press and its release a few frames apart) */
    AcquireSRWLockExclusive(&g_padkey_lock);
    int done = 0;
    if (g_padkey_n) {
        uint32_t e = g_padkey_q[0], *r = od + *cnt * 5;
        r[0] = 0; r[1] = e & 0x80000000u ? 0 : 0x80; r[2] = GetTickCount(); r[3] = 0; r[4] = e & 0x7FFFFFFFu;
        (*cnt)++;
        memmove(g_padkey_q, g_padkey_q + 1, --g_padkey_n * sizeof g_padkey_q[0]);
        last = GetTickCount();
        done = 1;
    }
    ReleaseSRWLockExclusive(&g_padkey_lock);
    return done;
}
static HRESULT __stdcall hk_getdata(void *dev, DWORD cb, void *od, DWORD *cnt, DWORD flags) {
    DWORD want = cnt ? *cnt : 0;   /* (in: room for events; out: events returned) */
    HRESULT hr = g_orig_getdata(dev, cb, od, cnt, flags);
    if (hr >= 0 && cnt && (int)(g_drop_until - GetTickCount()) > 0) *cnt = 0;
    if (cb == 0x14 && od && cnt && !(flags & 1 /* DIGDD_PEEK */) && g_padkey_n) {
        if (hr < 0) *cnt = 0;
        if (padkey_inject((uint32_t *)od, cnt, want)) hr = 0;
    }
    if (g_ntap && cb == 0x14 && od && cnt) {
        uint32_t a[4] = { (uint32_t)(uintptr_t)dev, cb, (uint32_t)(uintptr_t)od, (uint32_t)(uintptr_t)cnt };
        if ((hr < 0 || *cnt == 0) && want) { if (tap_inject(a)) hr = 0; }
    }
    return hr;
}
/* ---- SetCooperativeLevel vtable hook: the controller stays with the game ----
 * A device acquired DISCL_FOREGROUND stops reporting when the game's window
 * loses the focus. While streaming to the TV the player may work in another
 * app on the PC monitor, and the controller must keep driving the game (the
 * game template's rule 12), so game controllers (every device that is not a
 * keyboard or a mouse) are switched to DISCL_BACKGROUND. Keyboard and mouse
 * stay foreground: they go to the focused app. Also with NFSU2_BACKGROUND=1;
 * LARECOMP_BACKGROUND_PAD=0 turns it off. If dinput8 refuses the background
 * level, the game's own request is made instead. */
#define DISCL_FOREGROUND_ 0x4u
#define DISCL_BACKGROUND_ 0x8u
typedef HRESULT (__stdcall *setcoop_t)(void *, HWND, DWORD);
typedef HRESULT (__stdcall *getcaps_t)(void *, void *);
static setcoop_t g_orig_setcoop;
static getcaps_t g_getcaps;
static int background_pad_wanted(void) {
    const char *off = getenv("LARECOMP_BACKGROUND_PAD");
    extern int nfs_stream_wanted(void);
    if (off && *off == '0') return 0;
    return nfs_stream_wanted() || nfs_setting(SET_KEEP_RUNNING);
}
static HRESULT __stdcall hk_setcoop(void *dev, HWND hwnd, DWORD flags) {
    if ((flags & DISCL_FOREGROUND_) && g_getcaps && background_pad_wanted()) {
        uint32_t caps[11] = { sizeof caps };            /* DIDEVCAPS: dwSize, dwFlags, dwDevType, ... */
        if (g_getcaps(dev, caps) == 0) {
            uint32_t type = caps[2] & 0xFF;
            if (type != 0x12 /* DI8DEVTYPE_MOUSE */ && type != 0x13 /* DI8DEVTYPE_KEYBOARD */) {
                DWORD bg = (flags & ~DISCL_FOREGROUND_) | DISCL_BACKGROUND_;
                HRESULT hr = g_orig_setcoop(dev, hwnd, bg);
                NFS_LOG(WIN32, "dinput: controller (type 0x%02X) SetCooperativeLevel 0x%lX -> 0x%lX (background): %08lX",
                        type, (unsigned long)flags, (unsigned long)bg, (unsigned long)hr);
                if (hr == 0) return hr;
            }
        }
    }
    return g_orig_setcoop(dev, hwnd, flags);
}

/* ---- SetActionMap vtable hook: which actions the game asks for ----
 * The game maps its actions with DirectInput action mapping: each action has
 * an application code (uAppData, what GetDeviceData returns) and a semantic
 * (DIAXIS_DRIVINGR_STEER, DIKEYBOARD_UP, ...). Every action format the game
 * sets is logged once in full, and the last one set is kept (the controller
 * layer finds the code of an action by its semantic in it). */
typedef HRESULT (__stdcall *setmap_t)(void *, void *, const char *, DWORD);
static setmap_t g_orig_setmap;
/* (g_active_format: DIACTIONFORMATA the game set last, defined above) */
const uint32_t *nfs_dinput_active_format(void) { return g_active_format; }
static setmap_t g_orig_buildmap;
static void dump_format(const void *fmt);
static HRESULT __stdcall hk_buildmap(void *dev, void *fmt, const char *user, DWORD flags) {
    HRESULT hr = g_orig_buildmap(dev, fmt, user, flags);
    dump_format(fmt);
    return hr;
}
static HRESULT __stdcall hk_setmap(void *dev, void *fmt, const char *user, DWORD flags) {
    HRESULT hr = g_orig_setmap(dev, fmt, user, flags);
    const uint32_t *f = (const uint32_t *)fmt;
    dump_format(fmt);
    if (f && f[3] && f[4]) g_active_format = f;
    return hr;
}
static void dump_format(const void *fmt) {
    const uint32_t *f = (const uint32_t *)fmt;
    if (f && f[3] && f[4]) {
        static const void *dumped[16]; static int ndumped;
        int seen = 0;
        for (int k = 0; k < ndumped; k++) if (dumped[k] == fmt) seen = 1;
        if (!seen && ndumped < 16) {
            dumped[ndumped++] = fmt;
            NFS_LOG(WIN32, "action format %p: %u actions, axis range %d..%d", fmt, f[3], (int)f[11], (int)f[12]);
            const uint32_t *act = (const uint32_t *)(uintptr_t)f[4];
            for (uint32_t k = 0; k < f[3]; k++, act += f[1] / 4) {
                const char *nm = act[3] > 0x10000 ? (const char *)(uintptr_t)act[3] : "";
                NFS_LOG(WIN32, "  action %2u app %02X semantic %08X flags %X how %X \"%.32s\"", k, act[0], act[1], act[2], act[9], nm);
            }
        }
    }
}

/* ---- joystick calls: the data format and axis ranges are logged; state reads go through SDL ---- */
typedef HRESULT (__stdcall *setfmt_t)(void *, const uint32_t *);
typedef HRESULT (__stdcall *setprop_t)(void *, const void *, const uint32_t *);
typedef HRESULT (__stdcall *getstate_t)(void *, DWORD, void *);
static setfmt_t g_orig_setfmt; static setprop_t g_orig_setprop; static getstate_t g_orig_getstate;
static HRESULT __stdcall hk_setfmt(void *dev, const uint32_t *f) {
    HRESULT hr = g_orig_setfmt(dev, f);
    /* DIDATAFORMAT: dwSize, dwObjSize, dwFlags, dwDataSize, dwNumObjs, rgodf (DIOBJECTDATAFORMAT: pguid, dwOfs, dwType, dwFlags) */
    NFS_LOG(WIN32, "dinput %p SetDataFormat: flags %X datasize %u objects %u -> %08lX", dev, f[2], f[3], f[4], (unsigned long)hr);
    const uint32_t *o = (const uint32_t *)(uintptr_t)f[5];
    for (uint32_t k = 0; k < f[4] && k < 48; k++, o += 4) {
        const uint32_t *g = (const uint32_t *)(uintptr_t)o[0];
        NFS_LOG(WIN32, "  obj %2u guid %08X ofs %3u type %08X flags %X", k, g ? g[0] : 0, o[1], o[2], o[3]);
    }
    return hr;
}
static HRESULT __stdcall hk_setprop(void *dev, const void *guid, const uint32_t *ph) {
    HRESULT hr = g_orig_setprop(dev, guid, ph);
    /* DIPROPHEADER dwSize, dwHeaderSize, dwObj, dwHow; DIPROPRANGE adds lMin, lMax */
    NFS_LOG(WIN32, "dinput %p SetProperty %u obj %u how %u size %u: %d %d -> %08lX", dev, (unsigned)(uintptr_t)guid,
            ph[2], ph[3], ph[0], ph[0] >= 20 ? (int)ph[4] : 0, ph[0] >= 24 ? (int)ph[5] : 0, (unsigned long)hr);
    return hr;
}
typedef HRESULT (__stdcall *getprop_t)(void *, const void *, uint32_t *);
static getprop_t g_getprop;
static uint32_t dev_vidpid(const void *dev) {
    uint32_t p[5] = { 20, 16, 0, 0 /* DIPH_DEVICE */, 0 };           /* DIPROPDWORD */
    return g_getprop && g_getprop((void *)dev, (const void *)(uintptr_t)24 /* DIPROP_VIDPID */, p) == 0 ? p[4] : 0;
}
/* Joysticks (the game reads them as DIJOYSTATE2, 272 bytes) take their state from SDL3 when it has
 * the controller (sdl_pad.c); the device's own read is still made, and its result ignored. */
static HRESULT __stdcall hk_getstate(void *dev, DWORD cb, void *data) {
    extern int nfs_pad_fill(const void *, void *, uint32_t (*)(const void *));
    HRESULT hr = g_orig_getstate(dev, cb, data);
    if (cb == 20) g_mouse = dev;
    if (cb == 272 && data && nfs_pad_fill(dev, data, dev_vidpid)) return 0;
    return hr;
}

void nfs_dinput_hook(uint32_t di8) {
    static const GUID kbd = { 0x6F1D2B61, 0xD5A0, 0x11CF, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
    typedef HRESULT (__stdcall *createdev_t)(void *, const GUID *, void **, void *);
    tap_init();
    if (g_orig_getdata) return;
    uint32_t *vt = *(uint32_t **)(uintptr_t)di8;
    void *dev = NULL;
    if (((createdev_t)(uintptr_t)vt[3])((void *)(uintptr_t)di8, &kbd, &dev, NULL) != 0 || !dev) return;
    uint32_t *dvt = *(uint32_t **)dev;
    DWORD old;
    VirtualProtect(&dvt[10], 4, PAGE_EXECUTE_READWRITE, &old);
    g_orig_getdata = (getdata_t)(uintptr_t)dvt[10];
    dvt[10] = (uint32_t)(uintptr_t)hk_getdata;
    VirtualProtect(&dvt[10], 4, old, &old);
    VirtualProtect(&dvt[13], 4, PAGE_EXECUTE_READWRITE, &old);
    g_getcaps = (getcaps_t)(uintptr_t)dvt[3];
    g_orig_setcoop = (setcoop_t)(uintptr_t)dvt[13];
    dvt[13] = (uint32_t)(uintptr_t)hk_setcoop;
    VirtualProtect(&dvt[13], 4, old, &old);
#define HOOK(slot, orig, fn) do { VirtualProtect(&dvt[slot], 4, PAGE_EXECUTE_READWRITE, &old); \
        *(uint32_t *)&(orig) = dvt[slot]; dvt[slot] = (uint32_t)(uintptr_t)(fn); VirtualProtect(&dvt[slot], 4, old, &old); } while (0)
    g_getprop = (getprop_t)(uintptr_t)dvt[5];
    HOOK(6, g_orig_setprop, hk_setprop);
    HOOK(9, g_orig_getstate, hk_getstate);
    HOOK(11, g_orig_setfmt, hk_setfmt);
    VirtualProtect(&dvt[29], 4, PAGE_EXECUTE_READWRITE, &old);
    g_orig_buildmap = (setmap_t)(uintptr_t)dvt[29];
    dvt[29] = (uint32_t)(uintptr_t)hk_buildmap;
    VirtualProtect(&dvt[29], 4, old, &old);
    VirtualProtect(&dvt[30], 4, PAGE_EXECUTE_READWRITE, &old);
    g_orig_setmap = (setmap_t)(uintptr_t)dvt[30];
    dvt[30] = (uint32_t)(uintptr_t)hk_setmap;
    VirtualProtect(&dvt[30], 4, old, &old);
    ((ULONG (__stdcall *)(void *))(uintptr_t)dvt[2])(dev);     /* Release */
    NFS_LOG(WIN32, "dinput: GetDeviceData hooked (vtable %08X)", (uint32_t)(uintptr_t)dvt);
}
