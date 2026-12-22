/*
 * d3d9_trace.c - which part of Direct3D 9 NFSU2 uses, measured at runtime.
 *
 * The game calls the real d3d9.dll through COM vtables. native32's post-call
 * hook sees every bridged call; when Direct3DCreate9 returns an IDirect3D9 and
 * CreateDevice returns an IDirect3DDevice9, their vtable slots get names, and
 * from then on every method call is counted and its interesting arguments
 * (states, formats, FVFs, primitive types) are recorded.
 *
 *   D3D_TRACE=0        off
 *   D3D_TRACE=summary  counts + one line per 60 frames (default)
 *   D3D_TRACE=full     plus one log line per D3D call (slow)
 *
 * The report (logs/d3d9_usage_<stamp>.txt) is the specification for the
 * future Vulkan renderer, so it lists every value seen, not just counts.
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <intrin.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native32.h"
#include "nfs_log.h"
#include "nfs_runtime.h"
#include "nfs_widescreen.h"
#include "nfs_stream.h"
#include "settings.h"

static const char *k_d3d9[17] = {
    "QueryInterface", "AddRef", "Release", "RegisterSoftwareDevice", "GetAdapterCount",
    "GetAdapterIdentifier", "GetAdapterModeCount", "EnumAdapterModes", "GetAdapterDisplayMode",
    "CheckDeviceType", "CheckDeviceFormat", "CheckDeviceMultiSampleType", "CheckDepthStencilMatch",
    "CheckDeviceFormatConversion", "GetDeviceCaps", "GetAdapterMonitor", "CreateDevice" };

#define NDEV 119
static const char *k_dev[NDEV] = {
    "QueryInterface", "AddRef", "Release", "TestCooperativeLevel", "GetAvailableTextureMem",
    "EvictManagedResources", "GetDirect3D", "GetDeviceCaps", "GetDisplayMode", "GetCreationParameters",
    "SetCursorProperties", "SetCursorPosition", "ShowCursor", "CreateAdditionalSwapChain", "GetSwapChain",
    "GetNumberOfSwapChains", "Reset", "Present", "GetBackBuffer", "GetRasterStatus", "SetDialogBoxMode",
    "SetGammaRamp", "GetGammaRamp", "CreateTexture", "CreateVolumeTexture", "CreateCubeTexture",
    "CreateVertexBuffer", "CreateIndexBuffer", "CreateRenderTarget", "CreateDepthStencilSurface",
    "UpdateSurface", "UpdateTexture", "GetRenderTargetData", "GetFrontBufferData", "StretchRect",
    "ColorFill", "CreateOffscreenPlainSurface", "SetRenderTarget", "GetRenderTarget",
    "SetDepthStencilSurface", "GetDepthStencilSurface", "BeginScene", "EndScene", "Clear", "SetTransform",
    "GetTransform", "MultiplyTransform", "SetViewport", "GetViewport", "SetMaterial", "GetMaterial",
    "SetLight", "GetLight", "LightEnable", "GetLightEnable", "SetClipPlane", "GetClipPlane",
    "SetRenderState", "GetRenderState", "CreateStateBlock", "BeginStateBlock", "EndStateBlock",
    "SetClipStatus", "GetClipStatus", "GetTexture", "SetTexture", "GetTextureStageState",
    "SetTextureStageState", "GetSamplerState", "SetSamplerState", "ValidateDevice", "SetPaletteEntries",
    "GetPaletteEntries", "SetCurrentTexturePalette", "GetCurrentTexturePalette", "SetScissorRect",
    "GetScissorRect", "SetSoftwareVertexProcessing", "GetSoftwareVertexProcessing", "SetNPatchMode",
    "GetNPatchMode", "DrawPrimitive", "DrawIndexedPrimitive", "DrawPrimitiveUP", "DrawIndexedPrimitiveUP",
    "ProcessVertices", "CreateVertexDeclaration", "SetVertexDeclaration", "GetVertexDeclaration", "SetFVF",
    "GetFVF", "CreateVertexShader", "SetVertexShader", "GetVertexShader", "SetVertexShaderConstantF",
    "GetVertexShaderConstantF", "SetVertexShaderConstantI", "GetVertexShaderConstantI",
    "SetVertexShaderConstantB", "GetVertexShaderConstantB", "SetStreamSource", "GetStreamSource",
    "SetStreamSourceFreq", "GetStreamSourceFreq", "SetIndices", "GetIndices", "CreatePixelShader",
    "SetPixelShader", "GetPixelShader", "SetPixelShaderConstantF", "GetPixelShaderConstantF",
    "SetPixelShaderConstantI", "GetPixelShaderConstantI", "SetPixelShaderConstantB",
    "GetPixelShaderConstantB", "DrawRectPatch", "DrawTriPatch", "DeletePatch", "CreateQuery" };

enum { D_PRESENT = 17, D_CREATETEX = 23, D_CREATECUBE = 25, D_CREATEVB = 26, D_CREATEIB = 27,
       D_CREATERT = 28, D_CREATEDS = 29, D_CLEAR = 43, D_SETRS = 57, D_SETTEX = 65, D_SETTSS = 67,
       D_SETSS = 69, D_DRAWP = 81, D_DRAWIP = 82, D_DRAWPUP = 83, D_DRAWIPUP = 84, D_CREATEDECL = 86,
       D_SETFVF = 89, D_CREATEVS = 91, D_CREATEPS = 106, D_RESET = 16 };

static int g_mode = 0;                 /* 0 counts only, 1 summary (D3D_TRACE=1: value sets, NaN checks, the usage report), 2 full */
static uint32_t g_d3d_vt[17], g_dev_vt[NDEV];
static uint64_t g_count[NDEV], g_frame_count[NDEV];
static uint32_t g_frames;
/* sets of values seen: small open tables */
typedef struct { uint32_t v[256]; uint32_t n[256]; int len; } vset;
static vset s_rs, s_tss, s_ss, s_texfmt, s_cubefmt, s_rtfmt, s_dsfmt, s_fvf, s_prim, s_vbusage, s_ibfmt;
static uint32_t s_tex_max_w, s_tex_max_h, s_vs_created, s_ps_created, s_decl_created;
static char g_pp[512];

static void vs_add(vset *s, uint32_t v) {
    for (int i = 0; i < s->len; i++) if (s->v[i] == v) { s->n[i]++; return; }
    if (s->len < 256) { s->v[s->len] = v; s->n[s->len++] = 1; }
}
/* fn -> device method index, an open-addressed map built when the device's vtable is recorded (post runs on every
 * native call: a linear scan of the 119 methods was a measurable share of the frame) */
static struct { uint32_t fn; int16_t i; } g_dev_map[512];
static void dev_map_build(void) {
    memset(g_dev_map, 0, sizeof g_dev_map);
    for (int i = 0; i < NDEV; i++) {
        uint32_t h = (g_dev_vt[i] * 2654435761u) >> 23;
        while (g_dev_map[h].fn && g_dev_map[h].fn != g_dev_vt[i]) h = (h + 1) & 511;
        if (!g_dev_map[h].fn) { g_dev_map[h].fn = g_dev_vt[i]; g_dev_map[h].i = (int16_t)i; }
    }
}
static int dev_index(uint32_t fn) {
    for (uint32_t h = (fn * 2654435761u) >> 23, n = 0; n < 512; h = (h + 1) & 511, n++) {
        if (!g_dev_map[h].fn) return -1;
        if (g_dev_map[h].fn == fn) return g_dev_map[h].i;
    }
    return -1;
}

static void dump_set(FILE *f, const char *title, vset *s, int hex) {
    fprintf(f, "%s (%d distinct):", title, s->len);
    for (int i = 0; i < s->len; i++) fprintf(f, hex ? " 0x%X(x%u)" : " %u(x%u)", s->v[i], s->n[i]);
    fputc('\n', f);
}

