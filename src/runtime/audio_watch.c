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
#include <functiondiscoverykeys_devpkey.h>
#include <stdio.h>
#include "nfs_log.h"
#pragma comment(lib, "ole32.lib")

/* mmdeviceapi.h declares these without defining them in C */
static const CLSID CLSID_MMDevEnum = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const IID IID_MMDevEnum = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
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

static DWORD WINAPI watch(LPVOID p) {
    (void)p;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(CoCreateInstance(&CLSID_MMDevEnum, NULL, CLSCTX_ALL, &IID_MMDevEnum, (void **)&g_en))) return 0;
    log_default("default at start");
    IMMDeviceEnumerator_RegisterEndpointNotificationCallback(g_en, &g_client);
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
