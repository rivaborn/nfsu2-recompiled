/*
 * post_fx.cpp - the frame's post-processing, done by us at Present (2026-12-22, the 4K work).
 *
 * 1. FXAA instead of the game's multisampling. The game asks for D3DMULTISAMPLE_NONMASKABLE at quality = its FSAA
 *    level; on this machine level 2 is about 8 samples a pixel, and at 3840x2160 it doubled the GPU's frame (37 ms
 *    against 18). d3d9_trace.c's msaa_rewrite() now creates the back buffer and the game's targets without samples
 *    when the game asks for anti-aliasing, and sets g_nfs_fxaa; here one full-screen pass (FXAA 3.11's algorithm,
 *    quality preset 12) smooths the finished frame, before the overlay draws (the menu's text stays sharp).
 *    NFSU2_AA=msaa: the game's multisampling as before (NFSU2_MSAA=<n> then picks the sample count).
 *
 * 2. Upscaling. When the window (the stream's borderless window on the TV, or NFSU2_WINDOW_FILL=1) is larger than the
 *    game's back buffer, the frame is not stretched by Present's bilinear copy: it is scaled by FSR 1's two passes
 *    (AMD FidelityFX Super Resolution 1.0, MIT licence: EASU, edge-adaptive spatial upsampling, then RCAS, contrast
 *    adaptive sharpening) into a second swap chain the size of the window, which is presented instead. The game keeps
 *    drawing at the resolution chosen in its options. NFSU2_UPSCALE=bilinear: one bilinear pass (for comparison);
 *    NFSU2_UPSCALE=0: Present's own stretch, as before. NFSU2_SHARPNESS=<stops> (default 0.25; 0 is the sharpest).
 *
 * All of the device's state is saved before and restored after (a D3DSBT_ALL state block, plus the render target,
 * the depth surface and the viewport, which it does not hold): the game, and d3d9_trace.c's redundant-state filter,
 * find the device as they left it. The shaders are compiled at start-up by d3dcompiler_47.dll (part of Windows).
 * Anything that fails logs once and turns that stage off; the frame is then presented as before.
 */
#include <windows.h>
#include <d3d9.h>
#include <d3dcompiler.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern "C" {
#include "nfs_log.h"
int g_nfs_fxaa;   /* the game asked for anti-aliasing and FXAA replaces it (d3d9_trace.c) */
void nfs_gpu_post_mark(int id);   /* (NFSU2_GPU_TIME=1: our passes timed as #901 ...) */
}

typedef HRESULT(__stdcall *present_fn)(void *, const RECT *, const RECT *, HWND, const void *);

/* ---------------------------------------------------------------- shaders */
static const char k_vs[] =
    "struct VO { float4 p : POSITION; };\n"
    "VO main(float4 p : POSITION) { VO o; o.p = p; return o; }\n";