void nfs_d3d9_write_report(void) {
    if (!g_mode || !g_dev_vt[0]) return;
    char path[700];
    snprintf(path, sizeof path, "%s/d3d9_usage_%s.txt", nfs_log_dir(), nfs_log_stamp());
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "NFSU2 Direct3D 9 usage (measured), %u frames presented\n\n", g_frames);
    fprintf(f, "CreateDevice: %s\n\n", g_pp);
    fprintf(f, "Methods called (total):\n");
    for (int i = 0; i < NDEV; i++) if (g_count[i]) fprintf(f, "  %-28s %llu\n", k_dev[i], g_count[i]);
    fputc('\n', f);
    dump_set(f, "SetRenderState D3DRENDERSTATETYPE", &s_rs, 0);
    dump_set(f, "SetTextureStageState D3DTEXTURESTAGESTATETYPE", &s_tss, 0);
    dump_set(f, "SetSamplerState D3DSAMPLERSTATETYPE", &s_ss, 0);
    dump_set(f, "CreateTexture D3DFORMAT", &s_texfmt, 0);
    dump_set(f, "CreateCubeTexture D3DFORMAT", &s_cubefmt, 0);
    dump_set(f, "CreateRenderTarget D3DFORMAT", &s_rtfmt, 0);
    dump_set(f, "CreateDepthStencilSurface D3DFORMAT", &s_dsfmt, 0);
    dump_set(f, "CreateVertexBuffer usage", &s_vbusage, 1);
    dump_set(f, "CreateIndexBuffer D3DFORMAT", &s_ibfmt, 0);
    dump_set(f, "SetFVF", &s_fvf, 1);
    dump_set(f, "Draw* D3DPRIMITIVETYPE", &s_prim, 0);
    fprintf(f, "largest texture: %ux%u\nvertex shaders created: %u, pixel shaders created: %u, vertex declarations: %u\n",
            s_tex_max_w, s_tex_max_h, s_vs_created, s_ps_created, s_decl_created);
    fclose(f);
}

int nfs_dinput_post(uint32_t fn, const uint32_t *a, uint32_t ret);

/* Name any unnamed native target "module+0xOFF" once, so traces and crash
 * reports say which DLL a COM/GetProcAddress call went to. */
/* Kept calls (native32_set_keep): Direct3D 9 calls that cannot wait on another guest thread run with the machine
 * held -- tens of thousands a frame, each otherwise a hand-over of the machine lock to the sound thread and back.
 * Not Reset, Present or EndScene (they block, or run our overlay). NFSU2_KEEP=0: none. */
static int in_d3d9(uint32_t va) {
    static HMODULE d3d9;
    HMODULE m = NULL;
    if (!d3d9) d3d9 = GetModuleHandleA("d3d9.dll");
    return d3d9 && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                      (LPCSTR)(uintptr_t)va, &m) && m == d3d9;
}


/* ---- direct calls: the hot device methods without the bridge ----
 * A race frame makes ~60,000 Direct3D calls, nearly all state setters. Through the bridge each one copied 24
 * argument slots, checked the x87 stack, saved and restored the last error and ran both hooks. These methods are
 * answered in the lifted model instead (native32_set_direct): the shim reads `this` and the arguments from the
 * guest stack, calls the device, pops them (stdcall) and returns the HRESULT in eax, with the machine held. Only
 * methods that cannot wait on another guest thread; Present, Reset, EndScene, Clear and the render-target calls
 * stay on the bridge. The counts still feed the "frame N" lines. NFSU2_D3D_DIRECT=0: off. */
extern uint32_t g_eax, g_esp;
static uint32_t g_real[NDEV];
/* NFSU2_PERF=1: the time of each direct call (they skip the bridge, so its timing); perf.c reports them */
extern int g_nfs_perf_full;
uint64_t g_direct_ticks[NDEV + 3], g_direct_calls[NDEV + 3];   /* (+3: vertex, index buffers' Lock/Unlock, state blocks) */
const char *nfs_d3d9_method_name(int i) { return i >= 0 && i < NDEV ? k_dev[i] : i == NDEV ? "VB Lock/Unlock" : i == NDEV + 1 ? "IB Lock/Unlock" : i == NDEV + 2 ? "StateBlock Capture/Apply" : "?"; }
#define DT_BEGIN uint64_t _t0 = g_nfs_perf_full ? __rdtsc() : 0
#define DT_END(i) do { if (_t0) { g_direct_ticks[i] += __rdtsc() - _t0; g_direct_calls[i]++; } } while (0)

#define SARG(i) (*(uint32_t *)(uintptr_t)(g_esp + 4 + 4 * (i)))
typedef uint32_t (__stdcall *f2_t)(uint32_t, uint32_t);
typedef uint32_t (__stdcall *f3_t)(uint32_t, uint32_t, uint32_t);
typedef uint32_t (__stdcall *f4_t)(uint32_t, uint32_t, uint32_t, uint32_t);
typedef uint32_t (__stdcall *f5_t)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
typedef uint32_t (__stdcall *f7_t)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
typedef uint32_t (__stdcall *f9_t)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
#define DSHIM2(i) static void dshim_##i(void) { g_count[i]++; g_frame_count[i]++; DT_BEGIN; g_eax = ((f2_t)g_real[i])(SARG(0), SARG(1)); DT_END(i); g_esp += 12; }
#define DSHIM3(i) static void dshim_##i(void) { g_count[i]++; g_frame_count[i]++; DT_BEGIN; g_eax = ((f3_t)g_real[i])(SARG(0), SARG(1), SARG(2)); DT_END(i); g_esp += 16; }
#define DSHIM4(i) static void dshim_##i(void) { g_count[i]++; g_frame_count[i]++; DT_BEGIN; g_eax = ((f4_t)g_real[i])(SARG(0), SARG(1), SARG(2), SARG(3)); DT_END(i); g_esp += 20; }
#define DSHIM5(i) static void dshim_##i(void) { g_count[i]++; g_frame_count[i]++; DT_BEGIN; g_eax = ((f5_t)g_real[i])(SARG(0), SARG(1), SARG(2), SARG(3), SARG(4)); DT_END(i); g_esp += 24; }
#define DSHIM7(i) static void dshim_##i(void) { g_count[i]++; g_frame_count[i]++; DT_BEGIN; g_eax = ((f7_t)g_real[i])(SARG(0), SARG(1), SARG(2), SARG(3), SARG(4), SARG(5), SARG(6)); DT_END(i); g_esp += 32; }
#define DSHIM9(i) static void dshim_##i(void) { g_count[i]++; g_frame_count[i]++; DT_BEGIN; g_eax = ((f9_t)g_real[i])(SARG(0), SARG(1), SARG(2), SARG(3), SARG(4), SARG(5), SARG(6), SARG(7), SARG(8)); DT_END(i); g_esp += 40; }
/* Repeated state is not sent again. A race frame sets ~14,000 render states for ~1,400 draws, most of them to the
 * value already set; each still costs a trip through the d3d9 runtime. The last value of each render state,
 * sampler state, texture stage state, texture and shader is kept with a generation; a call with the same value in the
 * same generation returns D3D_OK at once. The generation moves (everything unknown again) at device creation, Reset,
 * Present (the overlay draws natively), BeginStateBlock/EndStateBlock and any state block's Apply; while a state
 * block records, every call goes through (it is recorded, not applied). NFSU2_D3D_FILTER=0: off. */
