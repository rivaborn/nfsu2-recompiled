/*
 * fe_pad_nav.c - the front end's mouse-only buttons reached with the controller (2026-12-22).
 *
 * The PC front end has buttons only the mouse can press: the help bar's (UI_PC_Help_Bar.fng; Continue and Quit Game
 * on the main menu, Back on the screens below it). There, D-pad down moves onto the help bar: the game's own
 * cursor is put on its first button; D-pad left / right / up / down move between the visible buttons, A presses one
 * (a left click of the game's mouse), B or up from the top row goes back to the menu. Meanwhile the D-pad, A, B and
 * the left stick are kept from the game (sdl_pad.c nfs_pad_set_fe_mask). NFSU2_FE_NAV=0: off.
 * NFSU2_FE_NAV_SCREENS=<pkg.fng,...>: the screens where down enters; the default is the carousel menus, where the
 * game has no use for down: UI_Main.fng (the main menu), UI_QRModeSelect.fng (Quick Race), UI_OptionsMain.fng.
 * Tests: NFSU2_FE_NAV_TEST=down@ms,right@ms,a@ms,... (ms after the help bar is first reachable) presses those controller
 * buttons for the navigation only; NFSU2_FE_DUMP=1 logs every package's objects when the set of packages changes.
 *
 * The game's front end, as read from SPEED2.EXE:
 *   0x0050C8E0  first active package ([[0x8384C4]+8]+0xE4); a package links on through +4, its name (char *) is at
 *               +0xC, +0x1C is set on packages that take input, its first object is at +0x4C
 *   object      next +4, type +0x18 (5: a group, its children from +0x64; 2: text), flags +0x1C (bit 0: hidden;
 *               0x10000000: the help bar's mouse buttons), hash +0x10
 *   0x0051D9F0  bool rect(object, float out[4]): left, top, right, bottom, around the screen's centre; the mouse is
 *               compared as (x - [0x797D50], y - [0x78DA30]): 320 and 240, but widescreen.c widens x (426.7 at 16:9)
 *   0x008763D0  the mouse: +4 x, +8 y (from GetCursorPos, 640x480 or wider: see above), +0xC/+0x10 the last, +0x14/+0x18 the move,
 *               +0x21 left held, +0x22 pressed, +0x23 released; updated by 0x5BF860 at the end of the frame function
 *               (0x5D2C97); hooks: 0x5BF8CE inside it (nfs_fe_mouse), 0x5D2C9C after it (nfs_fe_frame)
 *   help bar    six slots in a 3x2 grid, text objects hashed 0xB8A7C6CC-0xB8A7C6D1
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "recomp_types.h"
#include "nfs_log.h"

static int env_on(const char *n) { const char *e = getenv(n); return e && *e == '1'; }

/* a cdecl guest function, the registers kept as they were */
static uint32_t guest_cdecl(uint32_t va, int n, const uint32_t *args) {
    recomp_func_t f = recomp_lookup_manual(va);
    if (!f) f = recomp_lookup(va);
    if (!f) return 0;
    uint32_t sv[8] = { g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi };
    for (int i = n - 1; i >= 0; i--) PUSH32(g_esp, args[i]);
    PUSH32(g_esp, RECOMP_RETADDR);
    uint32_t cur = g_cur_func;
    f();
    g_cur_func = cur;
    uint32_t r = g_eax;
    g_eax = sv[0]; g_ecx = sv[1]; g_edx = sv[2]; g_ebx = sv[3]; g_esp = sv[4]; g_ebp = sv[5]; g_esi = sv[6]; g_edi = sv[7];
    return r;
}

static const char *gstr(uint32_t p) {
    static char buf[4][64];
    static int k;
    char *b = buf[k++ & 3];
    b[0] = 0;
    if (p < 0x10000u) return "-";
    __try {
        int i = 0;
        for (; i < 63; i++) { char c = *(const char *)(uintptr_t)(p + i); if (!c) break; b[i] = (c >= 32 && c < 127) ? c : '?'; }
        b[i] = 0;
    } __except (1) { strcpy(b, "?"); }
    return b;
}