/* c0: xy = 1/source size, zw = source size. Input s0 (linear, clamp). */
static const char k_fxaa[] =
    "sampler2D s0 : register(s0);\n"
    "float4 c0 : register(c0);\n"
    "float L(float2 uv) { return dot(tex2Dlod(s0, float4(uv, 0, 0)).rgb, float3(0.299, 0.587, 0.114)); }\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "  float2 rcp = c0.xy, pos = (vpos + 0.5) * rcp;\n"
    "  float4 rgbM = tex2Dlod(s0, float4(pos, 0, 0));\n"
    "  float M = dot(rgbM.rgb, float3(0.299, 0.587, 0.114));\n"
    "  float S = L(pos + float2(0, rcp.y)), E = L(pos + float2(rcp.x, 0));\n"
    "  float N = L(pos - float2(0, rcp.y)), W = L(pos - float2(rcp.x, 0));\n"
    "  float rMax = max(max(N, W), max(E, max(S, M))), rMin = min(min(N, W), min(E, min(S, M)));\n"
    "  float range = rMax - rMin;\n"
    "  if (range < max(0.0312, rMax * 0.166)) return float4(rgbM.rgb, 1);\n"
    "  float NW = L(pos + float2(-rcp.x, -rcp.y)), SE = L(pos + float2(rcp.x, rcp.y));\n"
    "  float NE = L(pos + float2(rcp.x, -rcp.y)), SW = L(pos + float2(-rcp.x, rcp.y));\n"
    "  float NS = N + S, WE = W + E;\n"
    "  float eH1 = -2 * M + NS, eV1 = -2 * M + WE;\n"
    "  float NESE = NE + SE, NWNE = NW + NE;\n"
    "  float eH2 = -2 * E + NESE, eV2 = -2 * N + NWNE;\n"
    "  float NWSW = NW + SW, SWSE = SW + SE;\n"
    "  float eH4 = abs(eH1) * 2 + abs(eH2), eV4 = abs(eV1) * 2 + abs(eV2);\n"
    "  float eH3 = -2 * W + NWSW, eV3 = -2 * S + SWSE;\n"
    "  float eH = abs(eH3) + eH4, eV = abs(eV3) + eV4;\n"
    "  bool horz = eH >= eV;\n"
    "  float lengthSign = horz ? rcp.y : rcp.x;\n"
    "  float subA = (NS + WE) * 2 + (NWSW + NESE);\n"
    "  if (!horz) { N = W; S = E; }\n"
    "  float subB = subA * (1.0 / 12.0) - M;\n"
    "  float gN = N - M, gS = S - M, lNN = N + M, lSS = S + M;\n"
    "  bool pairN = abs(gN) >= abs(gS);\n"
    "  float grad = max(abs(gN), abs(gS));\n"
    "  if (pairN) lengthSign = -lengthSign;\n"
    "  float subC = saturate(abs(subB) / range);\n"
    "  float2 posB = pos, off = horz ? float2(rcp.x, 0) : float2(0, rcp.y);\n"
    "  if (!horz) posB.x += lengthSign * 0.5; else posB.y += lengthSign * 0.5;\n"
    "  float2 posN = posB - off, posP = posB + off;\n"
    "  float subD = -2 * subC + 3, subE = subC * subC;\n"
    "  float eN = L(posN), eP = L(posP);\n"
    "  if (!pairN) lNN = lSS;\n"
    "  float gScaled = grad * 0.25, lMM = M - lNN * 0.5, subF = subD * subE;\n"
    "  bool mLTZ = lMM < 0;\n"
    "  eN -= lNN * 0.5; eP -= lNN * 0.5;\n"
    "  bool dN = abs(eN) >= gScaled, dP = abs(eP) >= gScaled;\n"
    "  if (!dN) posN -= off * 1.5; if (!dP) posP += off * 1.5;\n"
    "  const float st[10] = { 2, 2, 2, 2, 4, 4, 4, 8, 8, 12 };\n"
    "  [unroll] for (int i = 0; i < 10; i++) if (!(dN && dP)) {\n"
    "    if (!dN) eN = L(posN) - lNN * 0.5;\n"
    "    if (!dP) eP = L(posP) - lNN * 0.5;\n"
    "    dN = abs(eN) >= gScaled; dP = abs(eP) >= gScaled;\n"
    "    if (!dN) posN -= off * st[i]; if (!dP) posP += off * st[i];\n"
    "  }\n"
    "  float dstN = horz ? pos.x - posN.x : pos.y - posN.y;\n"
    "  float dstP = horz ? posP.x - pos.x : posP.y - pos.y;\n"
    "  bool goodN = (eN < 0) != mLTZ, goodP = (eP < 0) != mLTZ;\n"
    "  float span = dstP + dstN, dst = min(dstN, dstP);\n"
    "  bool good = dstN < dstP ? goodN : goodP;\n"
    "  float subG = subF * subF, pixOff = -dst / span + 0.5, subH = subG * 0.75;\n"
    "  float o = max(good ? pixOff : 0, subH);\n"
    "  if (!horz) pos.x += o * lengthSign; else pos.y += o * lengthSign;\n"
    "  return float4(tex2Dlod(s0, float4(pos, 0, 0)).rgb, 1);\n"
    "}\n";

/* FSR 1 EASU. c0: xy = source size / output size (the scale), zw = viewport origin; c1: xy = 1/source size, z = the
 * flat-area threshold. Where the four nearest source pixels differ by less than it in luma (0..2 scale), EASU's result
 * is within that of their bilinear blend (it is clamped to their range): the blend is returned and the 12-tap filter
 * runs only on edges and detail (most of a frame is flat). NFSU2_EASU_FLAT=0: the full filter everywhere. */