static uint32_t g_fgen = 1, g_frec, g_fdev, g_filter_on = 1;
static uint64_t g_filtered, g_frame_filtered;
typedef struct { uint32_t v, gen; } fval_t;
static fval_t g_frs[256], g_fss[21][16], g_ftss[8][33], g_ftex[21], g_fvs, g_fps;
static void filter_invalidate(void) { g_fgen++; }
static __forceinline int same(fval_t *c, uint32_t dev, uint32_t v) {
    if (!g_filter_on || g_frec || dev != g_fdev) return 0;
    if (c->gen == g_fgen && c->v == v) { g_filtered++; g_frame_filtered++; return 1; }
    return 0;
}
static __forceinline void note(fval_t *c, uint32_t dev, uint32_t v, uint32_t hr) {
    if (g_frec || dev != g_fdev) return;
    if (hr == 0) { c->v = v; c->gen = g_fgen; } else c->gen = 0;
}
static int samp_slot(uint32_t s) { return s < 16 ? (int)s : s >= 256 && s <= 260 ? (int)(s - 256 + 16) : -1; }
static void dshim_57(void) {   /* SetRenderState(this, state, value) */
    uint32_t dev = SARG(0), st = SARG(1), v = SARG(2);
    g_count[57]++; g_frame_count[57]++;
    fval_t *c = st < 256 ? &g_frs[st] : NULL;
    if (c && same(c, dev, v)) { g_eax = 0; g_esp += 16; return; }
    DT_BEGIN; uint32_t hr = ((f3_t)g_real[57])(dev, st, v); DT_END(57);
    if (c) note(c, dev, v, hr);
    g_eax = hr; g_esp += 16;
}
static void dshim_69(void) {   /* SetSamplerState(this, sampler, type, value) */
    uint32_t dev = SARG(0), s = SARG(1), ty = SARG(2), v = SARG(3);
    g_count[69]++; g_frame_count[69]++;
    int k = samp_slot(s);
    fval_t *c = k >= 0 && ty < 16 ? &g_fss[k][ty] : NULL;
    if (c && same(c, dev, v)) { g_eax = 0; g_esp += 20; return; }
    DT_BEGIN; uint32_t hr = ((f4_t)g_real[69])(dev, s, ty, v); DT_END(69);
    if (c) note(c, dev, v, hr);
    g_eax = hr; g_esp += 20;
}
static void dshim_67(void) {   /* SetTextureStageState(this, stage, type, value) */
    uint32_t dev = SARG(0), s = SARG(1), ty = SARG(2), v = SARG(3);
    g_count[67]++; g_frame_count[67]++;
    fval_t *c = s < 8 && ty < 33 ? &g_ftss[s][ty] : NULL;
    if (c && same(c, dev, v)) { g_eax = 0; g_esp += 20; return; }
    DT_BEGIN; uint32_t hr = ((f4_t)g_real[67])(dev, s, ty, v); DT_END(67);
    if (c) note(c, dev, v, hr);
    g_eax = hr; g_esp += 20;
}
static void dshim_65(void) {   /* SetTexture(this, stage, texture): the device holds the bound texture, so its address is not reused */
    uint32_t dev = SARG(0), s = SARG(1), v = SARG(2);
    g_count[65]++; g_frame_count[65]++;
    int k = samp_slot(s);
    fval_t *c = k >= 0 ? &g_ftex[k] : NULL;
    if (c && same(c, dev, v)) { g_eax = 0; g_esp += 16; return; }
    DT_BEGIN; uint32_t hr = ((f3_t)g_real[65])(dev, s, v); DT_END(65);
    if (c) note(c, dev, v, hr);
    g_eax = hr; g_esp += 16;
}
static void dshim_107(void) {   /* SetPixelShader(this, shader) */
    uint32_t dev = SARG(0), v = SARG(1);
    g_count[107]++; g_frame_count[107]++;
    if (same(&g_fps, dev, v)) { g_eax = 0; g_esp += 12; return; }
    DT_BEGIN; uint32_t hr = ((f2_t)g_real[107])(dev, v); DT_END(107);
    note(&g_fps, dev, v, hr);
    g_eax = hr; g_esp += 12;
}
static void dshim_92(void) {   /* SetVertexShader(this, shader) */
    uint32_t dev = SARG(0), v = SARG(1);
    g_count[92]++; g_frame_count[92]++;
    if (same(&g_fvs, dev, v)) { g_eax = 0; g_esp += 12; return; }
    DT_BEGIN; uint32_t hr = ((f2_t)g_real[92])(dev, v); DT_END(92);
    note(&g_fvs, dev, v, hr);
    g_eax = hr; g_esp += 12;
}
DSHIM4(94)  /* SetVertexShaderConstantF(this, start, data, count) */
DSHIM4(109) /* SetPixelShaderConstantF */
DSHIM7(82)  /* DrawIndexedPrimitive(this, type, base, min, num, start, count) */
DSHIM4(81)  /* DrawPrimitive(this, type, start, count) */
DSHIM5(83)  /* DrawPrimitiveUP(this, type, count, data, stride) */
DSHIM9(84)  /* DrawIndexedPrimitiveUP */
DSHIM5(100) /* SetStreamSource(this, stream, vb, offset, stride) */
DSHIM2(104) /* SetIndices */
DSHIM2(87)  /* SetVertexDeclaration */
DSHIM2(89)  /* SetFVF */
DSHIM3(44)  /* SetTransform(this, type, matrix) */
DSHIM2(47)  /* SetViewport */
DSHIM2(75)  /* SetScissorRect */
DSHIM3(102) /* SetStreamSourceFreq */
static const struct { int i; recomp_func_t f; } k_direct[] = {
    { 57, dshim_57 }, { 69, dshim_69 }, { 67, dshim_67 }, { 65, dshim_65 }, { 107, dshim_107 }, { 92, dshim_92 },
    { 94, dshim_94 }, { 109, dshim_109 }, { 82, dshim_82 }, { 81, dshim_81 }, { 83, dshim_83 }, { 84, dshim_84 },
    { 100, dshim_100 }, { 104, dshim_104 }, { 87, dshim_87 }, { 89, dshim_89 }, { 44, dshim_44 }, { 47, dshim_47 },
    { 75, dshim_75 }, { 102, dshim_102 },
};
typedef uint32_t (__stdcall *f1_t)(uint32_t);
static uint32_t g_real1[16];
#define DSHIM1(n) static void dshim1_##n(void) { g_eax = ((f1_t)g_real1[n])(SARG(0)); g_esp += 8; }
DSHIM1(0) DSHIM1(1) DSHIM1(2) DSHIM1(3) DSHIM1(4) DSHIM1(5) DSHIM1(6) DSHIM1(7)
DSHIM1(8) DSHIM1(9) DSHIM1(10) DSHIM1(11) DSHIM1(12) DSHIM1(13) DSHIM1(14) DSHIM1(15)
static const recomp_func_t k_dshim1[16] = { dshim1_0, dshim1_1, dshim1_2, dshim1_3, dshim1_4, dshim1_5, dshim1_6, dshim1_7,
                                            dshim1_8, dshim1_9, dshim1_10, dshim1_11, dshim1_12, dshim1_13, dshim1_14, dshim1_15 };
static uint32_t g_last_this;
/* fn was just called with `this` = g_last_this: if it is that object's AddRef or Release (vtable slot 1 or 2), answer
 * later calls directly (they cannot wait on a guest thread; Release may free the object, as through the bridge). */
static void addref_release_direct(uint32_t fn) {
    static int n;
    const char *e = getenv("NFSU2_D3D_DIRECT");
    if (n == 16 || (e && *e == '0') || g_last_this < 0x10000u) return;   /* not an object: no probe (the crash reporter sees even a caught fault) */
    int slot = 0;
    __try {
        const uint32_t *vt = *(const uint32_t **)(uintptr_t)g_last_this;
        if (vt && vt[1] == fn) slot = 1;
        else if (vt && vt[2] == fn) slot = 2;
    } __except (1) { slot = 0; }
    if (!slot) return;
    g_real1[n] = fn;
    native32_set_direct(fn, k_dshim1[n]);
    NFS_LOG(D3D9, "direct calls: %s at %08X (vtable slot %d)", slot == 1 ? "AddRef" : "Release", fn, slot);
    n++;
}

/* Vertex and index buffers' Lock and Unlock (vtable slots 11 and 12): ~350 of each a race frame, every one through
 * the bridge before. They wait on the GPU at worst, never on a guest thread. Taken from the first buffer of each kind
 * the device creates. NFSU2_D3D_DIRECT=0 or NFSU2_D3D_DIRECT_OBJ=0: off. */
static uint32_t g_buf_real[4];   /* VB Lock, VB Unlock, IB Lock, IB Unlock */
/* (NFSU2_LOCK_STATS=1: each vertex / index buffer Lock timed, grouped by its flags and the buffer's usage and pool,
 * logged every 5 s: which locks wait for the GPU) */
