/*
 * audio_focus.c - the game's sound keeps playing when another window has the focus (the game template's rule 12),
 * and the game's sound starts when its window opens behind another.
 *
 * DirectSound silences a secondary buffer made without DSBCAPS_GLOBALFOCUS whenever the window given to
 * SetCooperativeLevel is not the foreground one. With the menu's Advanced > Keep running in the background (on by
 * default) or while streaming to the TV, every secondary buffer the game creates gets DSBCAPS_GLOBALFOCUS (and loses
 * DSBCAPS_STICKYFOCUS, which it excludes). IDirectSound's vtable is shared by every DirectSound object of the process,
 * so a throwaway object made at the start yields the slot the game's own object uses (as dinput_trace.c does for
 * DirectInput); patching it catches lifted and native code alike. The setting is read at each CreateSoundBuffer: a
 * change applies to the sounds the game creates from then on. NFSU2_AUDIO_FOCUS=0 leaves the buffers alone.
 *
 * SetCooperativeLevel: the game's sound library gives it GetForegroundWindow() (sub_00725C7D), not the game's own
 * window. With the game's window in front that is the same; with another app's window in front (the game opened
 * behind: another app took the focus while it loaded, or the start screen's hand-over did not happen) DirectSound
 * refuses the priority level for that foreign window, the primary buffer's SetFormat then fails
 * (DSERR_PRIOLEVELNEEDED), the library releases DirectSound, and loading the music crashed the game
 * (sub_0045A4E0 reading 0xBE). A window that is not this process's is replaced with the game's own window. Always on.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "nfs_log.h"
#include "settings.h"

#define DSBCAPS_PRIMARYBUFFER_ 0x00000001u
#define DSBCAPS_STICKYFOCUS_   0x00004000u
#define DSBCAPS_GLOBALFOCUS_   0x00008000u

typedef HRESULT (__stdcall *create_buffer_t)(void *, const uint32_t *, void **, void *);
typedef HRESULT (__stdcall *set_coop_t)(void *, HWND, DWORD);
static create_buffer_t g_orig_create_buffer;
static set_coop_t g_orig_set_coop;
static int g_focus_off;   /* NFSU2_AUDIO_FOCUS=0 */

static HRESULT __stdcall hk_create_buffer(void *ds, const uint32_t *desc, void **out, void *outer) {
    extern int nfs_stream_wanted(void);
    /* DSBUFFERDESC: dwSize, dwFlags, dwBufferBytes, dwReserved, lpwfxFormat (, guid3DAlgorithm) */
    if (!g_focus_off && desc && !(desc[1] & DSBCAPS_PRIMARYBUFFER_) && (nfs_setting(SET_KEEP_RUNNING) || nfs_stream_wanted())) {
        uint32_t copy[9] = {0};
        uint32_t n = desc[0] <= sizeof copy ? desc[0] : sizeof copy;
        memcpy(copy, desc, n);
        copy[1] = (copy[1] & ~DSBCAPS_STICKYFOCUS_) | DSBCAPS_GLOBALFOCUS_;
        static int logged;
        if (!logged++) NFS_LOG(BOOT, "sound: the game's sounds keep playing in the background (DSBCAPS_GLOBALFOCUS)");
        return g_orig_create_buffer(ds, copy, out, outer);
    }
    return g_orig_create_buffer(ds, desc, out, outer);
}

/* this process's top-level window for the game: the largest visible one, else any */
typedef struct { HWND best, any; LONG area; } OwnPick;
static BOOL CALLBACK pick_own(HWND h, LPARAM lp) {
    OwnPick *p = (OwnPick *)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId() || GetWindow(h, GW_OWNER)) return TRUE;
    if (!p->any) p->any = h;
    RECT r;
    if (IsWindowVisible(h) && GetWindowRect(h, &r)) {
        LONG a = (r.right - r.left) * (r.bottom - r.top);
        if (a > p->area) p->best = h, p->area = a;
    }
    return TRUE;
}

static HRESULT __stdcall hk_set_coop(void *ds, HWND hwnd, DWORD level) {
    DWORD pid = 0;
    if (hwnd) GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) {
        OwnPick p = {NULL, NULL, 0};
        EnumWindows(pick_own, (LPARAM)&p);
        HWND own = p.best ? p.best : p.any;
        if (own) {
            NFS_LOG(BOOT, "sound: SetCooperativeLevel was given another app's window %p (the game's window is not in "
                          "front): the game's window %p instead", hwnd, own);
            hwnd = own;
        }
    }
    HRESULT hr = g_orig_set_coop(ds, hwnd, level);
    if (hr < 0) NFS_LOG(BOOT, "sound: SetCooperativeLevel(%p, %lu) -> %08lX", hwnd, (unsigned long)level, (unsigned long)hr);
    return hr;
}

static void patch(uint32_t *slot, void *fn, void **orig) {
    DWORD old;
    VirtualProtect(slot, 4, PAGE_EXECUTE_READWRITE, &old);
    *orig = (void *)(uintptr_t)*slot;
    *slot = (uint32_t)(uintptr_t)fn;
    VirtualProtect(slot, 4, old, &old);
}

void nfs_audio_focus_init(void) {
    const char *e = getenv("NFSU2_AUDIO_FOCUS");
    g_focus_off = e && *e == '0';
    HMODULE m = LoadLibraryA("dsound.dll");
    typedef HRESULT (__stdcall *create_t)(const void *, void **, void *);
    create_t create = m ? (create_t)(void *)GetProcAddress(m, "DirectSoundCreate") : NULL;
    void *ds = NULL;
    if (!create || create(NULL, &ds, NULL) != 0 || !ds) {
        NFS_LOG(BOOT, "sound: no DirectSound object to hook: the game's sound may stop in the background");
        return;
    }
    /* IDirectSound: QueryInterface, AddRef, Release, CreateSoundBuffer (3), GetCaps, DuplicateSoundBuffer,
     * SetCooperativeLevel (6) */
    uint32_t *vt = *(uint32_t **)ds;
    patch(&vt[3], (void *)hk_create_buffer, (void **)&g_orig_create_buffer);
    patch(&vt[6], (void *)hk_set_coop, (void **)&g_orig_set_coop);
    ((ULONG (__stdcall *)(void *))(uintptr_t)vt[2])(ds);   /* Release */
}