static uint32_t first_package(void) {
    uint32_t fe = MEM32(0x8384C4u);
    if (!fe) return 0;
    uint32_t e = MEM32(fe + 8);
    return e ? MEM32(e + 0xE4) : 0;
}

/* the object's rectangle through the game (0x51D9F0), on the guest stack */
static int obj_rect(uint32_t obj, float r[4]) {
    g_esp -= 32;
    uint32_t buf = g_esp + 8;
    uint32_t args[2] = { obj, buf };
    uint32_t ok = guest_cdecl(0x0051D9F0u, 2, args) & 0xFF;
    memcpy(r, (const void *)(uintptr_t)buf, 16);
    g_esp += 32;
    return (int)ok;
}

static void dump_list(const char *pn, uint32_t ob, int depth) {
    static int total;
    for (int k = 0; ob && k < 300 && total < 1500; ob = MEM32(ob + 4), k++, total++) {
        uint32_t type = MEM32(ob + 0x18), fl = MEM32(ob + 0x1C);
        float r[4] = { 0 };
        int ok = obj_rect(ob, r);
        NFS_LOG(BOOT, "[fe] %*s%s: obj %08X type %u flags %08X name %s hash %08X rect %d (%.0f,%.0f)-(%.0f,%.0f)", depth * 2, "",
                pn, ob, type, fl, gstr(MEM32(ob + 0x5C)), MEM32(ob + 0x10), ok, r[0], r[1], r[2], r[3]);
        if (type == 5 && depth < 4) dump_list(pn, MEM32(ob + 0x64), depth + 1);
    }
}

static void dump(void) {
    char sig[512] = "";
    int o = 0;
    for (uint32_t p = first_package(), n = 0; p && n < 32; p = MEM32(p + 4), n++)
        o += snprintf(sig + o, sizeof sig - o > 0 ? sizeof sig - o : 0, "%s%s,", gstr(MEM32(p + 0xC)), MEM32(p + 0x1C) ? "*" : "");
    static char last[512];
    if (!strcmp(sig, last)) return;
    strcpy(last, sig);
    NFS_LOG(BOOT, "[fe] packages: %s", sig);
    for (uint32_t p = first_package(), n = 0; p && n < 32; p = MEM32(p + 4), n++) {
        const char *pn = gstr(MEM32(p + 0xC));
        if (strcmp(pn, "UI_PC_Help_Bar.fng") && strcmp(pn, "UI_Main.fng") && strcmp(pn, "MC_Main.fng")) continue;
        dump_list(pn, MEM32(p + 0x4C), 0);
    }
}

/* ---- the navigation ---- */
enum { P_A = 1u << 0, P_B = 1u << 1, P_UP = 1u << 10, P_DOWN = 1u << 11, P_LEFT = 1u << 12, P_RIGHT = 1u << 13 };
extern int nfs_pad_menu_state(uint32_t *buttons, int *lx, int *ly, char (*names)[48], int max);
extern void nfs_pad_set_fe_mask(int mask);
extern void nfs_pad_hold_until_release(void);

typedef struct { uint32_t obj; float cx, cy; } btn_t;
static int g_nav;            /* 1: on the help bar */
static int g_sel;            /* the selected button (index into the sorted list) */
static uint32_t g_sel_obj;
static int g_click;          /* >0: mouse updates the button is still held for; <0: frames to wait after the release */
static uint32_t g_prev;
static DWORD g_t0;
static int32_t g_x, g_y;
static unsigned g_updates;    /* the cursor on the selected button (640x480) */

static uint32_t test_buttons(void) {   /* NFSU2_FE_NAV_TEST */
    static const char *e = (const char *)-1;
    if (e == (const char *)-1) e = getenv("NFSU2_FE_NAV_TEST");
    if (!e || !g_t0) return 0;
    DWORD now = GetTickCount() - g_t0;
    uint32_t b = 0;
    for (const char *s = e; s && *s; ) {
        const char *at = strchr(s, '@');
        if (!at) break;
        DWORD ms = (DWORD)atoi(at + 1);
        if (now >= ms && now < ms + 150) {
            b |= !strncmp(s, "down", 4) ? P_DOWN : !strncmp(s, "up", 2) ? P_UP : !strncmp(s, "left", 4) ? P_LEFT :
                 !strncmp(s, "right", 5) ? P_RIGHT : !strncmp(s, "a", 1) ? P_A : !strncmp(s, "b", 1) ? P_B : 0;
        }
        s = strchr(at, ',');
        if (s) s++;
    }
    return b;
}

