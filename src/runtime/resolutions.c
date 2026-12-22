/*
 * resolutions.c - the game's resolution option with wide sizes up to 4K (2026-12-22).
 *
 * NFSU2 knows six sizes, all 4:3 or 5:4 (640x480 ... 1600x1200): index 0x870D1C (g_RacingResolution) picks one.
 * On a 16:9 TV every one of them was stretched sideways. This follows the resolution part of ThirteenAG's
 * NFSUnderground2 FusionFix (WidescreenFixesPack, MIT, Resolution.ixx), which patches x86 bytes; here the lifted
 * functions are replaced (config/overrides.txt):
 *   0x005BF610  the size of an index (the getter: CreateDevice, Reset, the HUD);
 *   0x0049B600  the option's left / right: the next or previous size, in size order;
 *   0x0049B690  the option's label: "WxH";
 *   0x005BE690  the clamp of every option to what the hardware allows: the same 24 clamps, and the resolution is
 *               checked against this list instead of the six-entry table at 0x86E880 (the mod repoints it).
 * Indices 0-5 stay the game's own six sizes, so its defaults (the stores at 0x5BE9AC, 0x5CED2E, 0x5D2768, which
 * the mod removes) still mean what they meant. Indices 6 and up are the wide sizes and the displays' own sizes.
 * The registry keeps the size itself, packed as the mod does ((w << 16) | h | 0x80000000), not an index whose
 * meaning would change with the list (win32_shims.c, RegSetValueExA / RegQueryValueExA). Windowed (the default),
 * the back buffer is scaled to the window, so every size is offered; fullscreen (--fullscreen), only the sizes the
 * main display lists. NFSU2_WIDE_RES=0: the game's six only.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "recomp_types.h"
#include "nfs_log.h"

#define RES_INDEX 0x870D1Cu
#define MAX_RES 40
typedef struct { uint32_t w, h; char label[24]; } res_t;
static res_t g_res[MAX_RES];
static int g_nres;
extern int g_nfs_windowed;

static int wide_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NFSU2_WIDE_RES"); on = !(e && *e == '0'); }
    return on;
}

static int find(uint32_t w, uint32_t h) {
    for (int i = 0; i < g_nres; i++) if (g_res[i].w == w && g_res[i].h == h) return i;
    return -1;
}
static int add(uint32_t w, uint32_t h) {
    int i = find(w, h);
    if (i >= 0 || g_nres >= MAX_RES || w < 640 || h < 480 || w > 7680 || h > 4320) return i;
    g_res[g_nres].w = w, g_res[g_nres].h = h;
    snprintf(g_res[g_nres].label, sizeof g_res[g_nres].label, "%ux%u", w, h);
    return g_nres++;
}

static void build(void) {
    static const uint32_t classic[6][2] = { {640, 480}, {800, 600}, {1024, 768}, {1280, 960}, {1280, 1024}, {1600, 1200} };
    static const uint32_t wide[][2] = { {1280, 720}, {1280, 800}, {1366, 768}, {1600, 900}, {1680, 1050},
                                        {1920, 1080}, {1920, 1200}, {2560, 1440}, {3840, 2160} };
    if (g_nres) return;
    for (int i = 0; i < 6; i++) add(classic[i][0], classic[i][1]);
    if (!wide_on()) return;
    for (unsigned i = 0; i < sizeof wide / sizeof wide[0]; i++) add(wide[i][0], wide[i][1]);
    /* each display's own size (the TV's virtual display, the handheld's screen) */
    DISPLAY_DEVICEA dd; DEVMODEA dm;
    for (DWORD k = 0; dd.cb = sizeof dd, EnumDisplayDevicesA(NULL, k, &dd, 0); k++) {
        if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
        memset(&dm, 0, sizeof dm); dm.dmSize = sizeof dm;
        if (EnumDisplaySettingsA(dd.DeviceName, ENUM_CURRENT_SETTINGS, &dm)) add(dm.dmPelsWidth, dm.dmPelsHeight);
    }
    char line[600]; int n = 0;
    for (int i = 0; i < g_nres && n < (int)sizeof line - 16; i++) n += snprintf(line + n, sizeof line - n, " %s", g_res[i].label);
    NFS_LOG(BOOT, "resolutions: %d offered (index: size):%s (NFSU2_WIDE_RES=0: the game's six)", g_nres, line);
}

