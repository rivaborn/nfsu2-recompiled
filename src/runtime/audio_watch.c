/*
 * audio_watch.c - logs Windows' default sound output when the game starts and every change while it runs.
 *
 * The game opens DirectSound once, on the default output of that moment, and DirectSound stays on that device: when
 * the default changes later (Sunshine making its virtual sink the output when a TV connects, a device added or reset)
 * the game keeps playing to the old one, and nothing fails. These lines put the switch next to the game's own times.
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <functiondiscoverykeys_devpkey.h>
#include <stdio.h>
#include "nfs_log.h"
#pragma comment(lib, "ole32.lib")

/* mmdeviceapi.h declares these without defining them in C */
static const CLSID CLSID_MMDevEnum = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const IID IID_MMDevEnum = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const IID IID_SessMgr2 = {0x77AA99A0, 0x1BD6, 0x484F, {0x8B, 0xC7, 0x2C, 0x65, 0x4C, 0x9A, 0x9B, 0x6F}};
static const IID IID_SessCtl2 = {0xBFB7FF88, 0x7239, 0x4FC9, {0x8F, 0xA2, 0x07, 0xC9, 0x50, 0xBE, 0x9C, 0x6D}};
static const IID IID_SimpleVol = {0x87CE5498, 0x68D6, 0x44E5, {0x92, 0x15, 0x6D, 0xA4, 0x7E, 0xF8, 0x83, 0xD8}};
static const IID IID_MMNotify = {0x7991EEC9, 0x7E89, 0x4D85, {0x83, 0x90, 0x6C, 0x70, 0x3C, 0xEC, 0x60, 0xC0}};

static IMMDeviceEnumerator *g_en;
static ULONGLONG g_t0;

static void dev_name(LPCWSTR id, char *out, int cap) {
    IMMDevice *d = NULL; IPropertyStore *ps = NULL; PROPVARIANT v;
    snprintf(out, cap, "?");
    if (!id || FAILED(IMMDeviceEnumerator_GetDevice(g_en, id, &d))) return;
    if (SUCCEEDED(IMMDevice_OpenPropertyStore(d, STGM_READ, &ps))) {
        PropVariantInit(&v);
        if (SUCCEEDED(IPropertyStore_GetValue(ps, &PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR)
            WideCharToMultiByte(CP_UTF8, 0, v.pwszVal, -1, out, cap, NULL, NULL);
        PropVariantClear(&v);
        IPropertyStore_Release(ps);
    }
    IMMDevice_Release(d);
}

static void log_default(const char *why) {
    IMMDevice *d = NULL; LPWSTR id = NULL; char name[256] = "none";
    if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(g_en, eRender, eConsole, &d))) {
        if (SUCCEEDED(IMMDevice_GetId(d, &id))) { dev_name(id, name, sizeof name); CoTaskMemFree(id); }
        IMMDevice_Release(d);
    }
    NFS_LOG(BOOT, "sound output: %s: \"%s\" at %.1f s", why, name, (GetTickCount64() - g_t0) / 1000.0);
}