static int g_lock_stats = -1;
typedef struct { uint32_t key; uint64_t n, slow; double ms, worst; } lockstat_t;
static lockstat_t g_ls[32];
static void lock_stat(int ib, uint32_t obj, uint32_t flags, double ms) {
    uint32_t desc[6] = {0};
    typedef HRESULT (__stdcall *getdesc_t)(uint32_t, uint32_t *);
    __try { ((getdesc_t)(*(uint32_t **)(uintptr_t)obj)[13])(obj, desc); } __except (1) { }
    uint32_t usage = ib ? desc[2] : desc[2], pool = desc[3];   /* (VB and IB descs: Format, Type, Usage, Pool, Size, ...) */
    uint32_t key = (uint32_t)ib << 31 | (flags & 0x3010u) << 8 | (usage & 0x208u) | (pool & 3u);
    int i = 0;
    while (i < 32 && g_ls[i].n && g_ls[i].key != key) i++;
    if (i == 32) return;
    g_ls[i].key = key; g_ls[i].n++; g_ls[i].ms += ms; if (ms > 0.1) g_ls[i].slow++; if (ms > g_ls[i].worst) g_ls[i].worst = ms;
    static DWORD last; DWORD now = GetTickCount();
    if (!last) last = now;
    if (now - last < 5000) return;
    last = now;
    char line[1500]; int o = 0;
    for (int k = 0; k < 32 && g_ls[k].n && o < 1400; k++) {
        uint32_t kk = g_ls[k].key, f = (kk >> 8) & 0x3010u;
        o += snprintf(line + o, sizeof line - o, " | %s %s%s%s%s pool %u: %llu locks %.2f ms (%llu over 0.1 ms, worst %.2f)",
                      kk >> 31 ? "IB" : "VB", f & 0x2000 ? "DISCARD" : f & 0x1000 ? "NOOVERWRITE" : f & 0x10 ? "READONLY" : "plain",
                      kk & 0x200 ? " dynamic" : "", kk & 0x8 ? " writeonly" : "", "", kk & 3u,
                      (unsigned long long)g_ls[k].n, g_ls[k].ms, (unsigned long long)g_ls[k].slow, g_ls[k].worst);
    }
    NFS_LOG(D3D9, "[locks 5 s]%s", line);
    memset(g_ls, 0, sizeof g_ls);
}
static void timed_lock(int ib) {
    if (g_lock_stats < 0) { const char *e = getenv("NFSU2_LOCK_STATS"); g_lock_stats = e && *e == '1'; }
    uint32_t obj = SARG(0), flags = SARG(4);
    LARGE_INTEGER a, b, f;
    if (g_lock_stats) QueryPerformanceCounter(&a);
    g_eax = ((f5_t)g_buf_real[2 * ib])(SARG(0), SARG(1), SARG(2), SARG(3), SARG(4));
    if (g_lock_stats) { QueryPerformanceCounter(&b); QueryPerformanceFrequency(&f); lock_stat(ib, obj, flags, (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)f.QuadPart); }
}
static void bshim_vb_lock(void)   { DT_BEGIN; timed_lock(0); DT_END(NDEV); g_esp += 24; }
static void bshim_vb_unlock(void) { DT_BEGIN; g_eax = ((f1_t)g_buf_real[1])(SARG(0)); DT_END(NDEV); g_esp += 8; }
static void bshim_ib_lock(void)   { DT_BEGIN; timed_lock(1); DT_END(NDEV + 1); g_esp += 24; }
static void bshim_ib_unlock(void) { DT_BEGIN; g_eax = ((f1_t)g_buf_real[3])(SARG(0)); DT_END(NDEV + 1); g_esp += 8; }
static void buffer_direct(int ib, uint32_t obj) {
    static const recomp_func_t k[4] = { bshim_vb_lock, bshim_vb_unlock, bshim_ib_lock, bshim_ib_unlock };
    const char *e = getenv("NFSU2_D3D_DIRECT"), *e2 = getenv("NFSU2_D3D_DIRECT_OBJ");
    if ((e && *e == '0') || (e2 && *e2 == '0') || g_buf_real[2 * ib] || obj < 0x10000u) return;
    const uint32_t *vt = *(const uint32_t **)(uintptr_t)obj;
    if (!in_d3d9(vt[11]) || !in_d3d9(vt[12])) return;
    for (int s = 0; s < 2; s++) { g_buf_real[2 * ib + s] = vt[11 + s]; native32_set_direct(vt[11 + s], k[2 * ib + s]); }
    NFS_LOG(D3D9, "direct calls: %s buffers' Lock and Unlock", ib ? "index" : "vertex");
}

static void direct_install(const uint32_t *vt) {
    const char *e = getenv("NFSU2_D3D_DIRECT");
    if (e && *e == '0') return;
    for (unsigned k = 0; k < sizeof k_direct / sizeof k_direct[0]; k++) {
        int i = k_direct[k].i;
        if (!in_d3d9(vt[i])) continue;   /* (a slot already hooked by us stays on the bridge) */
        g_real[i] = vt[i];
        native32_set_direct(vt[i], k_direct[k].f);
    }
    static int s_logged;
    if (!s_logged++) NFS_LOG(D3D9, "direct calls: %u device methods without the bridge (NFSU2_D3D_DIRECT=0: off)",
                             (unsigned)(sizeof k_direct / sizeof k_direct[0]));
}
static int g_keep_cheap;
static void name_unknown(uint32_t fn) {
    if (native32_name(fn)) return;
    HMODULE m = NULL; char path[MAX_PATH] = "?", off[24];
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(uintptr_t)fn, &m)) GetModuleFileNameA(m, path, MAX_PATH);
    const char *b = strrchr(path, '\\'); b = b ? b + 1 : path;
    snprintf(off, sizeof off, "+0x%X", (unsigned)(fn - (uint32_t)(uintptr_t)m));
    native32_add_name(fn, b, off);
    if (native32_keep_on && m && m == GetModuleHandleA("d3d9.dll")) native32_set_keep(fn, NATIVE32_KEEP_FREE);   /* (buffers', textures') */
    if (g_keep_cheap && m && m == GetModuleHandleA("dsound.dll")) native32_set_keep(fn, NATIVE32_KEEP_ALWAYS);   /* (sound buffers' methods) */
    /* AddRef / Release of Direct3D objects (textures: ~7,500 each a race frame): direct calls too */
    if (m && m == GetModuleHandleA("d3d9.dll")) addref_release_direct(fn);

    if (m && m == GetModuleHandleA("d3d9.dll") && g_last_this >= 0x10000u) {   /* which method: its slot in `this`'s vtable */
        int slot = -1; uint32_t vt0 = 0;
        __try { const uint32_t *vt = *(const uint32_t **)(uintptr_t)g_last_this; vt0 = (uint32_t)(uintptr_t)vt;
                for (int k = 0; k < 64 && slot < 0; k++) if (vt[k] == fn) slot = k; } __except (1) { }
        NFS_LOG(D3D9, "d3d9%s: slot %d of the vtable at %08X (this %08X)", off, slot, vt0, g_last_this);
    }

    /* Code the game wrote at run time (its sound mixer): kept whole, so its thousands of calls back into lifted code
     * nest inside one claim of the machine instead of taking it each time. */
    MEMORY_BASIC_INFORMATION mbi;
    static int s_mixer = -1;
    if (s_mixer < 0) { const char *e = getenv("NFSU2_KEEP_MIXER"); s_mixer = e && *e == '1'; }   /* (measured slower: off) */
    if (!m && native32_keep_on && s_mixer && VirtualQuery((void *)(uintptr_t)fn, &mbi, sizeof mbi) && mbi.Type == MEM_PRIVATE &&
        mbi.Protect == PAGE_EXECUTE_READWRITE) {
        native32_set_keep(fn, NATIVE32_KEEP_ALWAYS);
        static int s_n;
        if (s_n++ < 4) NFS_LOG(CPU, "generated code at %08X (allocation %08X): kept whole", fn, (unsigned)(uintptr_t)mbi.AllocationBase);
    }
}

static void overlay_keep_hooked(uint32_t dev);
extern int g_nfs_perf;
void nfs_perf_pre(uint32_t fn, const uint32_t *a);
void nfs_perf_post(uint32_t fn, int is_present);
void nfs_perf_init(void);
double nfs_audio_watch_secs(void);
static uint32_t g_sb_apply[4];   /* IDirect3DStateBlock9::Apply (vtable slot 5) of the state blocks seen */
/* Capture and Apply (slots 4 and 5): ~350 of each a race frame (the game saves and restores state around its draws),
 * through the bridge before. Direct, like the device's state calls; Apply still resets the repeated-state filter.
 * NFSU2_D3D_DIRECT=0 or NFSU2_D3D_DIRECT_OBJ=0: off. */
static uint32_t g_sb_capture[4];
#define SBSHIM(k) \
    static void sbshim_capture_##k(void) { DT_BEGIN; g_eax = ((f1_t)g_sb_capture[k])(SARG(0)); DT_END(NDEV + 2); g_esp += 8; } \
    static void sbshim_apply_##k(void) { DT_BEGIN; g_eax = ((f1_t)g_sb_apply[k])(SARG(0)); DT_END(NDEV + 2); filter_invalidate(); g_esp += 8; }
SBSHIM(0) SBSHIM(1) SBSHIM(2) SBSHIM(3)
static const recomp_func_t k_sb_capture[4] = { sbshim_capture_0, sbshim_capture_1, sbshim_capture_2, sbshim_capture_3 };
static const recomp_func_t k_sb_apply[4] = { sbshim_apply_0, sbshim_apply_1, sbshim_apply_2, sbshim_apply_3 };
static void note_stateblock(uint32_t sb) {
    if (sb < 0x10000u) return;
    const uint32_t *vt = *(const uint32_t **)(uintptr_t)sb;
    uint32_t ap = vt[5];
    for (int k = 0; k < 4; k++) {
        if (g_sb_apply[k] == ap) return;
        if (!g_sb_apply[k]) {
            g_sb_apply[k] = ap;
            const char *e = getenv("NFSU2_D3D_DIRECT"), *e2 = getenv("NFSU2_D3D_DIRECT_OBJ");
            int direct = !(e && *e == '0') && !(e2 && *e2 == '0') && in_d3d9(vt[4]) && in_d3d9(ap);
            if (direct) { g_sb_capture[k] = vt[4]; native32_set_direct(vt[4], k_sb_capture[k]); native32_set_direct(ap, k_sb_apply[k]); }
            NFS_LOG(D3D9, "state block Apply at %08X: repeated-state filter resets there%s", ap, direct ? "; Capture and Apply are direct calls" : "");
            return;
        }
    }
}
/* DirectSound failures: every failed call into dsound.dll (HRESULT < 0) is logged, the first 40 in full and then each
 * new code once, with the time since start. The game never re-opens its sound, so a device that is reset under it (the
 * output switched, its format changed, a stream's sink restarted) shows here as failures from then on: lasting silence. */