static uint32_t find_package(const char *name) {
    for (uint32_t p = first_package(), n = 0; p && n < 32; p = MEM32(p + 4), n++)
        if (!strcmp(gstr(MEM32(p + 0xC)), name)) return p;
    return 0;
}

/* the first package taking input that is not the help bar (the screen) */
static const char *screen_name(void) {
    for (uint32_t p = first_package(), n = 0; p && n < 32; p = MEM32(p + 4), n++) {
        const char *s = gstr(MEM32(p + 0xC));
        if (MEM32(p + 0x1C) && strcmp(s, "UI_PC_Help_Bar.fng")) return s;
    }
    return "";
}

static int screen_allowed(const char *s) {
    const char *e = getenv("NFSU2_FE_NAV_SCREENS");
    if (!e || !*e) e = "UI_Main.fng,UI_QRModeSelect.fng,UI_OptionsMain.fng";
    size_t n = strlen(s);
    for (const char *p = e; n && (p = strstr(p, s)); p += n)
        if ((p == e || p[-1] == ',') && (p[n] == 0 || p[n] == ',')) return 1;
    return 0;
}

static int cmp_btn(const void *a, const void *b) {   /* rows top to bottom, then left to right */
    const btn_t *x = a, *y = b;
    if (x->cy < y->cy - 5) return -1;
    if (x->cy > y->cy + 5) return 1;
    return x->cx < y->cx ? -1 : x->cx > y->cx;
}

/* the help bar's visible buttons, sorted */
static int buttons(btn_t *out, int max) {
    uint32_t p = find_package("UI_PC_Help_Bar.fng");
    int n = 0;
    for (uint32_t ob = p ? MEM32(p + 0x4C) : 0, k = 0; ob && k < 200 && n < max; ob = MEM32(ob + 4), k++) {
        uint32_t fl = MEM32(ob + 0x1C);
        if (MEM32(ob + 0x18) != 2 || !(fl & 0x10000000u) || (fl & 1u)) continue;
        float r[4];
        if (!obj_rect(ob, r) || r[2] <= r[0]) continue;
        out[n].obj = ob; out[n].cx = (r[0] + r[2]) * 0.5f; out[n].cy = (r[1] + r[3]) * 0.5f;
        n++;
    }
    qsort(out, (size_t)n, sizeof out[0], cmp_btn);
    return n;
}