static void clamp_index(void);

/* fullscreen: only what the main display lists */
static int available(int i) {
    if (i < 0 || i >= g_nres) return 0;
    if (g_nfs_windowed) return 1;
    DEVMODEA dm; memset(&dm, 0, sizeof dm); dm.dmSize = sizeof dm;
    for (DWORD k = 0; EnumDisplaySettingsA(NULL, k, &dm); k++)
        if (dm.dmPelsWidth == g_res[i].w && dm.dmPelsHeight == g_res[i].h) return 1;
    return 0;
}

static uint64_t order(int i) { return ((uint64_t)g_res[i].w * g_res[i].h << 16) | g_res[i].w; }
/* the next larger (dir 1) or smaller (dir -1) available size than index i, or i */
static int step(int i, int dir) {
    int best = i;
    for (int j = 0; j < g_nres; j++) {
        if (j == i || !available(j)) continue;
        if (i < 0 || i >= g_nres) return j;
        uint64_t oj = order(j), oi = order(i);
        if (dir > 0 ? oj > oi && (best == i || oj < order(best)) : oj < oi && (best == i || oj > order(best))) best = j;
    }
    return best;
}

/* ---- used by the registry shims (win32_shims.c) ---- */
uint32_t nfs_res_pack(uint32_t index) {
    build();
    if (index >= (uint32_t)g_nres) return index;
    return 0x80000000u | (g_res[index].w << 16) | (g_res[index].h & 0xFFFFu);
}
uint32_t nfs_res_unpack(uint32_t v) {
    build();
    if (!(v & 0x80000000u)) return v;   /* (an index the game wrote before: 0-5, its own six) */
    uint32_t w = (v >> 16) & 0x7FFFu, h = v & 0xFFFFu;
    int i = find(w, h);
    if (i < 0) i = add(w, h);           /* (a display size no longer attached: kept) */
    return i < 0 ? 2u : (uint32_t)i;
}

/* ---- the overrides (calling convention: overrides.c) ---- */
static void guest_call(uint32_t va, int n, const uint32_t *args) {
    recomp_func_t f = recomp_lookup_manual(va);
    if (!f) f = recomp_lookup(va);
    if (!f) { NFS_LOG(BOOT, "resolutions: no lifted function at %08X", va); return; }
    for (int i = n - 1; i >= 0; i--) PUSH32(g_esp, args[i]);
    PUSH32(g_esp, RECOMP_RETADDR);
    uint32_t cur = g_cur_func;
    f();                       /* (pops its return slot; cdecl: the caller pops the arguments) */
    g_cur_func = cur;
    g_esp += 4u * (uint32_t)n;
}

/* 0x005BF610: void __stdcall GetRacingResolution(int *w, int *h) */
static void ov_res_get(void) {
    build();
    uint32_t pw = MEM32(g_esp + 4), ph = MEM32(g_esp + 8), i = MEM32(RES_INDEX);
    if (i < (uint32_t)g_nres) { MEM32(pw) = g_res[i].w; MEM32(ph) = g_res[i].h; }
    g_esp += 12;
}

/* 0x0049B600: the option's action handler, thiscall (this, ?, action) */
static void ov_res_step(void) {
    build();
    uint32_t self = g_ecx, action = MEM32(g_esp + 8);
    int old = (int)MEM32(RES_INDEX), i = old;
    if (action == 0xB5971BF1u) i = step(old, 1);
    else if (action == 0x9120409Eu) i = step(old, -1);
    if (i != old && available(i)) {
        MEM32(RES_INDEX) = (uint32_t)i;
        MEM8(0x8709D1u) = 1;   /* (the video settings changed: 0x5D2850 resets the device) */
    }
    uint32_t method = MEM32(MEM32(self) + 0xC);   /* this->vtable[3]: the option's refresh */
    g_ecx = self;
    guest_call(method, 0, NULL);
    g_esp += 12;
}