static void ds_watch(uint32_t fn, const uint32_t *a, uint32_t ret) {
    static uint32_t lo, hi, probe, codes[16]; static int n;
    if (!hi) {
        if ((probe++ & 255) != 0) return;
        HMODULE m = GetModuleHandleA("dsound.dll");
        if (!m) return;
        lo = (uint32_t)(uintptr_t)m;
        hi = lo + ((IMAGE_NT_HEADERS32 *)((char *)m + ((IMAGE_DOS_HEADER *)m)->e_lfanew))->OptionalHeader.SizeOfImage;
        NFS_LOG(BOOT, "sound: dsound.dll at %08X: failed DirectSound calls are logged", lo);
    }
    if (fn < lo || fn >= hi) return;
    static int first;
    if (!first) { first = 1; NFS_LOG(BOOT, "sound: the game's first DirectSound call at %.1f s (it opens the default output then)", nfs_audio_watch_secs()); }
    if ((int32_t)ret >= 0) return;
    int k, seen = 0;
    for (k = 0; k < 16 && codes[k]; k++) if (codes[k] == ret) { seen = 1; break; }
    if (!seen && k < 16) codes[k] = ret;
    if (n++ < 40 || !seen)
        NFS_LOG(BOOT, "sound: DirectSound call dsound+%05X (this %08X) failed %08X at %.1f s (failure %d)", fn - lo, a[0], ret,
                nfs_audio_watch_secs(), n);
}

static void post(uint32_t fn, const uint32_t *a, uint32_t ret) {
    g_last_this = a[0];
    ds_watch(fn, a, ret);
    if (fn == g_sb_apply[0] || fn == g_sb_apply[1] || fn == g_sb_apply[2] || fn == g_sb_apply[3]) filter_invalidate();
    if (g_nfs_perf) nfs_perf_post(fn, g_dev_vt[0] && fn == g_dev_vt[D_PRESENT]);
    name_unknown(fn);
    static uint32_t d9lo, d9hi;   /* d3d9.dll's image: its calls (most of a frame's) skip the DirectInput checks */
    if (!d9hi) {
        HMODULE m = GetModuleHandleA("d3d9.dll");
        if (m) { d9lo = (uint32_t)(uintptr_t)m; d9hi = d9lo + ((IMAGE_NT_HEADERS32 *)((char *)m + ((IMAGE_DOS_HEADER *)m)->e_lfanew))->OptionalHeader.SizeOfImage; }
    }
    int is_d3d9 = fn >= d9lo && fn < d9hi;
    if (g_dev_vt[0] && fn == g_dev_vt[42] /* EndScene */) overlay_keep_hooked(a[0]);
    if (!is_d3d9 && nfs_dinput_post(fn, a, ret)) return;
    if (g_d3d_vt[0] && is_d3d9) for (int k = 3; k < 17; k++)
        if (fn == g_d3d_vt[k] && (ret & 0x80000000u) && k != 16) {
            static uint32_t s_f3[17];
            if (s_f3[k]++ < 16) NFS_LOG(D3D9, "FAILED IDirect3D9::%s(%08X %08X %08X %08X %08X) -> %08X",
                                        k_d3d9[k], a[1], a[2], a[3], a[4], a[5], ret);
        }
    if (g_d3d_vt[16] && fn == g_d3d_vt[16]) {               /* IDirect3D9::CreateDevice */
        const uint32_t *pp = (const uint32_t *)(uintptr_t)a[5];
        snprintf(g_pp, sizeof g_pp,
                 "adapter %u type %u hwnd %08X behavior 0x%X | backbuffer %ux%u fmt %u count %u, "
                 "msaa %u/%u, swap %u, windowed %u, autodepth %u fmt %u, flags 0x%X, refresh %u, interval 0x%X -> hr %08X",
                 a[1], a[2], a[3], a[4], pp[0], pp[1], pp[2], pp[3], pp[4], pp[5], pp[6], pp[8], pp[9], pp[10],
                 pp[11], pp[12], pp[13], ret);
        NFS_LOG(D3D9, "CreateDevice: %s", g_pp);
        if (ret == 0) {
            uint32_t dev = *(uint32_t *)(uintptr_t)a[6];
            const uint32_t *vt = *(const uint32_t **)(uintptr_t)dev;
            for (int i = 0; i < NDEV; i++) { g_dev_vt[i] = vt[i]; native32_add_name(vt[i], "IDirect3DDevice9", k_dev[i]); }
            dev_map_build();
            direct_install(vt);
            {   const char *e = getenv("NFSU2_D3D_FILTER");
                g_filter_on = !(e && *e == '0');
                g_fdev = dev; g_frec = 0; filter_invalidate();
                NFS_LOG(D3D9, "repeated state calls: %s (NFSU2_D3D_FILTER=0: sent anyway)", g_filter_on ? "not sent again" : "sent");
            }
            if (native32_keep_on)
                for (int i = 0; i < NDEV; i++)
                    if (i != 16 && i != D_PRESENT && i != 42 && in_d3d9(vt[i])) native32_set_keep(vt[i], NATIVE32_KEEP_FREE);
            NFS_LOG(D3D9, "IDirect3DDevice9 %08X", dev);
        }
        return;
    }
    if (!g_dev_vt[0]) return;
    int i = dev_index(fn);
    if (i < 0) return;
    g_count[i]++; g_frame_count[i]++;
    /* every failing HRESULT, the first 16 per method (AddRef/Release return counts) */
    static uint32_t s_fail[NDEV];
    if (i > 2 && (ret & 0x80000000u) && s_fail[i]++ < 16)
        NFS_LOG(D3D9, "FAILED %s(%08X %08X %08X %08X %08X) -> %08X", k_dev[i], a[1], a[2], a[3], a[4], a[5], ret);
    if (i == D_RESET) NFS_LOG(D3D9, "Reset -> %08X", ret);
    if (i == 37 && ret == 0) { extern void nfs_gpu_rt(void *, uint32_t, void *); nfs_gpu_rt((void *)(uintptr_t)a[0], a[1], (void *)(uintptr_t)a[2]); }   /* SetRenderTarget (gpu_time.c) */
    { extern void nfs_gpu_call(const char *, const uint32_t *, uint32_t); nfs_gpu_call(k_dev[i], a, ret); }
    switch (i) {   /* the repeated-state filter: when the device's state may have changed behind it */
    case D_RESET: case D_PRESENT: filter_invalidate(); break;
    case 26: case 27: /* CreateVertexBuffer / CreateIndexBuffer(this, length, usage, fvf|format, pool, out, shared) */
        if (ret == 0) buffer_direct(i == 27, *(uint32_t *)(uintptr_t)a[5]); break;
    case 59 /* CreateStateBlock(this, type, out) */: if (ret == 0) note_stateblock(*(uint32_t *)(uintptr_t)a[2]); break;
    case 60 /* BeginStateBlock */: if (ret == 0) g_frec = 1; filter_invalidate(); break;
    case 61 /* EndStateBlock(this, out) */: g_frec = 0; filter_invalidate(); if (ret == 0) note_stateblock(*(uint32_t *)(uintptr_t)a[1]); break;
    }
    if (g_mode) switch (i) {
    case D_SETRS: vs_add(&s_rs, a[1]); break;
    case D_SETTSS: vs_add(&s_tss, a[2]); break;
    case D_SETSS: vs_add(&s_ss, a[2]); break;
    case D_CREATETEX: vs_add(&s_texfmt, a[5]);
        if (a[1] * a[2] > s_tex_max_w * s_tex_max_h) { s_tex_max_w = a[1]; s_tex_max_h = a[2]; } break;
    case D_CREATECUBE: vs_add(&s_cubefmt, a[4]); break;
    case D_CREATERT: vs_add(&s_rtfmt, a[3]); break;
    case D_CREATEDS: vs_add(&s_dsfmt, a[3]); break;
    case D_CREATEVB: vs_add(&s_vbusage, a[2]); break;
    case D_CREATEIB: vs_add(&s_ibfmt, a[3]); break;
    case D_SETFVF: vs_add(&s_fvf, a[1]); break;
    case D_DRAWP: case D_DRAWIP: case D_DRAWPUP: case D_DRAWIPUP: vs_add(&s_prim, a[1]); break;
    case D_CREATEVS: s_vs_created++; break;
    case D_CREATEPS: s_ps_created++; break;
    case D_CREATEDECL: s_decl_created++; break;
    }
    /* Shader constants that are NaN/Inf: a CPU-side math error shows up here
     * first (a car lit by NaN renders black). First 32 occurrences. */
    if (g_mode && (i == 94 /* SetVertexShaderConstantF */ || i == 109 /* SetPixelShaderConstantF */)) {
        static uint32_t s_bad;
        const uint32_t *v = (const uint32_t *)(uintptr_t)a[2];
        for (uint32_t k = 0; v && k < a[3] * 4 && s_bad < 32; k++)
            if ((v[k] & 0x7F800000u) == 0x7F800000u) {
                s_bad++;
                NFS_LOG(D3D9, "%s: c%u.%c = %08X (NaN/Inf) frame %u", k_dev[i], a[1] + k / 4, "xyzw"[k % 4], v[k], g_frames);
                break;
            }
    }
    if (g_mode == 2) NFS_LOG(D3D9, "%s(%08X %08X %08X %08X) -> %08X", k_dev[i], a[1], a[2], a[3], a[4], ret);
    if (i == D_PRESENT) {
        g_frames++;
        if (g_frames == 1 || g_frames % 60 == 0) {
            uint64_t draws = g_frame_count[D_DRAWP] + g_frame_count[D_DRAWIP] +
                             g_frame_count[D_DRAWPUP] + g_frame_count[D_DRAWIPUP], calls = 0;
            for (int k = 0; k < NDEV; k++) calls += g_frame_count[k];
            NFS_LOG(D3D9, "frame %u: Present -> %08X; last frame %llu calls (%llu repeated, not sent), %llu draws, %llu SetTexture, %llu SetRenderState",
                    g_frames, ret, calls, g_frame_filtered, draws, g_frame_count[D_SETTEX], g_frame_count[D_SETRS]);
            if (g_mode) nfs_d3d9_write_report();
        }
        memset(g_frame_count, 0, sizeof g_frame_count); g_frame_filtered = 0;
    }
}