/* the nearest button in a direction (dx, dy), or -1 */
static int step(const btn_t *b, int n, int from, int dx, int dy) {
    int best = -1;
    float bd = 1e9f;
    for (int i = 0; i < n; i++) {
        if (i == from) continue;
        float ex = b[i].cx - b[from].cx, ey = b[i].cy - b[from].cy;
        if (dx && (ex * dx <= 5 || fabsf(ey) > 10)) continue;     /* same row */
        if (dy && ey * dy <= 5) continue;
        float d = dx ? fabsf(ex) : fabsf(ey) * 4 + fabsf(ex);
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}

static void leave(const char *why) {
    if (!g_nav) return;
    g_nav = 0; g_click = 0;
    nfs_pad_hold_until_release();
    NFS_LOG(BOOT, "[fe nav] off (%s)", why);
}

/* the hook at 0x5D2C9C: after the game's mouse update, once a front-end frame */
void nfs_fe_frame(void) {
    static int on = -1, d = -1;
    if (on < 0) { const char *e = getenv("NFSU2_FE_NAV"); on = !(e && *e == '0'); d = env_on("NFSU2_FE_DUMP"); }
    if (d) dump();
    if (!on) return;
    uint32_t pad = 0; int lx, ly;
    nfs_pad_menu_state(&pad, &lx, &ly, NULL, 0);
    pad |= test_buttons();
    uint32_t press = pad & ~g_prev;
    g_prev = pad;
    const char *scr = screen_name();
    int allowed = screen_allowed(scr);
    btn_t b[8];
    int n = (allowed || g_nav) ? buttons(b, 8) : 0;
    if (!g_t0 && allowed && n) g_t0 = GetTickCount();
    if (g_nav && (!allowed || !n)) leave(n ? "the screen changed" : "no buttons");
    if (!g_nav && allowed && n && (press & P_DOWN)) {
        g_nav = 1; g_sel = 0; g_click = 0;
        NFS_LOG(BOOT, "[fe nav] on: %d buttons on %s", n, scr);
        press = 0;
    }
    nfs_pad_set_fe_mask(g_nav ? 2 : allowed && n ? 1 : 0);
    if (!g_nav) return;
    /* keep the selection on the same object if the list moved */
    for (int i = 0; i < n; i++) if (b[i].obj == g_sel_obj) g_sel = i;
    if (g_sel >= n) g_sel = n - 1;
    if (!g_click) {
        int to = -2;
        if (press & P_LEFT) to = step(b, n, g_sel, -1, 0);
        if (press & P_RIGHT) to = step(b, n, g_sel, 1, 0);
        if (press & P_DOWN) to = step(b, n, g_sel, 0, 1);
        if (press & P_UP) { to = step(b, n, g_sel, 0, -1); if (to < 0) { leave("up"); return; } }
        if (press & P_B) { leave("B"); return; }
        if (to >= 0) { g_sel = to; NFS_LOG(BOOT, "[fe nav] on button %d of %d (hash %08X)", to, n, MEM32(b[to].obj + 0x10)); }
        if (press & P_A) { g_click = 4; NFS_LOG(BOOT, "[fe nav] press button %08X (hash %08X) on %s", b[g_sel].obj, MEM32(b[g_sel].obj + 0x10), scr); }
    }
    g_sel_obj = b[g_sel].obj;
    { float ox, oy;   /* the mouse's centre: 320, 240, and x widened by the widescreen fix (widescreen.c) */
      uint32_t ux = MEM32(0x797D50u), uy = MEM32(0x78DA30u);
      memcpy(&ox, &ux, 4); memcpy(&oy, &uy, 4);
      g_x = (int32_t)(b[g_sel].cx + ox + 0.5f);
      g_y = (int32_t)(b[g_sel].cy + oy + 0.5f); }
    if (env_on("NFSU2_FE_DUMP")) {
        uint32_t m = 0x8763D0u; static int k;
        if (k++ % 10 == 0 || g_click)
            NFS_LOG(BOOT, "[fe nav] mouse dev %08X pos %d,%d last %d,%d move %d,%d flags %02X %02X %02X %02X | [87077C] %u updates %u click %d",
                    MEM32(m), MEM32(m + 4), MEM32(m + 8), MEM32(m + 0xC), MEM32(m + 0x10), MEM32(m + 0x14), MEM32(m + 0x18),
                    MEM8(m + 0x20), MEM8(m + 0x21), MEM8(m + 0x22), MEM8(m + 0x23), MEM32(0x87077Cu), g_updates, g_click);
    }
    if (g_click < 0 && ++g_click == 0) leave("pressed");   /* (a few frames after the release, for the queued message) */
}

/* the hook at 0x5BF8CE, in the game's mouse update (0x5BF860, esi = the mouse) after the position is read from
 * GetCursorPos and before the buttons: while on the help bar the cursor is put on the selected button and the left
 * button of the DIMOUSESTATE on the stack ([esp+0x14], low byte) held for the click; the game makes its own edges */
void nfs_fe_mouse(void) {
    g_updates++;
    if (!g_nav) return;
    uint32_t m = g_esi;
    MEM32(m + 4) = (uint32_t)g_x;
    MEM32(m + 8) = (uint32_t)g_y;
    MEM32(m + 0x14) = (uint32_t)(g_x - (int32_t)MEM32(m + 0xC));
    MEM32(m + 0x18) = (uint32_t)(g_y - (int32_t)MEM32(m + 0x10));
    MEM8(g_esp + 0x14) = 0;
    if (g_click > 1) { MEM8(g_esp + 0x14) = 0x80; g_click--; }
    else if (g_click == 1) g_click = -4;   /* released here, on the button */
}
