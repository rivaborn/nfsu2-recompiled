/*
 * overrides.c - guest functions replaced by hand-written C.
 *
 * Every entry needs a reason that is a fact about the hardware or the host,
 * not "it crashed": an override hides whatever the original did.
 *
 * Calling convention inside the lifted model: the caller has pushed a return
 * slot, arguments are at g_esp+4.., the body leaves its result in g_eax and
 * pops what `ret N` would (g_esp += 4 + N).
 */
#include <string.h>
#include <stdint.h>
#include "recomp_types.h"
#include "nfs_runtime.h"

/* 0x006F5FC5: Cyrix detection.
 *   xor eax,eax; sahf; mov eax,5; mov ebx,2; div bl; lahf; cmp ah,2; ...
 * Cyrix parts leave the flags untouched across DIV, so AH reads back 2 (the
 * value SAHF loaded, plus the always-set bit 1); Intel/AMD do not. DIV's flags
 * are architecturally undefined and the lifter does not model them, so the
 * lifted probe always answers "Cyrix". The host is never a Cyrix: return 0. */
static void ov_is_cyrix(void) {
    g_eax = 0;
    g_esp += 4;
}

/* 0x0075CFD0: the static CRT memcpy/memmove(dst, src, n) (cdecl, returns dst).
 * It handles overlap by copying backward, and reaches its unrolled dword moves
 * through computed jumps into the middle of straight-line blocks (tables at
 * 0x75D11C, 0x75D268, 0x75D2B8...). Not every target is a lifted entry, so an
 * overlapping move with 8+ dwords stopped at "ITAIL unresolved 0x0075D27C".
 * Its contract is exactly the host memmove over guest memory. */
static void ov_crt_memmove(void) {
    uint32_t dst = MEM32(g_esp + 4), src = MEM32(g_esp + 8), n = MEM32(g_esp + 12);
    if (n) memmove((void *)ADDR(dst), (const void *)ADDR(src), n);
    g_eax = dst;
    g_esp += 4;
}

/* 0x0075DD28 (_ftol) and 0x0075BED4 (_ftol2, x87 path): the CRT's float-to-integer helpers. Both convert st0 to a
 * 64-bit integer truncated toward zero, pop it, and return the result in edx:eax (_ftol by setting the rounding mode
 * to chop around fistp and restoring it, _ftol2 by rounding with fistp and correcting toward zero). That contract is
 * exactly C's double -> int64 conversion, plus x87's integer indefinite (0x8000000000000000) for NaN and overflow.
 * Lifted, they were among the hottest functions of a race (5 % of the game thread's samples for _ftol alone, most of
 * it in the CRT's rounding calls), and the game calls them for every float stored as an integer. */
static void ov_crt_ftol(void) {
    double v = g_st[0];
    int64_t shadow = g_st_i64[0], q;
    (void)fp_pop_impl(g_st, &g_fp_top);
    if (v == (double)shadow) q = shadow;   /* (an integer fild loaded: exact even past 2^53) */
    else if (v > -9223372036854775808.0 && v < 9223372036854775808.0) q = (int64_t)v;
    else q = INT64_MIN;
    g_eax = (uint32_t)q;
    g_edx = (uint32_t)((uint64_t)q >> 32);
    g_esp += 4;
}

static const struct { uint32_t va; nfs_override_fn fn; } k_overrides[] = {
    { 0x006F5FC5u, ov_is_cyrix },
    { 0x0075CFD0u, ov_crt_memmove },
    { 0x0075DD28u, ov_crt_ftol },
    { 0x0075BED4u, ov_crt_ftol },
};

nfs_override_fn nfs_override_lookup(uint32_t va) {
    extern void *nfs_res_override(uint32_t va);   /* the resolution option (resolutions.c) */
    void *r = nfs_res_override(va);
    if (r) return (nfs_override_fn)r;
    for (unsigned i = 0; i < sizeof k_overrides / sizeof k_overrides[0]; i++)
        if (k_overrides[i].va == va) return k_overrides[i].fn;
    return 0;
}

int nfs_override_count(void) { return (int)(sizeof k_overrides / sizeof k_overrides[0]); }
