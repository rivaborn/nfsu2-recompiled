/*
 * profiler.c - sampling profiler for the game thread (NFSU2_PROFILE=1).
 *
 * A host thread suspends the game thread ~1000 times a second, reads its EIP,
 * and counts it. Every 10 s (and at exit) the counts are resolved to symbols
 * with DbgHelp -- lifted functions are sub_XXXXXXXX in the PDB, so the report
 * names guest functions directly -- and written to logs/profile_<stamp>.txt.
 * NFSU2_PROFILE_FROM=<ms>: sample only from that long after the start (skip loading, e.g. the race only).
 * The report starts with the samples by where they fell: lifted game code (sub_*), the rest of the exe (runtime,
 * host, generated helpers) and each DLL.
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <dbghelp.h>
#include <psapi.h>
#include <timeapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include "nfs_log.h"
#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "winmm.lib")

#define NBUCKET (1 << 20)
static uint32_t *g_pc;          /* sampled EIPs, ring */
/* For samples in a system DLL: the return addresses on the stack (a value counts only if it points into a loaded
 * module just after a call instruction, so data that happens to look like a code address is skipped): the first
 * NCHAIN-1 of any module, then the first one into the exe. */
#define NCHAIN 4
static uint32_t (*g_caller)[NCHAIN];
static uint32_t g_exe_lo, g_exe_hi, g_sys_lo[4], g_sys_hi[4];
static uint32_t g_mod_lo[256], g_mod_hi[256]; static int g_nmod;

static void load_modules(void) {
    HMODULE h[256]; DWORD need = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), h, sizeof h, &need)) return;
    int n = (int)(need / sizeof h[0]); if (n > 256) n = 256;
    for (int k = 0; k < n; k++) {
        IMAGE_NT_HEADERS32 *nt = (IMAGE_NT_HEADERS32 *)((char *)h[k] + ((IMAGE_DOS_HEADER *)h[k])->e_lfanew);
        g_mod_lo[k] = (uint32_t)(uintptr_t)h[k]; g_mod_hi[k] = g_mod_lo[k] + nt->OptionalHeader.SizeOfImage;
    }
    g_nmod = n;
}

/* Does v follow a call: E8 rel32, or FF /2 in its register, [reg], [reg+d8], [reg+d32], [abs] and SIB forms. */
static int is_return_address(uint32_t v) {
    int in = 0;
    for (int k = 0; k < g_nmod && !in; k++) in = v >= g_mod_lo[k] + 7 && v < g_mod_hi[k];
    if (!in) return 0;
    const uint8_t *b = (const uint8_t *)(uintptr_t)v;
    if (b[-5] == 0xE8) return 1;
    for (int len = 2; len <= 7; len++) {
        const uint8_t *q = b - len;
        if (q[0] != 0xFF || (q[1] & 0x38) != 0x10) continue;
        int mod = q[1] >> 6, rm = q[1] & 7, want = 2;
        if (mod != 3 && rm == 4) want++;                            /* SIB */
        if (mod == 1) want += 1; else if (mod == 2) want += 4;
        else if (mod == 0 && rm == 5) want += 4;
        else if (mod == 0 && rm == 4 && (q[2] & 7) == 5) want += 4;
        if (want == len) return 1;
    }
    return 0;
}
static volatile LONG g_npc;
static HANDLE g_target;

typedef struct { char name[240]; unsigned n; } entry;
static int cmp(const void *a, const void *b) { return (int)((const entry *)b)->n - (int)((const entry *)a)->n; }