static const char k_easu[] =
    "sampler2D s0 : register(s0);\n"
    "float4 c0 : register(c0);\n"
    "float4 c1 : register(c1);\n"
    "float3 T(float2 fp, float2 o) { return tex2Dlod(s0, float4((fp + o + 0.5) * c1.xy, 0, 0)).rgb; }\n"
    "float Lu(float3 c) { return c.b * 0.5 + (c.r * 0.5 + c.g); }\n"
    "void Set(inout float2 dir, inout float len, float w, float lA, float lB, float lC, float lD, float lE) {\n"
    "  float dc = lD - lC, cb = lC - lB;\n"
    "  float lenX = max(abs(dc), abs(cb)); lenX = 1.0 / max(lenX, 1e-5);\n"
    "  float dirX = lD - lB; dir.x += dirX * w;\n"
    "  lenX = saturate(abs(dirX) * lenX); lenX *= lenX; len += lenX * w;\n"
    "  float ec = lE - lC, ca = lC - lA;\n"
    "  float lenY = max(abs(ec), abs(ca)); lenY = 1.0 / max(lenY, 1e-5);\n"
    "  float dirY = lE - lA; dir.y += dirY * w;\n"
    "  lenY = saturate(abs(dirY) * lenY); lenY *= lenY; len += lenY * w;\n"
    "}\n"
    "void Tap(inout float3 aC, inout float aW, float2 off, float2 dir, float2 len2, float lob, float clp, float3 c) {\n"
    "  float2 v = float2(off.x * dir.x + off.y * dir.y, off.x * -dir.y + off.y * dir.x) * len2;\n"
    "  float d2 = min(dot(v, v), clp);\n"
    "  float wB = 2.0 / 5.0 * d2 - 1, wA = lob * d2 - 1;\n"
    "  wB *= wB; wA *= wA;\n"
    "  wB = 25.0 / 16.0 * wB - (25.0 / 16.0 - 1.0);\n"
    "  float w = wB * wA; aC += c * w; aW += w;\n"
    "}\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "  float2 pp = (vpos - c0.zw + 0.5) * c0.xy - 0.5;\n"
    "  float2 fp = floor(pp); pp -= fp;\n"
    "  float3 f = T(fp, float2(0, 0)), g = T(fp, float2(1, 0)), j = T(fp, float2(0, 1)), k = T(fp, float2(1, 1));\n"
    "  float4 q = float4(Lu(f), Lu(g), Lu(j), Lu(k));\n"
    "  if (max(max(q.x, q.y), max(q.z, q.w)) - min(min(q.x, q.y), min(q.z, q.w)) < c1.z)\n"
    "    return float4(lerp(lerp(f, g, pp.x), lerp(j, k, pp.x), pp.y), 1);\n"
    "  float3 b = T(fp, float2(0, -1)), c = T(fp, float2(1, -1));\n"
    "  float3 e = T(fp, float2(-1, 0)), h = T(fp, float2(2, 0));\n"
    "  float3 i = T(fp, float2(-1, 1)), l = T(fp, float2(2, 1));\n"
    "  float3 n = T(fp, float2(0, 2)), o = T(fp, float2(1, 2));\n"
    "  float bL = Lu(b), cL = Lu(c), eL = Lu(e), fL = q.x, gL = q.y, hL = Lu(h);\n"
    "  float iL = Lu(i), jL = q.z, kL = q.w, lL = Lu(l), nL = Lu(n), oL = Lu(o);\n"
    "  float2 dir = 0; float len = 0;\n"
    "  Set(dir, len, (1 - pp.x) * (1 - pp.y), bL, eL, fL, gL, jL);\n"
    "  Set(dir, len, pp.x * (1 - pp.y), cL, fL, gL, hL, kL);\n"
    "  Set(dir, len, (1 - pp.x) * pp.y, fL, iL, jL, kL, nL);\n"
    "  Set(dir, len, pp.x * pp.y, gL, jL, kL, lL, oL);\n"
    "  float2 dir2 = dir * dir; float dirR = dir2.x + dir2.y;\n"
    "  bool zro = dirR < 1.0 / 32768.0;\n"
    "  dirR = zro ? 1 : rsqrt(dirR); dir.x = zro ? 1 : dir.x; dir *= dirR;\n"
    "  len = len * 0.5; len *= len;\n"
    "  float stretch = dot(dir, dir) / max(abs(dir.x), abs(dir.y));\n"
    "  float2 len2 = float2(1 + (stretch - 1) * len, 1 - 0.5 * len);\n"
    "  float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;\n"
    "  float clp = 1.0 / lob;\n"
    "  float3 aC = 0; float aW = 0;\n"
    "  Tap(aC, aW, float2(0, -1) - pp, dir, len2, lob, clp, b);\n"
    "  Tap(aC, aW, float2(1, -1) - pp, dir, len2, lob, clp, c);\n"
    "  Tap(aC, aW, float2(-1, 1) - pp, dir, len2, lob, clp, i);\n"
    "  Tap(aC, aW, float2(0, 1) - pp, dir, len2, lob, clp, j);\n"
    "  Tap(aC, aW, float2(0, 0) - pp, dir, len2, lob, clp, f);\n"
    "  Tap(aC, aW, float2(-1, 0) - pp, dir, len2, lob, clp, e);\n"
    "  Tap(aC, aW, float2(1, 1) - pp, dir, len2, lob, clp, k);\n"
    "  Tap(aC, aW, float2(2, 1) - pp, dir, len2, lob, clp, l);\n"
    "  Tap(aC, aW, float2(2, 0) - pp, dir, len2, lob, clp, h);\n"
    "  Tap(aC, aW, float2(1, 0) - pp, dir, len2, lob, clp, g);\n"
    "  Tap(aC, aW, float2(1, 2) - pp, dir, len2, lob, clp, o);\n"
    "  Tap(aC, aW, float2(0, 2) - pp, dir, len2, lob, clp, n);\n"
    "  float3 mn = min(min(f, g), min(j, k)), mx = max(max(f, g), max(j, k));\n"
    "  return float4(min(mx, max(mn, aC / aW)), 1);\n"
    "}\n";