/* IMMNotificationClient, in C */
static HRESULT STDMETHODCALLTYPE qi(IMMNotificationClient *s, REFIID r, void **o) {
    if (IsEqualIID(r, &IID_IUnknown) || IsEqualIID(r, &IID_MMNotify)) { *o = s; return S_OK; }
    *o = NULL; return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE addref(IMMNotificationClient *s) { (void)s; return 1; }
static ULONG STDMETHODCALLTYPE release(IMMNotificationClient *s) { (void)s; return 1; }
static HRESULT STDMETHODCALLTYPE state(IMMNotificationClient *s, LPCWSTR id, DWORD st) {
    char n[256]; (void)s; dev_name(id, n, sizeof n);
    NFS_LOG(BOOT, "sound output: device \"%s\" now %s at %.1f s", n,
            st == DEVICE_STATE_ACTIVE ? "active" : st == DEVICE_STATE_DISABLED ? "disabled" : st == DEVICE_STATE_UNPLUGGED ? "unplugged" : "not present",
            (GetTickCount64() - g_t0) / 1000.0);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE added(IMMNotificationClient *s, LPCWSTR id) { (void)s; (void)id; return S_OK; }
static HRESULT STDMETHODCALLTYPE removed(IMMNotificationClient *s, LPCWSTR id) { (void)s; (void)id; return S_OK; }
static HRESULT STDMETHODCALLTYPE defchg(IMMNotificationClient *s, EDataFlow f, ERole r, LPCWSTR id) {
    char n[256]; (void)s;
    if (f != eRender || r != eConsole) return S_OK;
    dev_name(id, n, sizeof n);
    NFS_LOG(BOOT, "sound output: Windows' default changed to \"%s\" at %.1f s (the game's sound stays on the device it opened)", n,
            (GetTickCount64() - g_t0) / 1000.0);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE propchg(IMMNotificationClient *s, LPCWSTR id, const PROPERTYKEY k) {
    (void)s; (void)id; (void)k; return S_OK;
}
static IMMNotificationClientVtbl g_vt = { qi, addref, release, state, added, removed, defchg, propchg };
static IMMNotificationClient g_client = { &g_vt };

/* This process's volume and mute in Windows' volume mixer, on every active output. Windows keeps them per exe and
 * per device across runs: a mute set once (a mixer click, a mute key while the game ran, on the Steam Streaming
 * Speakers while streamed) silences every later run on that device, and nothing in the game fails. Found twice by
 * a player as "no sound" (2026-12-21 on the speakers, 2026-12-22 on the streaming device), so a mute is lifted:
 * the game has its own volume settings. NFSU2_KEEP_MUTE=1 leaves it. A low volume is only reported.
 * Returns 1 if a session of this process was found. */
static int check_device(IMMDevice *d) {
    IAudioSessionManager2 *m = NULL; IAudioSessionEnumerator *en = NULL;
    int found = 0, n = 0; char name[256] = "?";
    { LPWSTR id = NULL; if (SUCCEEDED(IMMDevice_GetId(d, &id))) { dev_name(id, name, sizeof name); CoTaskMemFree(id); } }
    if (SUCCEEDED(IMMDevice_Activate(d, &IID_SessMgr2, CLSCTX_ALL, NULL, (void **)&m)) &&
        SUCCEEDED(IAudioSessionManager2_GetSessionEnumerator(m, &en)) && SUCCEEDED(IAudioSessionEnumerator_GetCount(en, &n))) {
        for (int i = 0; i < n; i++) {
            IAudioSessionControl *c = NULL; IAudioSessionControl2 *c2 = NULL; ISimpleAudioVolume *v = NULL; DWORD pid = 0;
            if (FAILED(IAudioSessionEnumerator_GetSession(en, i, &c))) continue;
            if (SUCCEEDED(IAudioSessionControl_QueryInterface(c, &IID_SessCtl2, (void **)&c2))) {
                if (SUCCEEDED(IAudioSessionControl2_GetProcessId(c2, &pid)) && pid == GetCurrentProcessId() &&
                    SUCCEEDED(IAudioSessionControl_QueryInterface(c, &IID_SimpleVol, (void **)&v))) {
                    float vol = 1; BOOL mute = FALSE;
                    ISimpleAudioVolume_GetMasterVolume(v, &vol); ISimpleAudioVolume_GetMute(v, &mute);
                    const char *keep = getenv("NFSU2_KEEP_MUTE");
                    if (mute && !(keep && *keep == '1')) {
                        HRESULT hr = ISimpleAudioVolume_SetMute(v, FALSE, NULL);
                        NFS_LOG(BOOT, "sound output: Windows' volume mixer had this game MUTED on \"%s\" (kept per device "
                                "across runs): %s (NFSU2_KEEP_MUTE=1 leaves it)", name,
                                SUCCEEDED(hr) ? "unmuted" : "unmuting FAILED");
                        if (SUCCEEDED(hr)) mute = FALSE;
                    }
                    if (mute || vol < 0.05f)
                        NFS_LOG(BOOT, "sound output: WARNING: Windows' volume mixer has this game %s on \"%s\" (volume %.0f %%): "
                                "no sound there. Unmute NFSU2-Recompiled in the volume mixer (it is kept per device across runs)",
                                mute ? "MUTED" : "at almost no volume", name, vol * 100);
                    else NFS_LOG(BOOT, "sound output: the game's volume in Windows' mixer on \"%s\": %.0f %%, not muted", name, vol * 100);
                    found = 1;
                    ISimpleAudioVolume_Release(v);
                }
                IAudioSessionControl2_Release(c2);
            }
            IAudioSessionControl_Release(c);
        }
    }
    if (en) IAudioSessionEnumerator_Release(en);
    if (m) IAudioSessionManager2_Release(m);
    return found;
}

static int check_mixer(void) {
    IMMDeviceCollection *all = NULL; UINT n = 0; int found = 0;
    if (FAILED(IMMDeviceEnumerator_EnumAudioEndpoints(g_en, eRender, DEVICE_STATE_ACTIVE, &all))) return 0;
    IMMDeviceCollection_GetCount(all, &n);
    for (UINT i = 0; i < n; i++) {
        IMMDevice *d = NULL;
        if (SUCCEEDED(IMMDeviceCollection_Item(all, i, &d))) { found |= check_device(d); IMMDevice_Release(d); }
    }
    IMMDeviceCollection_Release(all);
    return found;
}

static DWORD WINAPI watch(LPVOID p) {
    (void)p;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(CoCreateInstance(&CLSID_MMDevEnum, NULL, CLSCTX_ALL, &IID_MMDevEnum, (void **)&g_en))) return 0;
    log_default("default at start");
    IMMDeviceEnumerator_RegisterEndpointNotificationCallback(g_en, &g_client);
    /* the mixer check, once the game's sound is open (it opens late when the TV is waited for) */
    for (int i = 0; i < 40 && !check_mixer(); i++) Sleep(5000);
    Sleep(INFINITE);
    return 0;
}

/* Times in these lines count from this call. */
void nfs_audio_watch_start(void) {
    g_t0 = GetTickCount64();
    CloseHandle(CreateThread(NULL, 0, watch, NULL, 0, NULL));
}

/* The time base the sound lines share (for the DirectSound lines). */
double nfs_audio_watch_secs(void) { return g_t0 ? (GetTickCount64() - g_t0) / 1000.0 : 0; }