/* 0x0049B690: the option's label, thiscall (this) */
static void ov_res_label(void) {
    build();
    uint32_t self = g_ecx, i = MEM32(RES_INDEX);
    uint32_t a1[2] = { MEM32(self + 0x2C), 0xA9A76BBAu };   /* FEngSetLanguageHash(title, "Resolution") */
    guest_call(0x0050C900u, 2, a1);
    if (i < (uint32_t)g_nres) {
        uint32_t a2[2] = { MEM32(self + 0x30), (uint32_t)(uintptr_t)g_res[i].label };   /* FEString set */
        guest_call(0x00537BE0u, 2, a2);
    }
    g_esp += 4;
}

/* 0x005BE690: every option clamped to the hardware's maximum (read from the original: if max < setting,
 * setting = max; signed), then the resolution kept to an available size */
static void ov_clamp_settings(void) {
    static const uint32_t k[][2] = {
        {0x8764d0, 0x870cb8}, {0x8764d4, 0x870cbc}, {0x8764d8, 0x870cc0}, {0x8764dc, 0x870cc4}, {0x8764e0, 0x870cc8},
        {0x8764e4, 0x870ccc}, {0x8764e8, 0x870cd0}, {0x8764ec, 0x870cd4}, {0x8764f0, 0x870cd8}, {0x8764f4, 0x870cdc},
        {0x8764f8, 0x870ce0}, {0x8764fc, 0x870ce4}, {0x876500, 0x870ce8}, {0x876504, 0x870cec}, {0x876508, 0x870cf0},
        {0x87650c, 0x870cf4}, {0x876510, 0x870cf8}, {0x876520, 0x870d08}, {0x876518, 0x870d00}, {0x876514, 0x870cfc},
        {0x876524, 0x870d0c}, {0x876528, 0x870d10}, {0x87652c, 0x870d14}, {0x876530, 0x870d18} };
    for (unsigned j = 0; j < sizeof k / sizeof k[0]; j++)
        if ((int32_t)MEM32(k[j][0]) < (int32_t)MEM32(k[j][1])) MEM32(k[j][1]) = MEM32(k[j][0]);
    build();
    clamp_index();
    g_eax = MEM32(RES_INDEX);
    g_esp += 4;
}

/* Hook before 0x005BE845, eax = the index just read: the same clamp's instructions where the lifter copied them
 * (the tail jumps of sub_005BE9F0 and sub_005CEC90 to 0x5BE690 became gotos into private copies, past the
 * override). The list's check is made here; the copy is then given an index of the six whose flag at 0x86E880 is
 * set, so it returns without storing anything (and does not read past the six-entry table). */
static void clamp_index(void) {
    int i = (int)MEM32(RES_INDEX);
    if (available(i)) return;
    int j = step(i < 0 || i >= g_nres ? 2 : i, -1);
    if (!available(j)) j = step(j, 1);
    if (available(j)) {
        NFS_LOG(BOOT, "resolutions: index %d not available, %s instead", i, g_res[j].label);
        MEM32(RES_INDEX) = (uint32_t)j;
    }
}
void nfs_res_clamp_hook(void) {
    build();
    clamp_index();
    uint32_t i = MEM32(RES_INDEX);
    if (i < 6 && MEM32(0x86E880u + 4 * i)) { g_eax = i; return; }
    for (uint32_t k = 0; k < 6; k++) if (MEM32(0x86E880u + 4 * k)) { g_eax = k; return; }
    g_eax = i < 6 ? i : 0;   /* (no flag set: the copy walks down and stores nothing past index 0) */
}

void *nfs_res_override(uint32_t va) {
    switch (va) {
    case 0x005BF610u: return (void *)ov_res_get;
    case 0x0049B600u: return (void *)ov_res_step;
    case 0x0049B690u: return (void *)ov_res_label;
    case 0x005BE690u: return (void *)ov_clamp_settings;
    }
    return NULL;
}