/* FSR 1 RCAS. c0: x = sharpness (2^-stops), zw = viewport origin; c1: xy = 1/upscaled size, z = the flat-area
 * threshold (as EASU's: where the five pixels are that close, the sharpened pixel is the centre one, to within it). */
static const char k_rcas[] =
    "sampler2D s0 : register(s0);\n"
    "float4 c0 : register(c0);\n"
    "float4 c1 : register(c1);\n"
    "float3 T(float2 p) { return tex2Dlod(s0, float4((p + 0.5) * c1.xy, 0, 0)).rgb; }\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "  float2 p = vpos - c0.zw;\n"
    "  float3 b = T(p + float2(0, -1)), d = T(p + float2(-1, 0)), e = T(p), f = T(p + float2(1, 0)), h = T(p + float2(0, 1));\n"
    "  float3 lo = min(min(min(b, d), min(f, h)), e), hi = max(max(max(b, d), max(f, h)), e);\n"
    "  if (dot(hi - lo, float3(0.5, 1, 0.5)) < c1.z) return float4(e, 1);\n"
    "  float3 mn4 = min(min(b, d), min(f, h)), mx4 = max(max(b, d), max(f, h));\n"
    "  float3 hitMin = min(mn4, e) / (4.0 * mx4 + 1e-5);\n"
    "  float3 hitMax = (1.0 - max(mx4, e)) / (4.0 * mn4 - 4.0 - 1e-5);\n"
    "  float3 lobeRGB = max(-hitMin, hitMax);\n"
    "  float lobe = max(-(0.25 - 1.0 / 16.0), min(max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b)), 0)) * c0.x;\n"
    "  float bL = b.b * 0.5 + (b.r * 0.5 + b.g), dL = d.b * 0.5 + (d.r * 0.5 + d.g), eL = e.b * 0.5 + (e.r * 0.5 + e.g);\n"
    "  float fL = f.b * 0.5 + (f.r * 0.5 + f.g), hL = h.b * 0.5 + (h.r * 0.5 + h.g);\n"
    "  float nz = 0.25 * (bL + dL + fL + hL) - eL;\n"
    "  nz = saturate(abs(nz) / (max(max(max(bL, dL), max(eL, fL)), hL) - min(min(min(bL, dL), min(eL, fL)), hL) + 1e-5));\n"
    "  lobe *= -0.5 * nz + 1.0;\n"
    "  return float4((lobe * (b + d + h + f) + e) / (4.0 * lobe + 1.0), 1);\n"
    "}\n";

/* plain bilinear scale (NFSU2_UPSCALE=bilinear). c0: xy = 1/output size, zw = viewport origin */
static const char k_bilinear[] =
    "sampler2D s0 : register(s0);\n"
    "float4 c0 : register(c0);\n"
    "float4 main(float2 vpos : VPOS) : COLOR { return float4(tex2Dlod(s0, float4((vpos - c0.zw + 0.5) * c0.xy, 0, 0)).rgb, 1); }\n";

/* ---------------------------------------------------------------- state */
static IDirect3DDevice9 *g_dev;
static IDirect3DVertexShader9 *g_vs;
static IDirect3DVertexDeclaration9 *g_decl;
static IDirect3DPixelShader9 *g_ps_fxaa, *g_ps_easu, *g_ps_rcas, *g_ps_bilinear;
static IDirect3DStateBlock9 *g_sb;
static IDirect3DTexture9 *g_src, *g_up;          /* the frame's copy (back buffer size); the EASU output (window size) */
static UINT g_src_w, g_src_h, g_up_w, g_up_h;
static IDirect3DSwapChain9 *g_sc;                /* the window-sized swap chain the upscaled frame is presented from */
static UINT g_sc_w, g_sc_h;
static int g_failed_shaders, g_failed_up, g_mode_up = -1, g_mode_aa = -1;
static float g_sharp = 0.25f;

/* processor time of our post-processing (logged every 5 s with NFSU2_GPU_TIME=1): what it costs the render thread */
static double g_cpu_ms[4];   /* save, passes, restore, Present */
static unsigned g_cpu_n;
static double qpc_ms(void) {
    static LARGE_INTEGER f; LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}
static void cpu_report(void) {
    static double last;
    static int on = -1;
    if (on < 0) { const char *e = getenv("NFSU2_GPU_TIME"); on = e && *e == '1'; }
    if (!on) return;
    double now = qpc_ms();
    if (!last) last = now;
    if (now - last < 5000 || !g_cpu_n) return;
    last = now;
    NFS_LOG(D3D9, "[post cpu 5 s] %u frames: state save %.3f ms, passes %.3f, state restore %.3f, Present %.3f (a frame)",
            g_cpu_n, g_cpu_ms[0] / g_cpu_n, g_cpu_ms[1] / g_cpu_n, g_cpu_ms[2] / g_cpu_n, g_cpu_ms[3] / g_cpu_n);
    memset(g_cpu_ms, 0, sizeof g_cpu_ms); g_cpu_n = 0;
}