static void report(void) {
    LONG n = g_npc < NBUCKET ? g_npc : NBUCKET;
    if (!n) return;
    HANDLE proc = GetCurrentProcess();
    static int inited;
    if (!inited) { SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS); SymInitialize(proc, NULL, TRUE); inited = 1; }
    entry *e = calloc(8192, sizeof *e);
    int ne = 0;
    char buf[sizeof(SYMBOL_INFO) + 256];
    SYMBOL_INFO *si = (SYMBOL_INFO *)buf;
    for (LONG i = 0; i < n; i++) {
        char name[96];
        si->SizeOfStruct = sizeof(SYMBOL_INFO); si->MaxNameLen = 255;
        DWORD64 disp = 0;
        if (SymFromAddr(proc, g_pc[i], &disp, si)) _snprintf(name, sizeof name - 1, "%s", si->Name);
        else {
            HMODULE m = NULL; char path[MAX_PATH] = "?";
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   (LPCSTR)(uintptr_t)g_pc[i], &m)) GetModuleFileNameA(m, path, MAX_PATH);
            const char *b = strrchr(path, '\\');
            _snprintf(name, sizeof name - 1, "[%s]", b ? b + 1 : path);
        }
        name[95] = 0;
        int k;
        for (k = 0; k < ne; k++) if (!strcmp(e[k].name, name)) break;
        if (k == ne) { if (ne == 8192) continue; strcpy(e[ne].name, name); e[ne].n = 0; ne++; }
        e[k].n++;
    }
    qsort(e, ne, sizeof *e, cmp);
    /* by module: lifted code, the rest of the exe, each DLL */
    entry *m = calloc(64, sizeof *m); int nm = 0;
    HMODULE exe = GetModuleHandleA(NULL);
    for (LONG i = 0; i < n; i++) {
        HMODULE h = NULL; char mod[96] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)(uintptr_t)g_pc[i], &h)) {
            if (h == exe) {
                si->SizeOfStruct = sizeof(SYMBOL_INFO); si->MaxNameLen = 255; DWORD64 disp = 0;
                strcpy(mod, SymFromAddr(proc, g_pc[i], &disp, si) && !strncmp(si->Name, "sub_", 4) ? "lifted game code (sub_*)" : "exe: runtime, host, helpers");
            } else {
                char path[MAX_PATH]; GetModuleFileNameA(h, path, MAX_PATH);
                const char *b = strrchr(path, '\\'); _snprintf(mod, sizeof mod - 1, "%s", b ? b + 1 : path);
            }
        } else strcpy(mod, "no module (generated or guest image)");
        int k;
        for (k = 0; k < nm; k++) if (!strcmp(m[k].name, mod)) break;
        if (k == nm) { if (nm == 64) continue; strcpy(m[nm].name, mod); m[nm].n = 0; nm++; }
        m[k].n++;
    }
    qsort(m, nm, sizeof *m, cmp);
    char path[700];
    snprintf(path, sizeof path, "%s/profile_%s.txt", nfs_log_dir(), nfs_log_stamp());
    FILE *f = fopen(path, "w");
    if (f) {
        fprintf(f, "game-thread samples: %ld\nby module:\n", n);
        for (int k = 0; k < nm && k < 20; k++) fprintf(f, "%6.2f%%  %7u  %s\n", 100.0 * m[k].n / n, m[k].n, m[k].name);
        fprintf(f, "by function:\n");
        { const char *tp = getenv("NFSU2_PROFILE_TOP"); int top = tp ? atoi(tp) : 80;   /* (NFSU2_PROFILE_TOP=N: more functions) */
          for (int k = 0; k < ne && k < top; k++) fprintf(f, "%6.2f%%  %7u  %s\n", 100.0 * e[k].n / n, e[k].n, e[k].name); }
        {   /* samples in system DLLs (waits, mostly), by the exe function that called them */
            entry *w = calloc(4096, sizeof *w); int nw = 0; LONG ns = 0;
            for (LONG i = 0; i < n; i++) {
                int sys = 0;
                for (int k = 0; k < 4; k++) sys |= g_pc[i] >= g_sys_lo[k] && g_pc[i] < g_sys_hi[k];
                if (!sys) continue;
                ns++;
                char name[sizeof w[0].name] = "", part[80];
                for (int c = 0; c < NCHAIN; c++) {
                    uint32_t a = g_caller[i][c];
                    if (!a) continue;
                    si->SizeOfStruct = sizeof(SYMBOL_INFO); si->MaxNameLen = 255; DWORD64 disp = 0;
                    IMAGEHLP_MODULE64 mi = { sizeof mi };
                    const char *mn = SymGetModuleInfo64(proc, a, &mi) ? mi.ModuleName : "?";
                    if (SymFromAddr(proc, a, &disp, si)) _snprintf(part, sizeof part - 1, "%s!%s", mn, si->Name);
                    else _snprintf(part, sizeof part - 1, "%s+%X", mn, (unsigned)(a - (uint32_t)mi.BaseOfImage));
                    part[sizeof part - 1] = 0;
                    if (*name) strncat(name, " < ", sizeof name - strlen(name) - 1);
                    strncat(name, part, sizeof name - strlen(name) - 1);
                }
                if (!*name) strcpy(name, "(no return address found)");
                int k;
                for (k = 0; k < nw; k++) if (!strcmp(w[k].name, name)) break;
                if (k == nw) { if (nw == 4096) continue; strcpy(w[nw].name, name); w[nw].n = 0; nw++; }
                w[k].n++;
            }
            qsort(w, nw, sizeof *w, cmp);
            fprintf(f, "samples in system DLLs: %ld, by their callers (return addresses, innermost first; the last is the exe's) (%% of all samples):\n", ns);
            for (int k = 0; k < nw && k < 40; k++) fprintf(f, "%6.2f%%  %7u  %s\n", 100.0 * w[k].n / n, w[k].n, w[k].name);
            free(w);
        }
        if (getenv("NFSU2_PROFILE_LINES")) {   /* the hottest source lines (generated C: which constructs cost) */
            entry *l = calloc(65536, sizeof *l); int nl2 = 0;
            for (LONG i = 0; i < n; i++) {
                IMAGEHLP_LINE64 li = { sizeof li }; DWORD d = 0; char key[96];
                if (!SymGetLineFromAddr64(proc, g_pc[i], &d, &li)) continue;
                const char *b = strrchr(li.FileName, '\\');
                _snprintf(key, sizeof key - 1, "%s:%lu", b ? b + 1 : li.FileName, li.LineNumber); key[95] = 0;
                int k;
                for (k = 0; k < nl2; k++) if (!strcmp(l[k].name, key)) break;
                if (k == nl2) { if (nl2 == 65536) continue; strcpy(l[nl2].name, key); l[nl2].n = 0; nl2++; }
                l[k].n++;
            }
            qsort(l, nl2, sizeof *l, cmp);
            fprintf(f, "by source line (%d lines):\n", nl2);
            for (int k = 0; k < nl2 && k < 300; k++) fprintf(f, "%6.2f%%  %7u  %s\n", 100.0 * l[k].n / n, l[k].n, l[k].name);
            free(l);
        }
        fclose(f);
    }
    NFS_LOG(CPU, "profile: %ld samples, top %s %.1f%% -> %s", n, ne ? e[0].name : "-", ne ? 100.0 * e[0].n / n : 0.0, path);
    free(e); free(m);
}