/* ---- windowed mode ----
 *
 * NFSU2 only creates fullscreen devices. With g_nfs_windowed set, the
 * presentation parameters of IDirect3D9::CreateDevice and
 * IDirect3DDevice9::Reset are rewritten before the real call (Windowed = 1,
 * no fullscreen refresh rate, back-buffer format from the desktop), and the
 * game's borderless window becomes a normal window whose client area is the
 * back buffer, centred on the desktop. The game itself is not told. */
int g_nfs_windowed = 1;

/* A host-side subclass of the game's window, before the guest WndProc:
 * - our menu first (src/ui/menu.cpp): F1 opens it, and while it is open every
 *   message is the menu's (the frozen game sees none);
 * - the game keeps running while its window is not active (the game template's
 *   rule 12; the menu's Advanced > Keep running in the background, on by
 *   default, NFSU2_BACKGROUND=0/1 for a run; always while streaming to the TV,
 *   where the player works in another app on the PC monitor meanwhile). The
 *   game pauses on WM_ACTIVATEAPP(FALSE): that is turned into TRUE;
 * - no pointer over the game's picture (rule 10; Advanced > Hide the mouse
 *   pointer, LARECOMP_HIDE_CURSOR=0 for a run): Windows asks the window under
 *   the pointer (WM_SETCURSOR), so it shows again everywhere else, and while
 *   the menu is open. */
static WNDPROC g_game_wndproc;
static int keep_running(void) { return nfs_stream_wanted() || nfs_setting(SET_KEEP_RUNNING); }
static LRESULT CALLBACK bg_wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    extern int nfs_menu_wndproc(HWND, UINT, WPARAM, LPARAM, LRESULT *);
    LRESULT r;
    if (nfs_menu_wndproc(h, m, w, l, &r)) return r;
    if (keep_running()) {
        if (m == WM_ACTIVATEAPP && !w) w = TRUE;
        if (m == WM_ACTIVATE && LOWORD(w) == WA_INACTIVE) w = WA_ACTIVE;
    }
    if (m == WM_SETCURSOR && nfs_setting(SET_HIDE_POINTER) && LOWORD(l) == HTCLIENT) { SetCursor(NULL); return TRUE; }
    return CallWindowProcA(g_game_wndproc, h, m, w, l);
}
static void maybe_background(HWND hwnd) {
    if (g_game_wndproc || !hwnd) return;
    g_game_wndproc = (WNDPROC)SetWindowLongPtrA(hwnd, GWLP_WNDPROC, (LONG_PTR)bg_wndproc);
    NFS_LOG(D3D9, "window %p: our subclass (menu; keeps running when inactive: %s; pointer hidden over it: %s)",
            hwnd, keep_running() ? "yes" : "no", nfs_setting(SET_HIDE_POINTER) ? "yes" : "no");
}

/* While streaming, the window is borderless over the main display (the one
 * Sunshine captures: MyScreen's Stream layout makes the virtual display the
 * main one). The back buffer keeps the game's resolution; Direct3D stretches
 * it to the window, so a game resolution with the display's aspect ratio
 * (16:9 for a TV) fills the picture without distortion. */
static void make_stream_window(HWND hwnd, uint32_t *pp) {
    int x, y, w, h;
    nfs_stream_set_window(hwnd);
    nfs_stream_main_display(&x, &y, &w, &h);
    SetWindowLongA(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
    SetWindowLongA(hwnd, GWL_EXSTYLE, 0);
    SetWindowPos(hwnd, HWND_TOP, x, y, w, h, SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOSENDCHANGING);
    NFS_LOG(D3D9, "streaming: %ux%u back buffer, borderless window %dx%d at %d,%d (main display)",
            pp[0], pp[1], w, h, x, y);
}

/* Anti-aliasing. The game asks for D3DMULTISAMPLE_NONMASKABLE with quality = its FSAA level (1 or 2), for the back
 * buffer and its own multisampled targets; what a quality level means is the driver's (on AMD: more samples each
 * level). NFSU2_MSAA=<2|4|8>: every such request becomes that many samples, quality 0 (0: anti-aliasing off). The
 * rewrite is the same for the device and the targets, so their sample counts still match. Unset: unchanged. */
static int msaa_samples(void) {
    static int v = -2;
    if (v == -2) { const char *e = getenv("NFSU2_MSAA"); v = e && *e ? atoi(e) : -1; }
    return v;
}
/* Default (2026-12-22): no multisampling at all; FXAA on the finished frame instead (post_fx.cpp), when the game asked
 * for anti-aliasing. NFSU2_AA=msaa: the game's request as it was (and NFSU2_MSAA applies). */
extern int g_nfs_fxaa;
int nfs_post_aa_mode(void);
static void msaa_rewrite(uint32_t *type, uint32_t *quality, const char *what) {
    int s = msaa_samples(), bb = !strcmp(what, "back buffer");
    if (s < 0 && nfs_post_aa_mode()) {
        if (bb) g_nfs_fxaa = *type != 0;
        if (!*type) return;
        static int n2;
        if (n2++ < 8) NFS_LOG(D3D9, "anti-aliasing: %s %u/%u -> none, FXAA instead (NFSU2_AA=msaa: the game's)", what, *type, *quality);
        *type = 0; *quality = 0;
        return;
    }
    if (bb) g_nfs_fxaa = 0;
    if (s < 0 || !*type) return;
    uint32_t t0 = *type, q0 = *quality;
    *type = s >= 2 && s <= 16 ? (uint32_t)s : 0;
    *quality = 0;
    static int n;
    if (n++ < 8) NFS_LOG(D3D9, "anti-aliasing: %s %u/%u -> %u samples (NFSU2_MSAA)", what, t0, q0, *type);
}

static void make_windowed(uint32_t *pp, uint32_t hwnd_hint) {
    pp[8] = 1;            /* Windowed */
    pp[12] = 0;           /* FullScreen_RefreshRateInHz */
    pp[2] = 0;            /* BackBufferFormat: D3DFMT_UNKNOWN = desktop format */
    HWND hwnd = (HWND)(uintptr_t)(pp[7] ? pp[7] : hwnd_hint);
    if (!hwnd) return;
    maybe_background(hwnd);
    if (nfs_stream_wanted()) { make_stream_window(hwnd, pp); return; }
    RECT r = { 0, 0, (LONG)(pp[0] ? pp[0] : 640), (LONG)(pp[1] ? pp[1] : 480) };
    DWORD style = WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
    {   /* a back buffer larger than the screen (4K on a 1080p handheld): the window fits the work area, same
         * aspect, and Direct3D scales the picture down to it */
        RECT wa, fr = { 0, 0, 0, 0 };
        SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0);
        AdjustWindowRect(&fr, style, FALSE);
        LONG mw = (wa.right - wa.left) - (fr.right - fr.left), mh = (wa.bottom - wa.top) - (fr.bottom - fr.top);
        /* (NFSU2_WINDOW_FILL=1: larger too, up to the work area: the upscaler (post_fx.cpp) fills it) */
        const char *fill = getenv("NFSU2_WINDOW_FILL");
        if (mw > 0 && mh > 0 && (r.right > mw || r.bottom > mh || (fill && *fill == '1'))) {
            double s = (double)mw / r.right < (double)mh / r.bottom ? (double)mw / r.right : (double)mh / r.bottom;
            r.right = (LONG)(r.right * s), r.bottom = (LONG)(r.bottom * s);
        }
    }
    AdjustWindowRect(&r, style, FALSE);
    int w = r.right - r.left, h = r.bottom - r.top;
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2, y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;
    SetWindowLongA(hwnd, GWL_STYLE, style | WS_VISIBLE);
    SetWindowLongA(hwnd, GWL_EXSTYLE, 0);
    SetWindowPos(hwnd, HWND_NOTOPMOST, x < 0 ? 0 : x, y < 0 ? 0 : y, w, h,
                 SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOSENDCHANGING);
    NFS_LOG(D3D9, "windowed: %ux%u back buffer, window %dx%d at %d,%d", pp[0], pp[1], w, h, x, y);
}