static float easu_flat(void) {   /* the flat-area threshold (NFSU2_EASU_FLAT, default 0.04 on EASU's 0..2 luma) */
    static float v = -1;
    if (v < 0) { const char *e = getenv("NFSU2_EASU_FLAT"); v = e && *e ? (float)atof(e) : 0.04f; }
    return v;
}

static void release(IUnknown **p) { if (*p) { (*p)->Release(); *p = NULL; } }
#define REL(x) release((IUnknown **)&(x))

static int upscale_mode(void) {   /* 0 off, 1 FSR, 2 bilinear, 3 EASU only (no RCAS) */
    if (g_mode_up < 0) {
        const char *e = getenv("NFSU2_UPSCALE");
        g_mode_up = !e || !*e ? 1 : (*e == '0' ? 0 : !_stricmp(e, "bilinear") ? 2 : !_stricmp(e, "easu") ? 3 : 1);
        const char *s = getenv("NFSU2_SHARPNESS");
        if (s && *s) g_sharp = (float)atof(s);
    }
    return g_mode_up;
}

extern "C" int nfs_post_aa_mode(void) {   /* 1: FXAA replaces the game's multisampling (default); 0: NFSU2_AA=msaa */
    if (g_mode_aa < 0) { const char *e = getenv("NFSU2_AA"); g_mode_aa = !(e && !_stricmp(e, "msaa")); }
    return g_mode_aa;
}

static IDirect3DPixelShader9 *compile_ps(const char *name, const char *src) {
    static pD3DCompile compile;
    if (!compile) {
        HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
        if (m) compile = (pD3DCompile)GetProcAddress(m, "D3DCompile");
        if (!compile) { NFS_LOG(D3D9, "post: d3dcompiler_47.dll not found: no FXAA or upscaling"); return NULL; }
    }
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr = compile(src, strlen(src), name, NULL, NULL, "main", "ps_3_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    IDirect3DPixelShader9 *ps = NULL;
    if (SUCCEEDED(hr) && code) g_dev->CreatePixelShader((const DWORD *)code->GetBufferPointer(), &ps);
    {   /* (the compiler's own count of instruction slots, logged once a shader) */
        static pD3DDisassemble dis;
        if (!dis) dis = (pD3DDisassemble)GetProcAddress(GetModuleHandleA("d3dcompiler_47.dll"), "D3DDisassemble");
        ID3DBlob *txt = NULL;
        if (dis && code && SUCCEEDED(dis(code->GetBufferPointer(), code->GetBufferSize(), 0, NULL, &txt)) && txt) {
            const char *s = strstr((const char *)txt->GetBufferPointer(), "// approximately");
            if (s) NFS_LOG(D3D9, "post: %s: %.*s", name, (int)strcspn(s, "\r\n"), s);
            txt->Release();
        }
    }
    if (!ps) NFS_LOG(D3D9, "post: %s did not compile (%08X): %s", name, (unsigned)hr, err ? (const char *)err->GetBufferPointer() : "");
    if (code) code->Release();
    if (err) err->Release();
    return ps;
}

static int shaders(void) {
    if (g_failed_shaders) return 0;
    if (g_vs) return 1;
    pD3DCompile compile = NULL;
    HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
    if (m) compile = (pD3DCompile)GetProcAddress(m, "D3DCompile");
    ID3DBlob *code = NULL;
    if (compile && SUCCEEDED(compile(k_vs, strlen(k_vs), "vs", NULL, NULL, "main", "vs_3_0", 0, 0, &code, NULL)) && code) {
        g_dev->CreateVertexShader((const DWORD *)code->GetBufferPointer(), &g_vs);
        code->Release();
    }
    static const D3DVERTEXELEMENT9 el[] = { { 0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 }, D3DDECL_END() };
    g_dev->CreateVertexDeclaration(el, &g_decl);
    g_ps_fxaa = compile_ps("fxaa", k_fxaa);
    g_ps_easu = compile_ps("easu", k_easu);
    g_ps_rcas = compile_ps("rcas", k_rcas);
    g_ps_bilinear = compile_ps("bilinear", k_bilinear);
    if (!g_vs || !g_decl || !g_ps_fxaa || !g_ps_easu || !g_ps_rcas || !g_ps_bilinear) {
        NFS_LOG(D3D9, "post: shaders unavailable: no FXAA or upscaling");
        g_failed_shaders = 1;
        return 0;
    }
    NFS_LOG(D3D9, "post: FXAA, FSR 1 EASU and RCAS shaders ready");
    return 1;
}

static void bind(IDirect3DDevice9 *dev) {
    if (g_dev == dev) return;
    if (g_dev) { REL(g_vs); REL(g_decl); REL(g_ps_fxaa); REL(g_ps_easu); REL(g_ps_rcas); REL(g_ps_bilinear); }
    REL(g_sb); REL(g_src); REL(g_up); REL(g_sc);
    g_dev = dev;
    g_failed_shaders = 0;
}

static IDirect3DTexture9 *rt_texture(UINT w, UINT h, D3DFORMAT fmt) {
    IDirect3DTexture9 *t = NULL;
    if (FAILED(g_dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, &t, NULL))) t = NULL;
    return t;
}

