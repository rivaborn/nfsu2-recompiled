/*
 * audio_focus.c - the game's sound keeps playing when another window has the focus (the game template's rule 12).
 *
 * DirectSound silences a secondary buffer made without DSBCAPS_GLOBALFOCUS whenever the window given to
 * SetCooperativeLevel is not the foreground one. With the menu's Advanced > Keep running in the background (on by
 * default) or while streaming to the TV, every secondary buffer the game creates gets DSBCAPS_GLOBALFOCUS (and loses
 * DSBCAPS_STICKYFOCUS, which it excludes). IDirectSound's vtable is shared by every DirectSound object of the process,
 * so a throwaway object made at the start yields the slot the game's own object uses (as dinput_trace.c does for
 * DirectInput); patching it catches lifted and native code alike. The setting is read at each CreateSoundBuffer: a
 * change applies to the sounds the game creates from then on. NFSU2_AUDIO_FOCUS=0 leaves DirectSound alone.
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
static create_buffer_t g_orig_create_buffer;

static HRESULT __stdcall hk_create_buffer(void *ds, const uint32_t *desc, void **out, void *outer) {
    extern int nfs_stream_wanted(void);
    /* DSBUFFERDESC: dwSize, dwFlags, dwBufferBytes, dwReserved, lpwfxFormat (, guid3DAlgorithm) */
    if (desc && !(desc[1] & DSBCAPS_PRIMARYBUFFER_) && (nfs_setting(SET_KEEP_RUNNING) || nfs_stream_wanted())) {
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

void nfs_audio_focus_init(void) {
    const char *e = getenv("NFSU2_AUDIO_FOCUS");
    if (e && *e == '0') return;
    HMODULE m = LoadLibraryA("dsound.dll");
    typedef HRESULT (__stdcall *create_t)(const void *, void **, void *);
    create_t create = m ? (create_t)(void *)GetProcAddress(m, "DirectSoundCreate") : NULL;
    void *ds = NULL;
    if (!create || create(NULL, &ds, NULL) != 0 || !ds) {
        NFS_LOG(BOOT, "sound: no DirectSound object to hook: the game's sound may stop in the background");
        return;
    }
    uint32_t *vt = *(uint32_t **)ds;
    DWORD old;
    VirtualProtect(&vt[3], 4, PAGE_EXECUTE_READWRITE, &old);
    g_orig_create_buffer = (create_buffer_t)(uintptr_t)vt[3];
    vt[3] = (uint32_t)(uintptr_t)hk_create_buffer;
    VirtualProtect(&vt[3], 4, old, &old);
    ((ULONG (__stdcall *)(void *))(uintptr_t)vt[2])(ds);   /* Release */
}