/* ---- vtable hooks (work for lifted AND native guest code) ----
 * The windowed-mode rewrite has to happen whoever calls CreateDevice/Reset:
 * lifted code goes through the native32 bridge, but original x86 code run
 * natively (NFSU2_NATIVE=1, the oracle) calls d3d9.dll directly. Patching the
 * slots of the (process-local) vtables catches both. */
typedef HRESULT (__stdcall *create_device_t)(void *, UINT, UINT, HWND, DWORD, void *, void **);
typedef HRESULT (__stdcall *reset_t)(void *, void *);
static create_device_t g_orig_create;
static reset_t g_orig_reset;
static void patch_slot(uint32_t *slot, void *fn, void **orig) {
    DWORD old;
    if (*slot == (uint32_t)(uintptr_t)fn) return;
    VirtualProtect(slot, 4, PAGE_EXECUTE_READWRITE, &old);
    *orig = (void *)(uintptr_t)*slot;
    *slot = (uint32_t)(uintptr_t)fn;
    VirtualProtect(slot, 4, old, &old);
}
static HRESULT __stdcall hk_reset(void *dev, void *pp) {
    extern void nfs_overlay_reset(int before);
    if (pp) nfs_widescreen_set_resolution(((uint32_t *)pp)[0], ((uint32_t *)pp)[1]);
    if (g_nfs_windowed && pp) make_windowed((uint32_t *)pp, 0);
    if (pp) msaa_rewrite(&((uint32_t *)pp)[4], &((uint32_t *)pp)[5], "back buffer");
    nfs_overlay_reset(1);
    { extern void nfs_gpu_reset(void); nfs_gpu_reset(); }
    { extern void nfs_post_reset(void); nfs_post_reset(); }
    HRESULT hr = g_orig_reset(dev, pp);
    if (hr == 0) nfs_overlay_reset(0);
    if (pp) NFS_LOG(D3D9, "Reset to %ux%u (windowed %u) -> %08X", ((uint32_t *)pp)[0], ((uint32_t *)pp)[1], ((uint32_t *)pp)[8], (unsigned)hr);
    return hr;
}
/* Present: the overlay (frame rate, our menu: src/ui/menu.cpp) draws into the frame first */
typedef HRESULT (__stdcall *present_t)(void *, const RECT *, const RECT *, HWND, const void *);
static present_t g_orig_present;
/* the real Present, through the upscaler (post_fx.cpp: when the window is larger than the back buffer) */
static HRESULT __stdcall post_present(void *dev, const RECT *src, const RECT *dst, HWND w, const void *rgn) {
    extern HRESULT nfs_post_present(void *, present_t, const RECT *, const RECT *, HWND, const void *);
    return nfs_post_present(dev, g_orig_present, src, dst, w, rgn);
}
static HRESULT __stdcall hk_present(void *dev, const RECT *src, const RECT *dst, HWND w, const void *rgn) {
    extern HRESULT nfs_overlay_present(void *, present_t, const RECT *, const RECT *, HWND, const void *);
    { extern void nfs_gpu_present(void *); nfs_gpu_present(dev); }   /* (NFSU2_GPU_TIME=1, gpu_time.c) */
    /* (test: NFSU2_TEST_RESET=<frame>[:<resolution 0-5>]: at that frame, as if a video option had been changed in
     * the game's options: its "apply the video settings" flag (0x8709D1, read by 0x5D2850, which resets the device),
     * with the racing resolution index (0x870D1C: 0-5 the game's 640x480 ... 1600x1200, 6 and up the wide sizes, logged as
     * 'resolutions: N offered' (resolutions.c))) */
    {   static int at = -1, res = -1; static unsigned frames;
        if (at < 0) { const char *e = getenv("NFSU2_TEST_RESET"); at = e && *e ? atoi(e) : 0;
                      const char *c = e ? strchr(e, ':') : NULL; if (c) res = atoi(c + 1); }
        if (at && ++frames == (unsigned)at) {
            if (res >= 0 && res < 40) *(volatile uint32_t *)(uintptr_t)0x870D1Cu = (uint32_t)res;
            *(volatile uint8_t *)(uintptr_t)0x8709D1u = 1;
            NFS_LOG(D3D9, "(test) frame %u: video settings changed (resolution index %u)", frames, *(volatile uint32_t *)(uintptr_t)0x870D1Cu);
        }
    }
    { extern void nfs_post_aa(void *); nfs_post_aa(dev); }   /* FXAA, before the overlay draws (post_fx.cpp) */
    return nfs_overlay_present(dev, post_present, src, dst, w, rgn);
}
/* Direct3D 9 puts another function in the device's Present slot after the first frame: the hook goes back in
 * (checked at each EndScene) and calls that one from then on. */
static void overlay_keep_hooked(uint32_t dev) {
    static int off = -1;
    if (off < 0) { const char *e = getenv("NFSU2_PRESENT_HOOK"); off = e && *e == '0'; }
    if (!dev) return;
    /* Reset too (2026-12-22): Direct3D replaced it with its own after the first frames, so the game's Reset after a
     * video option change (a detail level, the resolution) reached d3d9 unrewritten: fullscreen, from a windowed
     * device. It failed, the device stayed "needs a reset" and the game crashed on the next frame (sub_005BA610). */
    uint32_t *rs = &(*(uint32_t **)(uintptr_t)dev)[D_RESET];
    static int rh = -1;   /* (NFSU2_RESET_REHOOK=0: not hooked again; the crash comes back) */
    if (rh < 0) { const char *e = getenv("NFSU2_RESET_REHOOK"); rh = !(e && *e == '0'); }
    if (rh && g_orig_reset && *rs != (uint32_t)(uintptr_t)hk_reset) {
        static int nr;
        if (nr++ < 4) NFS_LOG(D3D9, "Reset slot changed to %08X: hooked again", *rs);
        patch_slot(rs, (void *)hk_reset, (void **)&g_orig_reset);
    }
    if (off || !g_orig_present) return;
    uint32_t *slot = &(*(uint32_t **)(uintptr_t)dev)[D_PRESENT];
    if (*slot == (uint32_t)(uintptr_t)hk_present) return;
    static int n;
    if (n++ < 4) NFS_LOG(D3D9, "Present slot changed to %08X: hooked again", *slot);
    patch_slot(slot, (void *)hk_present, (void **)&g_orig_present);
}
static HRESULT __stdcall hk_create(void *d3d, UINT ad, UINT type, HWND focus, DWORD flags, void *pp, void **out) {
    if (pp) nfs_widescreen_set_resolution(((uint32_t *)pp)[0], ((uint32_t *)pp)[1]);
    if (g_nfs_windowed && pp) make_windowed((uint32_t *)pp, (uint32_t)(uintptr_t)focus);
    if (pp) msaa_rewrite(&((uint32_t *)pp)[4], &((uint32_t *)pp)[5], "back buffer");
    HRESULT hr = g_orig_create(d3d, ad, type, focus, flags, pp, out);
    if (hr == 0 && out && *out)
    {
        patch_slot(&(*(uint32_t **)*out)[D_RESET], (void *)hk_reset, (void **)&g_orig_reset);
        if (!getenv("NFSU2_PRESENT_HOOK") || *getenv("NFSU2_PRESENT_HOOK") != '0')
            patch_slot(&(*(uint32_t **)*out)[D_PRESENT], (void *)hk_present, (void **)&g_orig_present);
    }
    return hr;
}
/* The game's resolution choices (2026-12-22). The options offer only those of its six (640x480 ... 1600x1200, 4:3 and
 * 5:4) that the adapter lists exactly (0x5BE5CE: GetAdapterModeCount / EnumAdapterModes, X8R8G8B8), and lower the
 * setting to the nearest listed one (0x5BE840). A TV's virtual display lists 800x600 alone of them, so the setting was
 * stuck there. Windowed, the back buffer is any size Direct3D scales to the window: the missing ones are appended to
 * the adapter's list. NFSU2_ALL_MODES=0: the adapter's own list. */