/* draws the current pixel shader over the viewport (x, y, w, h) of the bound target */
static void quad(void) {
    static const float v[4][4] = { { -1, 1, 0.5f, 1 }, { 1, 1, 0.5f, 1 }, { -1, -1, 0.5f, 1 }, { 1, -1, 0.5f, 1 } };
    g_dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]);
}

static void common_state(void) {
    IDirect3DDevice9 *d = g_dev;
    d->SetVertexShader(g_vs);
    d->SetVertexDeclaration(g_decl);
    d->SetDepthStencilSurface(NULL);
    d->SetRenderState(D3DRS_ZENABLE, FALSE);
    d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    d->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    d->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    d->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_FOGENABLE, FALSE);
    d->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
    d->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
    d->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    d->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    d->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    d->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    d->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    d->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
    d->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 0);
}

typedef struct { IDirect3DSurface9 *rt, *ds; D3DVIEWPORT9 vp; } saved_t;
static int save(saved_t *s) {
    double t0 = qpc_ms();
    struct T { double t; ~T() { g_cpu_ms[0] += qpc_ms() - t; } } tm = { t0 };
    if (!g_sb && FAILED(g_dev->CreateStateBlock(D3DSBT_ALL, &g_sb))) { g_sb = NULL; return 0; }
    g_sb->Capture();
    g_dev->GetRenderTarget(0, &s->rt);
    if (FAILED(g_dev->GetDepthStencilSurface(&s->ds))) s->ds = NULL;
    g_dev->GetViewport(&s->vp);
    return 1;
}
static void restore(saved_t *s) {
    struct T { double t; ~T() { g_cpu_ms[2] += qpc_ms() - t; } } tm = { qpc_ms() };
    g_sb->Apply();
    g_dev->SetRenderTarget(0, s->rt);
    g_dev->SetDepthStencilSurface(s->ds);
    g_dev->SetViewport(&s->vp);
    if (s->rt) s->rt->Release();
    if (s->ds) s->ds->Release();
}