static DWORD WINAPI sampler(void *p) {
    (void)p;
    timeBeginPeriod(1);
    const char *fe = getenv("NFSU2_PROFILE_FROM");
    if (fe) { Sleep(strtoul(fe, NULL, 10)); NFS_LOG(CPU, "profiler: sampling from now (NFSU2_PROFILE_FROM=%s)", fe); }
    DWORD last = GetTickCount();
    for (;;) {
        Sleep(1);
        if (SuspendThread(g_target) == (DWORD)-1) break;
        CONTEXT c; c.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(g_target, &c)) {
            LONG i = InterlockedIncrement(&g_npc) - 1;
            if (i < NBUCKET) {
                g_pc[i] = c.Eip; memset(g_caller[i], 0, sizeof g_caller[i]);
                int sys = 0;
                for (int k = 0; k < 4; k++) sys |= c.Eip >= g_sys_lo[k] && c.Eip < g_sys_hi[k];
                if (sys) {   /* the thread is suspended: its stack can be read */
                    if (!g_nmod) load_modules();
                    const uint32_t *sp = (const uint32_t *)(uintptr_t)c.Esp;
                    int nc = 0;
                    __try {
                        for (int k = 0; k < 2048; k++) {
                            uint32_t v = sp[k];
                            if (!is_return_address(v)) continue;
                            if (v >= g_exe_lo && v < g_exe_hi) { g_caller[i][NCHAIN - 1] = v; break; }
                            if (nc < NCHAIN - 1) g_caller[i][nc++] = v;
                        }
                    } __except (1) { }
                }
            }
        }
        ResumeThread(g_target);
        if (GetTickCount() - last > 10000) { last = GetTickCount(); load_modules(); report(); }
    }
    return 0;
}

void nfs_profiler_start(HANDLE game_thread) {
    const char *e = getenv("NFSU2_PROFILE");
    if (!e || *e != '1') return;
    g_pc = calloc(NBUCKET, sizeof *g_pc);
    g_caller = calloc(NBUCKET, sizeof *g_caller);  /* NBUCKET x NCHAIN */
    {   const char *sys[4] = { "ntdll.dll", "KERNELBASE.dll", "kernel32.dll", "win32u.dll" };
        HMODULE x = GetModuleHandleA(NULL);
        IMAGE_NT_HEADERS32 *h = (IMAGE_NT_HEADERS32 *)((char *)x + ((IMAGE_DOS_HEADER *)x)->e_lfanew);
        g_exe_lo = (uint32_t)(uintptr_t)x; g_exe_hi = g_exe_lo + h->OptionalHeader.SizeOfImage;
        for (int k = 0; k < 4; k++) {
            HMODULE m = GetModuleHandleA(sys[k]); if (!m) continue;
            h = (IMAGE_NT_HEADERS32 *)((char *)m + ((IMAGE_DOS_HEADER *)m)->e_lfanew);
            g_sys_lo[k] = (uint32_t)(uintptr_t)m; g_sys_hi[k] = g_sys_lo[k] + h->OptionalHeader.SizeOfImage;
        }
    }
    DuplicateHandle(GetCurrentProcess(), game_thread, GetCurrentProcess(), &g_target, 0, FALSE, DUPLICATE_SAME_ACCESS);
    CreateThread(NULL, 0, sampler, NULL, 0, NULL);
    NFS_LOG(CPU, "profiler on (NFSU2_PROFILE=1)");
}