typedef UINT (__stdcall *mode_count_t)(void *, UINT, UINT);
typedef HRESULT (__stdcall *enum_modes_t)(void *, UINT, UINT, UINT, uint32_t *);
static mode_count_t g_orig_mode_count;
static enum_modes_t g_orig_enum_modes;
static const uint32_t k_game_modes[6][2] = { {640, 480}, {800, 600}, {1024, 768}, {1280, 960}, {1280, 1024}, {1600, 1200} };
static int all_modes_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("NFSU2_ALL_MODES"); on = !(e && *e == '0'); } return on && g_nfs_windowed; }
/* the game's modes the adapter does not list, for this format: a bit each */
static unsigned missing_modes(void *d3d, UINT ad, UINT fmt, UINT *real) {
    unsigned miss = 0x3F; uint32_t m[4];
    *real = g_orig_mode_count(d3d, ad, fmt);
    for (UINT i = 0; i < *real && miss; i++)
        if (g_orig_enum_modes(d3d, ad, fmt, i, m) == 0)
            for (int k = 0; k < 6; k++) if (m[0] == k_game_modes[k][0] && m[1] == k_game_modes[k][1]) miss &= ~(1u << k);
    return miss;
}
static UINT __stdcall hk_mode_count(void *d3d, UINT ad, UINT fmt) {
    UINT real; unsigned miss;
    if (!all_modes_on()) return g_orig_mode_count(d3d, ad, fmt);
    miss = missing_modes(d3d, ad, fmt, &real);
    UINT n = real; for (int k = 0; k < 6; k++) n += (miss >> k) & 1;
    static int logged;
    if (miss && !logged++) NFS_LOG(D3D9, "display modes: adapter %u lists %u; the game's resolutions it lacks are offered too (mask 0x%02X; windowed: scaled to the window; NFSU2_ALL_MODES=0: off)", ad, real, miss);
    return n;
}
static HRESULT __stdcall hk_enum_modes(void *d3d, UINT ad, UINT fmt, UINT i, uint32_t *mode) {
    UINT real; unsigned miss;
    if (!all_modes_on()) return g_orig_enum_modes(d3d, ad, fmt, i, mode);
    miss = missing_modes(d3d, ad, fmt, &real);
    if (i < real) return g_orig_enum_modes(d3d, ad, fmt, i, mode);
    for (int k = 0, j = (int)real; k < 6; k++) if ((miss >> k) & 1) {
        if ((UINT)j++ != i) continue;
        if (!mode) return (HRESULT)0x8876086Cu;   /* D3DERR_INVALIDCALL */
        mode[0] = k_game_modes[k][0]; mode[1] = k_game_modes[k][1]; mode[2] = 60; mode[3] = fmt;
        return 0;
    }
    return (HRESULT)0x8876086Cu;   /* D3DERR_INVALIDCALL */
}

/* Called by the Direct3DCreate9 shim with the new IDirect3D9. */
void nfs_d3d9_hook_object(uint32_t d3d9) {
    uint32_t *vt = *(uint32_t **)(uintptr_t)d3d9;
    patch_slot(&vt[16], (void *)hk_create, (void **)&g_orig_create);
    patch_slot(&vt[6], (void *)hk_mode_count, (void **)&g_orig_mode_count);
    patch_slot(&vt[7], (void *)hk_enum_modes, (void **)&g_orig_enum_modes);
    for (int i = 0; i < 17; i++) { g_d3d_vt[i] = vt[i]; native32_add_name(vt[i], "IDirect3D9", k_d3d9[i]); }
    NFS_LOG(D3D9, "IDirect3D9 %08X: CreateDevice hooked (windowed=%d)", d3d9, g_nfs_windowed);
}

static void pre(uint32_t fn, uint32_t *a) {
    (void)a;   /* (windowed mode lives in the vtable hooks) */
    if (g_dev_vt[0] && (fn == g_dev_vt[D_CREATERT] || fn == g_dev_vt[D_CREATEDS]))   /* (this, w, h, fmt, type, quality, ...) */
        msaa_rewrite(&a[4], &a[5], fn == g_dev_vt[D_CREATERT] ? "render target" : "depth surface");
    if (g_nfs_perf) nfs_perf_pre(fn, a);
}

void nfs_d3d9_trace_init(void) {
    const char *m = getenv("D3D_TRACE");
    if (m) g_mode = !strcmp(m, "full") ? 2 : (!strcmp(m, "0") || !strcmp(m, "off")) ? 0 : 1;   /* (default 0: counts only) */
    native32_post_hook = post;
    native32_pre_hook = pre;
    nfs_perf_init();
    {   const char *k = getenv("NFSU2_KEEP");
        native32_keep_on = !(k && *k == '0');
        HMODULE k32 = GetModuleHandleA("kernel32.dll"), mm = LoadLibraryA("winmm.dll");
        static const char *const clocks[] = { "QueryPerformanceCounter", "QueryPerformanceFrequency", "GetTickCount" };
        for (int i = 0; native32_keep_on && i < 3; i++) native32_set_keep((uint32_t)(uintptr_t)GetProcAddress(k32, clocks[i]), NATIVE32_KEEP_FREE);
        if (native32_keep_on && mm) native32_set_keep((uint32_t)(uintptr_t)GetProcAddress(mm, "timeGetTime"), NATIVE32_KEEP_FREE);
        /* NFSU2_KEEP_CHEAP=1: calls that never wait on another guest thread keep the machine even when a thread waits
         * for it. The sound thread took the machine ~90 times a frame, once per native call, and each time the render
         * thread handed it over and waited ~13 us to get it back. */
        const char *kc = getenv("NFSU2_KEEP_CHEAP");
        g_keep_cheap = native32_keep_on && kc && *kc == '1';
        if (g_keep_cheap) {
            static const char *const cheap[] = { "QueryPerformanceCounter", "QueryPerformanceFrequency", "GetTickCount",
                                                 "ReleaseMutex", "SetEvent", "ResetEvent", "LeaveCriticalSection" };
            for (int i = 0; i < 7; i++) native32_set_keep((uint32_t)(uintptr_t)GetProcAddress(k32, cheap[i]), NATIVE32_KEEP_ALWAYS);
            if (mm) native32_set_keep((uint32_t)(uintptr_t)GetProcAddress(mm, "timeGetTime"), NATIVE32_KEEP_ALWAYS);
            NFS_LOG(D3D9, "kept always: clocks, ReleaseMutex/SetEvent/ResetEvent/LeaveCriticalSection, DirectSound (NFSU2_KEEP_CHEAP=1)");
        }
        const char *sl = getenv("NFSU2_KEEP_SLICE_US");
        native32_set_keep_slice_us(sl ? (unsigned)atoi(sl) : 0);
        NFS_LOG(D3D9, "kept calls (the machine held across Direct3D state calls and clocks): %s", native32_keep_on ? "on" : "off (NFSU2_KEEP=0)");
    }
    NFS_LOG(D3D9, "display: %s", g_nfs_windowed ? "windowed (use --fullscreen for fullscreen)" : "fullscreen");
    if (!g_mode) return;
    native32_post_hook = post;
    NFS_LOG(D3D9, "D3D9 trace: %s", g_mode == 2 ? "full" : "summary");
}

uint32_t nfs_d3d9_frames(void) { return g_frames; }