/* copies the back buffer into g_src (its size), returns the back buffer (referenced) */
static IDirect3DSurface9 *copy_backbuffer(D3DSURFACE_DESC *bd) {
    IDirect3DSurface9 *bb = NULL, *s = NULL;
    if (FAILED(g_dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return NULL;
    bb->GetDesc(bd);
    if (!g_src || g_src_w != bd->Width || g_src_h != bd->Height) {
        REL(g_src);
        g_src = rt_texture(bd->Width, bd->Height, D3DFMT_X8R8G8B8);
        g_src_w = bd->Width; g_src_h = bd->Height;
    }
    if (!g_src || FAILED(g_src->GetSurfaceLevel(0, &s))) { bb->Release(); return NULL; }
    HRESULT hr = g_dev->StretchRect(bb, NULL, s, NULL, D3DTEXF_NONE);
    s->Release();
    if (FAILED(hr)) { bb->Release(); return NULL; }
    return bb;
}

/* FXAA on the finished frame, in place (before the overlay draws) */
extern "C" void nfs_post_aa(void *device) {
    IDirect3DDevice9 *dev = (IDirect3DDevice9 *)device;
    if (!dev || !g_nfs_fxaa) return;
    bind(dev);
    if (!shaders()) return;
    saved_t sv;
    if (!save(&sv)) return;
    D3DSURFACE_DESC bd;
    nfs_gpu_post_mark(1);   /* #901: the copy */
    IDirect3DSurface9 *bb = copy_backbuffer(&bd);
    nfs_gpu_post_mark(2);   /* #902: FXAA */
    if (bb) {
        common_state();
        g_dev->SetRenderTarget(0, bb);
        D3DVIEWPORT9 vp = { 0, 0, bd.Width, bd.Height, 0, 1 };
        g_dev->SetViewport(&vp);
        g_dev->SetPixelShader(g_ps_fxaa);
        g_dev->SetTexture(0, g_src);
        float c0[4] = { 1.0f / bd.Width, 1.0f / bd.Height, (float)bd.Width, (float)bd.Height };
        g_dev->SetPixelShaderConstantF(0, c0, 1);
        if (SUCCEEDED(g_dev->BeginScene())) { quad(); g_dev->EndScene(); }
        bb->Release();
    }
    restore(&sv);
    nfs_gpu_post_mark(3);   /* #903: the overlay */
    static int logged;
    if (!logged++) NFS_LOG(D3D9, "post: FXAA on, %ux%u (in place of the game's multisampling; NFSU2_AA=msaa: off)", bd.Width, bd.Height);
}

static HWND device_window(HWND wnd) {
    if (wnd) return wnd;
    IDirect3DSwapChain9 *sc = NULL;
    D3DPRESENT_PARAMETERS pp = {};
    if (SUCCEEDED(g_dev->GetSwapChain(0, &sc))) { sc->GetPresentParameters(&pp); sc->Release(); }
    return pp.hDeviceWindow;
}

/* the window-sized swap chain; 0 if it cannot be made */
static int swap_chain(HWND hwnd, UINT w, UINT h) {
    if (g_sc && g_sc_w == w && g_sc_h == h) return 1;
    REL(g_sc); REL(g_up);
    IDirect3DSwapChain9 *sc0 = NULL;
    D3DPRESENT_PARAMETERS pp0 = {};
    if (SUCCEEDED(g_dev->GetSwapChain(0, &sc0))) { sc0->GetPresentParameters(&pp0); sc0->Release(); }
    D3DPRESENT_PARAMETERS pp = {};
    pp.BackBufferWidth = w; pp.BackBufferHeight = h;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferCount = 1;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.hDeviceWindow = hwnd;
    pp.Windowed = TRUE;
    pp.PresentationInterval = pp0.PresentationInterval ? pp0.PresentationInterval : D3DPRESENT_INTERVAL_IMMEDIATE;
    if (FAILED(g_dev->CreateAdditionalSwapChain(&pp, &g_sc))) {
        g_sc = NULL;
        if (!g_failed_up++) NFS_LOG(D3D9, "post: CreateAdditionalSwapChain(%ux%u) failed: no upscaling", w, h);
        return 0;
    }
    g_sc_w = w; g_sc_h = h;
    NFS_LOG(D3D9, "post: upscaling swap chain %ux%u", w, h);
    return 1;
}

/* Present, upscaling the back buffer to the window when the window is larger */
extern "C" HRESULT nfs_post_present(void *device, present_fn orig, const RECT *src, const RECT *dst, HWND wnd, const void *rgn) {
    IDirect3DDevice9 *dev = (IDirect3DDevice9 *)device;
    int mode = upscale_mode();
    if (!dev || !mode || src || dst || g_failed_up > 8) return orig(device, src, dst, wnd, rgn);
    bind(dev);
    HWND hwnd = device_window(wnd);
    RECT cr;
    if (!hwnd || !GetClientRect(hwnd, &cr) || cr.right <= 0 || cr.bottom <= 0) return orig(device, src, dst, wnd, rgn);
    UINT ow = (UINT)cr.right, oh = (UINT)cr.bottom;
    IDirect3DSurface9 *bb0 = NULL;
    D3DSURFACE_DESC bd = {};
    if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb0))) { bb0->GetDesc(&bd); bb0->Release(); }
    /* only when the window is larger in both directions (a smaller window: Present's own scaling down, as before) */
    if (!bd.Width || ow * 100 <= bd.Width * 102 || oh * 100 <= bd.Height * 102 || !shaders())
        return orig(device, src, dst, wnd, rgn);
    if (!swap_chain(hwnd, ow, oh)) return orig(device, src, dst, wnd, rgn);
    /* the picture keeps its shape: fitted into the window, the rest black */
    double s = (double)ow / bd.Width < (double)oh / bd.Height ? (double)ow / bd.Width : (double)oh / bd.Height;
    UINT fw = (UINT)(bd.Width * s + 0.5), fh = (UINT)(bd.Height * s + 0.5);
    if (fw > ow) fw = ow;
    if (fh > oh) fh = oh;
    UINT fx = (ow - fw) / 2, fy = (oh - fh) / 2;
    saved_t sv;
    if (!save(&sv)) return orig(device, src, dst, wnd, rgn);
    HRESULT hr = E_FAIL;
    double tpass = qpc_ms();
    nfs_gpu_post_mark(4);   /* #904: the copy */
    IDirect3DSurface9 *bb = copy_backbuffer(&bd), *out = NULL, *up = NULL;
    nfs_gpu_post_mark(5);   /* #905: EASU (or the bilinear pass) */
    if (bb && SUCCEEDED(g_sc->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &out))) {
        common_state();
        if (SUCCEEDED(g_dev->BeginScene())) {
            g_dev->SetRenderTarget(0, out);
            if (fw != ow || fh != oh) g_dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000000, 1.0f, 0);
            D3DVIEWPORT9 vp = { fx, fy, fw, fh, 0, 1 };
            if (mode == 3) {
                static int rep3 = -1;
                if (rep3 < 0) { const char *e = getenv("NFSU2_POST_REPEAT"); rep3 = e && atoi(e) > 1 ? atoi(e) : 1; }
                g_dev->SetViewport(&vp);
                g_dev->SetPixelShader(g_ps_easu);
                g_dev->SetTexture(0, g_src);
                float e0[4] = { (float)bd.Width / fw, (float)bd.Height / fh, (float)fx, (float)fy };
                float e1[4] = { 1.0f / bd.Width, 1.0f / bd.Height, easu_flat(), 0 };
                g_dev->SetPixelShaderConstantF(0, e0, 1);
                g_dev->SetPixelShaderConstantF(1, e1, 1);
                for (int r = 0; r < rep3; r++) quad();
            } else if (mode == 2) {
                g_dev->SetViewport(&vp);
                g_dev->SetPixelShader(g_ps_bilinear);
                g_dev->SetTexture(0, g_src);
                float c0[4] = { 1.0f / fw, 1.0f / fh, (float)fx, (float)fy };
                g_dev->SetPixelShaderConstantF(0, c0, 1);
                quad();
            } else {
                /* EASU into g_up (the fitted size), then RCAS from it into the window's back buffer */
                if (!g_up || g_up_w != fw || g_up_h != fh) {
                    REL(g_up);
                    g_up = rt_texture(fw, fh, D3DFMT_X8R8G8B8);
                    g_up_w = fw; g_up_h = fh;
                }
                /* (test: NFSU2_POST_REPEAT=<n>: EASU and RCAS n times a frame, the same result: their GPU cost from the
                 * frame rate's change) */
                static int rep = -1;
                if (rep < 0) { const char *e = getenv("NFSU2_POST_REPEAT"); rep = e && atoi(e) > 1 ? atoi(e) : 1; }
                for (int r = 0; r < rep; r++)
                if (g_up && SUCCEEDED(g_up->GetSurfaceLevel(0, &up))) {
                    g_dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
                    g_dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
                    g_dev->SetRenderTarget(0, up);
                    D3DVIEWPORT9 vu = { 0, 0, fw, fh, 0, 1 };
                    g_dev->SetViewport(&vu);
                    g_dev->SetPixelShader(g_ps_easu);
                    g_dev->SetTexture(0, g_src);
                    float e0[4] = { (float)bd.Width / fw, (float)bd.Height / fh, 0, 0 };
                    float e1[4] = { 1.0f / bd.Width, 1.0f / bd.Height, easu_flat(), 0 };
                    g_dev->SetPixelShaderConstantF(0, e0, 1);
                    g_dev->SetPixelShaderConstantF(1, e1, 1);
                    quad();
                    nfs_gpu_post_mark(6);   /* #906: RCAS */
                    g_dev->SetRenderTarget(0, out);
                    g_dev->SetViewport(&vp);
                    g_dev->SetPixelShader(g_ps_rcas);
                    g_dev->SetTexture(0, g_up);
                    g_dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
                    g_dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
                    float r0[4] = { powf(2.0f, -g_sharp), 0, (float)fx, (float)fy };
                    float r1[4] = { 1.0f / fw, 1.0f / fh, easu_flat() * 0.5f, 0 };
                    g_dev->SetPixelShaderConstantF(0, r0, 1);
                    g_dev->SetPixelShaderConstantF(1, r1, 1);
                    quad();
                    up->Release();
                }
            }
            g_dev->EndScene();
            hr = D3D_OK;
        }
    }
    if (out) out->Release();
    if (bb) bb->Release();
    g_cpu_ms[1] += qpc_ms() - tpass;
    restore(&sv);
    nfs_gpu_post_mark(7);   /* #907: Present and what follows */
    if (FAILED(hr)) return orig(device, src, dst, wnd, rgn);
    static int logged;
    if (!logged++) NFS_LOG(D3D9, "post: upscaling %ux%u -> %ux%u in a %ux%u window (%s; NFSU2_UPSCALE=0: off)",
                           bd.Width, bd.Height, fw, fh, ow, oh, mode == 2 ? "bilinear" : "FSR 1 EASU + RCAS");
    double tp = qpc_ms();
    HRESULT ph = g_sc->Present(NULL, NULL, wnd, (const RGNDATA *)rgn, 0);
    g_cpu_ms[3] += qpc_ms() - tp; g_cpu_n++;
    cpu_report();
    return ph;
}

/* before the device's Reset: everything in the default pool goes */
extern "C" void nfs_post_reset(void) {
    REL(g_sb); REL(g_src); REL(g_up); REL(g_sc);
    g_src_w = g_src_h = g_up_w = g_up_h = g_sc_w = g_sc_h = 0;
}
