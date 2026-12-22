// menu.cpp - the host's overlay (Dear ImGui on the game's own Direct3D 9 device): the frame rate in the top right corner,
// our in-game menu, and the start screen before the game (the game template's rules 6 and 9).
//
// The look and the option rows are nxrecomp's (runtime/ui/menu.mm, launcher.mm, option_rows.mm, 50609aa): the menu's
// gold and green, Baloo 2 SemiBold, two panes - rows on the left, the selected row's description on the right.
//
// In game: src/runtime/d3d9_trace.c hooks IDirect3DDevice9::Present (a vtable slot: lifted and native code alike) and
// calls nfs_overlay_present. The frame rate is drawn into the game's frame before it is presented. The menu opens with
// the controller's Xbox / PS / Home button, Back + Start (- and + on a Switch controller), or F1 (Esc stays the game's:
// it is its own Back and Pause). While it is open the game is frozen: its thread stays here, in its own Present,
// which presents the game's last frame (copied when the menu opened) with the menu over it, pumps the window's
// messages (none reach the game's own window procedure meanwhile), and mutes the game's sound. Closing the menu goes
// back to the game where it stopped; keys pressed in the menu are dropped (dinput_trace.c), and the controller reaches
// the game again once every button is let go (sdl_pad.c).
//
// Start screen: before the game boots, our own window and Direct3D 9 device on the display the game will use (the
// TV's when streaming): PLAY, SETTINGS (the in-game menu's tabs), QUIT. Off in Advanced > Start screen, or with
// --play / NFSU2_START_SCREEN=0. Scripted runs (NFSU2_TAP, NFSU2_BACKGROUND=1) skip it.
//
// Tests: NFSU2_MENU_OPEN=<frames> opens the menu after that many game frames; NFSU2_MENU_CLOSE=<frames> closes it that
// many frames later; NFSU2_MENU_SHOT=<path> saves the first menu frame as a .bmp (D3DXSaveSurface needs no D3DX here:
// the back buffer is read with GetRenderTargetData and written by hand).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d9.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"
#include "backends/imgui_impl_dx9.h"
#include "option_rows.h"
#include "settings.h"

extern "C" {
#include "nfs_log.h"
#include "guide_block.h"
int nfs_pad_menu_state(uint32_t *buttons, int *lx, int *ly, char (*names)[48], int max);
void nfs_pad_hold_until_release(void);
void nfs_pad_set_menu_open(int open);
int nfs_stream_wanted(void);
int nfs_stream_active(void);
int nfs_stream_starting(void);
void nfs_stream_end(void);
void nfs_stream_main_display(int *x, int *y, int *w, int *h);
void nfs_dinput_menu(int open);   // dinput_trace.c: the mouse let go while open, keys dropped after
}

typedef HRESULT(__stdcall *present_fn)(IDirect3DDevice9 *, const RECT *, const RECT *, HWND, const RGNDATA *);

// ------------------------------------------------------------------ the pad's bits (sdl_pad.c snap_t.buttons)
enum { P_A = 1 << 0, P_B = 1 << 1, P_X = 1 << 2, P_Y = 1 << 3, P_LB = 1 << 4, P_RB = 1 << 5, P_BACK = 1 << 6,
       P_START = 1 << 7, P_UP = 1 << 10, P_DOWN = 1 << 11, P_LEFT = 1 << 12, P_RIGHT = 1 << 13, P_GUIDE = 1 << 14 };

// ------------------------------------------------------------------ input queued from window procedures
struct QEvent { int kind; ImGuiKey key; bool down; float x, y; int button; };  // kind 0 key, 1 mouse pos, 2 button, 3 wheel
static CRITICAL_SECTION g_q_lock;
static std::vector<QEvent> g_q;
static volatile LONG g_toggle_req;  // F1 in the game's window: open / close at the next frame

static void qpush(const QEvent &e) {
    EnterCriticalSection(&g_q_lock);
    g_q.push_back(e);
    LeaveCriticalSection(&g_q_lock);
}

static ImGuiKey key_from_vk(WPARAM vk) {
    switch (vk) {
    case VK_UP: return ImGuiKey_UpArrow;
    case VK_DOWN: return ImGuiKey_DownArrow;
    case VK_LEFT: return ImGuiKey_LeftArrow;
    case VK_RIGHT: return ImGuiKey_RightArrow;
    case VK_RETURN: return ImGuiKey_Enter;
    case VK_SPACE: return ImGuiKey_Space;
    case VK_TAB: return ImGuiKey_Tab;
    case VK_ESCAPE: return ImGuiKey_Escape;
    case VK_SHIFT: return ImGuiKey_LeftShift;
    case 'Q': return ImGuiKey_Q;  // previous tab
    case 'E': return ImGuiKey_E;  // next tab
    default: return ImGuiKey_None;
    }
}

// mouse and keys for ImGui; mx, my scale client to back-buffer coordinates. Returns true when it took the message.
static bool ui_input_message(UINT m, WPARAM w, LPARAM l, float sx, float sy) {
    switch (m) {
    case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP: {
        ImGuiKey k = key_from_vk(w);
        if (k != ImGuiKey_None) qpush({0, k, m == WM_KEYDOWN || m == WM_SYSKEYDOWN, 0, 0, 0});
        return true;
    }
    case WM_MOUSEMOVE: qpush({1, ImGuiKey_None, false, (float)(short)LOWORD(l) * sx, (float)(short)HIWORD(l) * sy, 0}); return true;
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: qpush({2, ImGuiKey_None, m == WM_LBUTTONDOWN, 0, 0, 0}); return true;
    case WM_RBUTTONDOWN: case WM_RBUTTONUP: qpush({2, ImGuiKey_None, m == WM_RBUTTONDOWN, 0, 0, 1}); return true;
    case WM_MOUSEWHEEL: qpush({3, ImGuiKey_None, false, 0, (float)GET_WHEEL_DELTA_WPARAM(w) / WHEEL_DELTA, 0}); return true;
    case WM_CHAR: case WM_SYSCHAR: case WM_LBUTTONDBLCLK: case WM_RBUTTONDBLCLK: case WM_MBUTTONDOWN: case WM_MBUTTONUP:
        return true;
    }
    return false;
}

// ------------------------------------------------------------------ ImGui: context, fonts, style
static bool g_ctx_ready;
static ImFont *g_font, *g_menu_font, *g_menu_font_big, *g_title_font;

static void style_init(void) {  // (nxrecomp menu.mm style_init)
    ImGuiStyle &s = ImGui::GetStyle();
    s = ImGuiStyle();
    ImGui::StyleColorsDark();
    s.WindowRounding = 14; s.FrameRounding = 8; s.GrabRounding = 8; s.TabRounding = 8; s.ChildRounding = 10;
    s.WindowPadding = ImVec2(28, 24); s.FramePadding = ImVec2(14, 8); s.ItemSpacing = ImVec2(14, 12);
    s.WindowBorderSize = 0; s.ScrollbarSize = 18;
    ImVec4 *c = s.Colors;
    ImVec4 gold(0.93f, 0.76f, 0.33f, 1), gold_dim(0.62f, 0.49f, 0.20f, 1), green(0.15f, 0.36f, 0.25f, 1);
    c[ImGuiCol_WindowBg] = ImVec4(0.06f, 0.09f, 0.08f, 0.94f);
    c[ImGuiCol_ChildBg] = ImVec4(0.09f, 0.13f, 0.11f, 0.85f);
    c[ImGuiCol_PopupBg] = ImVec4(0.07f, 0.10f, 0.09f, 0.98f);
    c[ImGuiCol_Text] = ImVec4(0.96f, 0.94f, 0.88f, 1);
    c[ImGuiCol_TextDisabled] = ImVec4(0.62f, 0.64f, 0.58f, 1);
    c[ImGuiCol_FrameBg] = ImVec4(0.13f, 0.19f, 0.16f, 1);
    c[ImGuiCol_FrameBgHovered] = green;
    c[ImGuiCol_FrameBgActive] = ImVec4(0.19f, 0.45f, 0.31f, 1);
    c[ImGuiCol_Button] = ImVec4(0.14f, 0.22f, 0.18f, 1);
    c[ImGuiCol_ButtonHovered] = green;
    c[ImGuiCol_ButtonActive] = ImVec4(0.21f, 0.50f, 0.34f, 1);
    c[ImGuiCol_Header] = green;
    c[ImGuiCol_HeaderHovered] = ImVec4(0.19f, 0.45f, 0.31f, 1);
    c[ImGuiCol_HeaderActive] = ImVec4(0.21f, 0.50f, 0.34f, 1);
    c[ImGuiCol_Tab] = ImVec4(0.12f, 0.18f, 0.15f, 1);
    c[ImGuiCol_TabHovered] = green;
    c[ImGuiCol_TabSelected] = ImVec4(0.21f, 0.44f, 0.31f, 1);
    c[ImGuiCol_TabSelectedOverline] = gold;
    c[ImGuiCol_CheckMark] = gold;
    c[ImGuiCol_SliderGrab] = gold_dim;
    c[ImGuiCol_SliderGrabActive] = gold;
    c[ImGuiCol_NavCursor] = gold;
    c[ImGuiCol_Separator] = ImVec4(0.30f, 0.36f, 0.30f, 1);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_WindowBg];
}

static bool file_exists(const char *p) { return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES; }

static void ui_context(void) {
    if (g_ctx_ready) return;
    g_ctx_ready = true;
    InitializeCriticalSection(&g_q_lock);
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    io.IniFilename = NULL;
    io.LogFilename = NULL;
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    if (file_exists("C:/Windows/Fonts/segoeui.ttf")) g_font = io.Fonts->AddFontFromFileTTF("C:/Windows/Fonts/segoeui.ttf", 34, &cfg);
    char exe[MAX_PATH], baloo[MAX_PATH + 64];
    DWORD n = GetModuleFileNameA(NULL, exe, MAX_PATH);
    while (n && exe[n - 1] != '\\') n--;
    exe[n] = 0;
    snprintf(baloo, sizeof baloo, "%sfonts\\Baloo2-SemiBold.ttf", exe);
    if (file_exists(baloo)) {
        g_menu_font = io.Fonts->AddFontFromFileTTF(baloo, 39, &cfg);
        g_menu_font_big = io.Fonts->AddFontFromFileTTF(baloo, 72, &cfg);
        g_title_font = io.Fonts->AddFontFromFileTTF(baloo, 112, &cfg);
    } else {
        NFS_LOG(BOOT, "menu: no %s: the menu uses Segoe UI", baloo);
    }
    if (!g_font) g_font = io.Fonts->AddFontDefault();
    if (!g_menu_font) g_menu_font = g_font;
    if (!g_menu_font_big) g_menu_font_big = g_menu_font;
    if (!g_title_font) g_title_font = g_menu_font_big;
    style_init();
}

// one frame's input: the queued window messages and the controllers (merged, sdl_pad.c). Returns the pad's buttons.
static uint32_t g_pad_prev;
static char g_pad_names[8][48];
static int g_pad_count;
// nfs_pad_menu_state, plus the test presses of NFSU2_MENU_PAD (both the closed menu's check and our screens read it)
static int menu_pad_state(uint32_t *buttons, int *lx, int *ly, char (*names)[48], int max) {
    int count = nfs_pad_menu_state(buttons, lx, ly, names, max);
    // (test: NFSU2_MENU_PAD=<button>@<ms>,... holds a pad button for 150 ms, ms from the first read; buttons a b x y
    // lb rb back start up down left right guide)
    static const char *e = getenv("NFSU2_MENU_PAD");
    static DWORD t0;
    static uint32_t logged;
    if (!e || !*e) return count;
    if (!t0) t0 = GetTickCount();
    static const struct { const char *name; uint32_t bit; } keys[] = {
        {"a", P_A}, {"b", P_B}, {"x", P_X}, {"y", P_Y}, {"lb", P_LB}, {"rb", P_RB}, {"back", P_BACK},
        {"start", P_START}, {"up", P_UP}, {"down", P_DOWN}, {"left", P_LEFT}, {"right", P_RIGHT}, {"guide", P_GUIDE}};
    DWORD now = GetTickCount() - t0;
    int idx = 0;
    for (const char *q = e; q && *q; idx++) {
        const char *at = strchr(q, '@');
        if (!at) break;
        DWORD ms = (DWORD)atoi(at + 1);
        for (const auto &k : keys)
            if ((size_t)(at - q) == strlen(k.name) && !_strnicmp(q, k.name, at - q) && now >= ms && now < ms + 150) {
                *buttons |= k.bit;
                if (idx < 32 && !(logged & (1u << idx))) {
                    logged |= 1u << idx;
                    ImGuiContext *g = ImGui::GetCurrentContext();
                    NFS_LOG(BOOT, "menu: (test) pad %s at %lu ms (nav id %08X in \"%s\", cursor %s, active id %08X, "
                            "A owner %08X)", k.name, (unsigned long)now, g ? g->NavId : 0,
                            g && g->NavWindow ? g->NavWindow->Name : "-", g && g->NavCursorVisible ? "shown" : "hidden",
                            g ? g->ActiveId : 0,
                            g ? ImGui::GetKeyOwnerData(g, ImGuiKey_GamepadFaceDown)->OwnerCurr : 0);
                }
            }
        q = strchr(at, ',');
        if (q) q++;
    }
    return count;
}

static uint32_t feed_input(ImGuiIO &io) {
    EnterCriticalSection(&g_q_lock);
    std::vector<QEvent> ev;
    ev.swap(g_q);
    LeaveCriticalSection(&g_q_lock);
    for (const QEvent &q : ev) {
        if (q.kind == 0) io.AddKeyEvent(q.key, q.down);
        else if (q.kind == 1) io.AddMousePosEvent(q.x, q.y);
        else if (q.kind == 2) io.AddMouseButtonEvent(q.button, q.down);
        else io.AddMouseWheelEvent(0, q.y);
    }
    uint32_t b = 0;
    int lx = 0, ly = 0;
    g_pad_count = menu_pad_state(&b, &lx, &ly, g_pad_names, 8);
    static const struct { uint32_t bit; ImGuiKey key; } map[] = {
        {P_A, ImGuiKey_GamepadFaceDown}, {P_B, ImGuiKey_GamepadFaceRight}, {P_X, ImGuiKey_GamepadFaceLeft},
        {P_Y, ImGuiKey_GamepadFaceUp}, {P_LB, ImGuiKey_GamepadL1}, {P_RB, ImGuiKey_GamepadR1},
        {P_BACK, ImGuiKey_GamepadBack}, {P_START, ImGuiKey_GamepadStart}, {P_UP, ImGuiKey_GamepadDpadUp},
        {P_DOWN, ImGuiKey_GamepadDpadDown}, {P_LEFT, ImGuiKey_GamepadDpadLeft}, {P_RIGHT, ImGuiKey_GamepadDpadRight}};
    for (const auto &m : map)
        if ((b ^ g_pad_prev) & m.bit) io.AddKeyEvent(m.key, (b & m.bit) != 0);
    float x = lx / 32767.0f, y = ly / 32767.0f;
    io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickLeft, x < -0.3f, x < -0.3f ? -x : 0);
    io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickRight, x > 0.3f, x > 0.3f ? x : 0);
    io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickUp, y < -0.3f, y < -0.3f ? -y : 0);
    io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickDown, y > 0.3f, y > 0.3f ? y : 0);
    return b;
}

static double now_s(void) {
    static LARGE_INTEGER f, t0;
    LARGE_INTEGER t;
    if (!f.QuadPart) { QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0); }
    QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - t0.QuadPart) / f.QuadPart;
}

static float begin_frame(float w, float h) {
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(w, h);
    static double last;
    double t = now_s();
    io.DeltaTime = last > 0 && t > last ? (float)(t - last) : 1.0f / 60;
    last = t;
    float scale = h / 1080.0f;
    if (scale < 0.45f) scale = 0.45f;
    io.FontGlobalScale = scale;
    static float style_scale = -1;
    if (fabsf(style_scale - scale) > 0.01f) {
        style_init();
        ImGui::GetStyle().ScaleAllSizes(scale);
        style_scale = scale;
    }
    return scale;
}

// ------------------------------------------------------------------ the menu's pages
static void setting_desc(int id, const char *desc, std::string &out) {
    out = desc;
    if (nfs_setting_forced(id)) out += std::string("\n\nSet by ") + nfs_setting_env(id) + " for this run.";
}

static void row_toggle(int id, const char *label, bool def, const char *desc) {
    std::string d;
    setting_desc(id, desc, d);
    if (nfs_setting_forced(id)) opt_disable_next();
    bool v = nfs_setting(id) != 0;
    if (opt_toggle(label, &v, def, d.c_str())) nfs_setting_set(id, v);
}

static void tab_controls(float scale) {
    opt_begin("##controls", scale);
    opt_section("Controllers");
    if (!g_pad_count)
        opt_action("No controller", "", "SDL3 reads no controller now (or SDL3.dll is missing beside the exe): the game "
                                        "reads its controllers through DirectInput alone. Connect one: it is found within "
                                        "a second.");
    for (int i = 0; i < g_pad_count; i++)
        opt_action(g_pad_names[i], "Connected",
                   "Read through SDL3 (any controller: Xbox, PlayStation, Switch Pro, Joy-Con), even over USB where "
                   "Windows alone reads nothing. Every connected controller drives player 1.\n\nWhat each button does is "
                   "the game's own setting: its Options > Controls.", false);
    opt_section("Buttons");
    {
        static const char *const names[] = {"By position", "By label"};
        std::string d;
        setting_desc(SET_PAD_BY_LABEL,
                     "By label: the button marked A is A, whatever the controller (on a Switch controller, the right-hand "
                     "one).\n\nBy position: the bottom button is A, as on an Xbox controller.", d);
        if (nfs_setting_forced(SET_PAD_BY_LABEL)) opt_disable_next();
        int v = nfs_setting(SET_PAD_BY_LABEL);
        if (opt_choice("Face buttons", &v, names, 2, 1, d.c_str())) nfs_setting_set(SET_PAD_BY_LABEL, v);
    }
    {
        std::string d;
        setting_desc(SET_DEADZONE,
                     "How far a stick moves before the game sees it. A stick at rest is rarely at the centre; with too "
                     "little, the car drifts or the camera creeps.", d);
        if (nfs_setting_forced(SET_DEADZONE)) opt_disable_next();
        int v = nfs_setting(SET_DEADZONE);
        if (opt_int("Stick dead zone", &v, 0, 50, 5, 15, "%d %%", d.c_str())) nfs_setting_set(SET_DEADZONE, v);
    }
    opt_action("Back / Start", "Menu Back / Select, Pause",
               "Back and Start (- and + on a Switch controller, Share and Options on a PlayStation one) are the game's "
               "Select and Start: in its menus Start chooses and Back goes back, in a race either one pauses. They act "
               "when let go; together they open this menu instead.");
    opt_section("This menu");
    opt_action("Open / close", "Xbox button, Back + Start, F1",
               "The controller's Xbox / PlayStation / Home button, or Back and Start together (- and + on a Switch "
               "controller), or F1 on the keyboard. B or Esc closes it.\n\nThe game waits while the menu is open.");
    opt_action("Tabs", "LB / RB, Q / E", "Switch between the menu's tabs.");
    opt_end();
}

static void tab_video(float scale) {
    opt_begin("##video", scale);
    opt_section("Display");
    row_toggle(SET_SHOW_FPS, "Show FPS", true,
               "Shows the frame rate in the top right corner, with the HDR state: green \"HDR Off\" (this game draws in "
               "standard dynamic range).");
    opt_disable_next();
    opt_action("HDR", "Off", "Need for Speed Underground 2 draws with Direct3D 9, in standard dynamic range: there is no "
                             "HDR picture to send.");
    opt_disable_next();
    opt_action("Stream to TV", nfs_stream_active() ? "Streaming" : nfs_stream_wanted() ? "Starting" : "Off",
               "Start the game with the \"Stream NFSU2 to TV\" launcher to play it on the TV (MyScreen, Sunshine and "
               "Moonlight). The PC stays usable meanwhile; quitting the game ends the stream.");
    opt_end();
}

static void tab_advanced(float scale) {
    opt_begin("##advanced", scale);
    opt_section("While the game runs");
    row_toggle(SET_KEEP_RUNNING, "Keep running in the background", true,
               "The game keeps running, with its sound and the controller, when you click into another window: it "
               "doesn't pause. Keyboard and mouse go to the window you're in; the controller stays with the game.");
    row_toggle(SET_HIDE_POINTER, "Hide the mouse pointer", true,
               "No mouse pointer over the game's picture. It shows again when it leaves the game's window, and while "
               "this menu is open.");
    row_toggle(SET_GUIDE_BLOCK, "Xbox button only for the game", true,
               "The controller's Xbox / PlayStation / Home button opens this menu and nothing else: Windows' Game Bar "
               "and Steam don't take it while the game runs (Game Bar's own setting is put back when the game ends).");
    opt_section("Starting");
    row_toggle(SET_START_SCREEN, "Start screen", true,
               "Shows the start screen (PLAY, SETTINGS, QUIT) before the game. Off: the game starts at once.");
    opt_end();
}

static void quit_now(void) {
    NFS_LOG(BOOT, "menu: Quit to Desktop");
    nfs_settings_save();
    nfs_stream_end();
    guide_block_end();
    nfs_log_flush();
    ExitProcess(0);
}

static void tab_quit(float scale) {
    static bool ask;
    // (the rows change under the selection: it moves to the new first row, "Yes" or "Quit to Desktop", or A would
    // select nothing until a D-pad move)
    if (ask && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
        ask = false, opt_focus_first_next();
    const char *d = "Closes the game. Progress since the game last saved is lost (it saves after each race).";
    opt_begin("##quit", scale);
    opt_section("Quit");
    if (!ask) {
        if (opt_action("Quit to Desktop", "", d)) ask = true, opt_focus_first_next();
    } else {
        if (opt_action("Yes, quit to Desktop", "", d)) quit_now();
        if (opt_action("Cancel", "", "Back to the menu.")) ask = false, opt_focus_first_next();
    }
    opt_end();
}

// tabs (nxrecomp menu.mm tabs_body, shortened): LB / RB (Q / E) switch, the cursor starts on the first tab
static int g_tab, g_tab_request = -1, g_focus_tab = -1, g_focus_frames;
static void tabs_body(float scale, bool in_game) {
    struct Tab { const char *name; void (*draw)(float); };
    Tab tabs[4] = {{"Controls", tab_controls}, {"Video", tab_video}, {"Advanced", tab_advanced}, {"Quit", tab_quit}};
    int ntabs = in_game ? 4 : 3;
    if (g_tab >= ntabs) g_tab = 0;
    bool any_popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
    static int focused_tab = -1;
    if (!any_popup) {
        int step = ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || ImGui::IsKeyPressed(ImGuiKey_E, false) ? 1
                 : ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || ImGui::IsKeyPressed(ImGuiKey_Q, false) ? -1 : 0;
        if (step) {
            g_tab_request = (g_tab + step + ntabs) % ntabs;
            if (focused_tab >= 0) g_focus_tab = g_tab_request, g_focus_frames = 0;
        }
    }
    bool down_from_tab = focused_tab >= 0 && ImGui::GetCurrentContext()->NavCursorVisible && !any_popup &&
                         (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadDown) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickDown) ||
                          ImGui::IsKeyPressed(ImGuiKey_DownArrow));
    opt_focus_first(down_from_tab);
    if (ImGui::BeginTabBar("##tabs", ImGuiTabBarFlags_NoTabListScrollingButtons)) {
        for (int k = 0; k < ntabs; k++) {
            ImGuiTabItemFlags f = g_tab_request == k ? ImGuiTabItemFlags_SetSelected : 0;
            char lbl[64];
            snprintf(lbl, sizeof lbl, "  %s  ", tabs[k].name);
            bool lit = focused_tab == k && ImGui::GetCurrentContext()->NavCursorVisible;
            ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
            if (lit) {
                ImGui::PushStyleColor(ImGuiCol_Tab, ImVec4(0.19f, 0.27f, 0.22f, 1));
                ImGui::PushStyleColor(ImGuiCol_TabHovered, ImVec4(0.19f, 0.27f, 0.22f, 1));
            }
            bool open = ImGui::BeginTabItem(lbl, NULL, f);
            ImGui::PopStyleColor(lit ? 3 : 1);
            if (g_focus_tab == k) {
                ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
                ImGui::SetNavCursorVisible(true);
                if (++g_focus_frames >= 4) g_focus_tab = -1, g_focus_frames = 0;
            }
            if (lit) {
                ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
                float h = 4 * scale > 2 ? 4 * scale : 2;
                ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(a.x + 2, b.y - h), ImVec2(b.x - 2, b.y), IM_COL32(236, 194, 84, 255));
            }
            if (ImGui::IsItemFocused()) focused_tab = k;
            else if (focused_tab == k) focused_tab = -1;
            if (open) {
                g_tab = k;
                ImGui::Spacing();
                ImGui::BeginChild("##page", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NavFlattened);
                tabs[k].draw(scale);
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
        }
        g_tab_request = -1;
        opt_focus_first(false);
        ImGui::EndTabBar();
    }
}

// the Settings window (in game, and the start screen's SETTINGS); returns true when B / Esc / the X asks to close it
static bool settings_window(float scale, bool in_game, ImVec2 ds) {
    float w = fminf(ds.x * 0.9f, 1500 * scale), h = ds.y - 2 * 18 * scale;
    ImGui::SetNextWindowPos(ImVec2(ds.x * 0.5f, ds.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);
    ImGui::Begin("##menu", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PushFont(g_menu_font);
    ImGui::PushFont(g_menu_font_big);
    ImGui::TextColored(ImVec4(0.93f, 0.76f, 0.33f, 1), "Settings");
    ImGui::PopFont();
    bool close;
    {   // a drawn X in the corner (nxrecomp's)
        float bx = 44 * scale;
        ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - bx);
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
        close = ImGui::InvisibleButton("##close", ImVec2(bx, bx), ImGuiButtonFlags_EnableNav);
        ImGui::PopStyleColor();
        bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
        ImU32 col = hot ? IM_COL32(236, 194, 84, 255) : IM_COL32(220, 216, 205, 255);
        float m = bx * 0.3f, t = (hot ? 3.0f : 2.4f) * scale * 1.5f;
        ImDrawList *dl = ImGui::GetWindowDrawList();
        if (hot) dl->AddRectFilled(p, ImVec2(p.x + bx, p.y + bx), IM_COL32(255, 255, 255, 20), 8 * scale);
        dl->AddLine(ImVec2(p.x + m, p.y + m), ImVec2(p.x + bx - m, p.y + bx - m), col, t);
        dl->AddLine(ImVec2(p.x + bx - m, p.y + m), ImVec2(p.x + m, p.y + bx - m), col, t);
    }
    bool any_popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
    tabs_body(scale, in_game);
    if (!any_popup && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
        (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
        close = true;
    ImGui::PopFont();
    ImGui::End();
    return close;
}

// ------------------------------------------------------------------ the frame rate (rule 9)
static double g_fps;
static void fps_tick(void) {
    static double t0;
    static int n;
    double t = now_s();
    if (!t0) t0 = t;
    n++;
    if (t - t0 >= 0.5) { g_fps = n / (t - t0); n = 0; t0 = t; }
}

static void draw_fps(float scale, ImVec2 ds) {
    if (!nfs_setting(SET_SHOW_FPS)) return;
    ImGui::SetNextWindowPos(ImVec2(ds.x - 16 * scale, 16 * scale), 0, ImVec2(1, 0));
    ImGui::SetNextWindowBgAlpha(0.5f);
    ImGui::Begin("##fps", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                                    ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::PushFont(g_font);
    ImGui::Text("%.0f fps  %.1f ms", g_fps, g_fps > 0 ? 1000.0 / g_fps : 0.0);
    // HDR: this game draws in standard range, so the state is always "HDR Off", in green (HDR is off and nothing is
    // wrong). The template's red "HDR On" (on, but not real HDR) cannot happen here.
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.30f, 0.80f, 0.35f, 1), "  HDR Off");
    ImGui::PopFont();
    ImGui::End();
}

// ------------------------------------------------------------------ the game's sound, muted while the menu is open
static DWORD WINAPI mute_thread(void *arg) {
    BOOL mute = (BOOL)(INT_PTR)arg;
    HRESULT ci = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IMMDeviceEnumerator *en = NULL;
    IMMDevice *dev = NULL;
    IAudioSessionManager *mgr = NULL;
    ISimpleAudioVolume *vol = NULL;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void **)&en);
    if (SUCCEEDED(hr)) hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
    if (SUCCEEDED(hr)) hr = dev->Activate(__uuidof(IAudioSessionManager), CLSCTX_ALL, NULL, (void **)&mgr);
    if (SUCCEEDED(hr)) hr = mgr->GetSimpleAudioVolume(NULL, FALSE, &vol);   // (this process's default session: DirectSound's)
    if (SUCCEEDED(hr)) hr = vol->SetMute(mute, NULL);
    if (FAILED(hr)) NFS_LOG(BOOT, "menu: could not %s the game's sound: %08lX", mute ? "mute" : "unmute", (unsigned long)hr);
    if (vol) vol->Release();
    if (mgr) mgr->Release();
    if (dev) dev->Release();
    if (en) en->Release();
    if (SUCCEEDED(ci)) CoUninitialize();
    return 0;
}
static void mute_game(bool on) {
    HANDLE t = CreateThread(NULL, 0, mute_thread, (void *)(INT_PTR)on, 0, NULL);
    if (t) { WaitForSingleObject(t, 2000); CloseHandle(t); }
}

// ------------------------------------------------------------------ in game
static IDirect3DDevice9 *g_dev;          // the device the DX9 backend is bound to
static IDirect3DTexture9 *g_snap;        // the game's frame when the menu opened
static UINT g_snap_w, g_snap_h;
static volatile LONG g_open;
static HWND g_game_hwnd;
static float g_mouse_sx = 1, g_mouse_sy = 1;   // client to back-buffer

extern "C" int nfs_menu_is_open(void) { return g_open != 0; }

static void bind_device(IDirect3DDevice9 *dev) {
    if (g_dev == dev) return;
    ui_context();
    if (g_dev) { ImGui_ImplDX9_Shutdown(); g_dev = NULL; }
    if (g_snap) { g_snap->Release(); g_snap = NULL; }
    if (ImGui_ImplDX9_Init(dev)) g_dev = dev;
    D3DDEVICE_CREATION_PARAMETERS cp;
    if (SUCCEEDED(dev->GetCreationParameters(&cp))) g_game_hwnd = cp.hFocusWindow;
    NFS_LOG(BOOT, "menu: overlay on device %p (window %p)", dev, g_game_hwnd);
}

// IDirect3DDevice9::Reset: the backend's and our D3DPOOL_DEFAULT objects go before, come back after
extern "C" void nfs_overlay_reset(int before) {
    if (!g_dev) return;
    if (before) {
        ImGui_ImplDX9_InvalidateDeviceObjects();
        if (g_snap) { g_snap->Release(); g_snap = NULL; }
    } else {
        ImGui_ImplDX9_CreateDeviceObjects();
    }
}

// draws this frame's ImGui output into the back buffer
static void render_into_backbuffer(IDirect3DDevice9 *dev) {
    IDirect3DSurface9 *bb = NULL, *rt = NULL;
    D3DVIEWPORT9 vp;
    dev->GetViewport(&vp);
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return;
    dev->GetRenderTarget(0, &rt);
    if (rt != bb) dev->SetRenderTarget(0, bb);
    if (SUCCEEDED(dev->BeginScene())) {
        ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
        dev->EndScene();
    }
    if (rt != bb) dev->SetRenderTarget(0, rt);
    dev->SetViewport(&vp);
    if (rt) rt->Release();
    bb->Release();
}

static void take_snapshot(IDirect3DDevice9 *dev, UINT w, UINT h, D3DFORMAT fmt) {
    if (g_snap && (g_snap_w != w || g_snap_h != h)) { g_snap->Release(); g_snap = NULL; }
    if (!g_snap && FAILED(dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, &g_snap, NULL))) {
        NFS_LOG(BOOT, "menu: no copy of the game's frame (CreateTexture failed): the menu shows on a plain background");
        g_snap = NULL;
        return;
    }
    g_snap_w = w, g_snap_h = h;
    IDirect3DSurface9 *bb = NULL, *s = NULL;
    if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && SUCCEEDED(g_snap->GetSurfaceLevel(0, &s)))
        if (FAILED(dev->StretchRect(bb, NULL, s, NULL, D3DTEXF_NONE))) NFS_LOG(BOOT, "menu: StretchRect of the game's frame failed");
    if (s) s->Release();
    if (bb) bb->Release();
}

// a test's picture of the menu: the back buffer as a 32-bit .bmp
static void save_backbuffer_bmp(IDirect3DDevice9 *dev, const char *path) {
    IDirect3DSurface9 *bb = NULL, *sys = NULL, *plain = NULL;
    D3DSURFACE_DESC d;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return;
    bb->GetDesc(&d);
    // (a multisampled back buffer is resolved into a plain render target first: GetRenderTargetData reads no other)
    HRESULT hr = dev->CreateRenderTarget(d.Width, d.Height, d.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &plain, NULL);
    if (SUCCEEDED(hr)) hr = dev->StretchRect(bb, NULL, plain, NULL, D3DTEXF_NONE);
    if (SUCCEEDED(hr)) hr = dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, NULL);
    if (SUCCEEDED(hr)) hr = dev->GetRenderTargetData(plain, sys);
    if (FAILED(hr)) NFS_LOG(BOOT, "menu: no picture of the frame: %08lX", (unsigned long)hr);
    if (SUCCEEDED(hr)) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(sys->LockRect(&lr, NULL, D3DLOCK_READONLY))) {
            FILE *f = fopen(path, "wb");
            if (f) {
                BITMAPFILEHEADER fh = {0};
                BITMAPINFOHEADER ih = {0};
                ih.biSize = sizeof ih; ih.biWidth = d.Width; ih.biHeight = -(LONG)d.Height; ih.biPlanes = 1; ih.biBitCount = 32;
                fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = fh.bfOffBits + d.Width * d.Height * 4;
                fwrite(&fh, sizeof fh, 1, f);
                fwrite(&ih, sizeof ih, 1, f);
                for (UINT y = 0; y < d.Height; y++) fwrite((char *)lr.pBits + y * lr.Pitch, 4, d.Width, f);
                fclose(f);
                NFS_LOG(BOOT, "menu: picture saved to %s", path);
            }
            sys->UnlockRect();
        }
    }
    if (sys) sys->Release();
    if (plain) plain->Release();
    bb->Release();
}

// The start screen and the menu share one ImGui context, and each ends in the frame of the press that ends it (A on
// PLAY, B or the Home button here): ImGui never sees that button let go, so the next screen's first press of it is
// a "down" for a button already down, and does nothing (the first A in the menu after PLAY was lost). Every switch
// starts from no buttons held.
static void ui_clear_input(void) {
    if (!ImGui::GetCurrentContext()) return;
    ImGui::GetIO().ClearEventsQueue();
    ImGui::GetIO().ClearInputKeys();
}

static void set_open(bool open) {
    if (open == (g_open != 0)) return;
    InterlockedExchange(&g_open, open);
    ui_clear_input();
    nfs_pad_set_menu_open(open);
    NFS_LOG(BOOT, "menu: %s", open ? "opened (the game waits)" : "closed (back to the game)");
    nfs_dinput_menu(open);
    if (open) {
        static bool opened;
        g_focus_tab = opened ? g_tab : 0, g_focus_frames = 0;
        opened = true;
    } else {
        nfs_settings_save();
        nfs_pad_hold_until_release();
    }
}

// Back + Start together, or the Xbox / PS / Home button: open or close. Returns the buttons.
static bool pad_toggle(uint32_t b) {
    bool guide = (b & P_GUIDE) && !(g_pad_prev & P_GUIDE);
    bool chord = (b & P_BACK) && (b & P_START) && !((g_pad_prev & P_BACK) && (g_pad_prev & P_START));
    return guide || chord;
}

static int env_int(const char *n) { const char *e = getenv(n); return e && *e ? atoi(e) : 0; }

extern "C" HRESULT nfs_overlay_present(IDirect3DDevice9 *dev, present_fn orig, const RECT *src, const RECT *dst, HWND wnd,
                                       const RGNDATA *rgn) {
    static int off = -1;
    if (off < 0) { const char *e = getenv("NFSU2_OVERLAY"); off = e && *e == '0'; }
    if (off) return orig(dev, src, dst, wnd, rgn);
    static unsigned frames;
    frames++;
    fps_tick();
    bind_device(dev);
    if (!g_dev) return orig(dev, src, dst, wnd, rgn);
    static int test_open = env_int("NFSU2_MENU_OPEN"), test_close = env_int("NFSU2_MENU_CLOSE");
    IDirect3DSurface9 *bb = NULL;
    D3DSURFACE_DESC bd = {};
    if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) { bb->GetDesc(&bd); bb->Release(); }
    if (g_game_hwnd) {
        RECT cr;
        GetClientRect(g_game_hwnd, &cr);
        if (cr.right > 0 && cr.bottom > 0) g_mouse_sx = (float)bd.Width / cr.right, g_mouse_sy = (float)bd.Height / cr.bottom;
    }
    // (the controller, Back + Start or Guide: polled here, every frame; F1: the window procedure's request)
    uint32_t b = 0;
    int lx, ly;
    menu_pad_state(&b, &lx, &ly, NULL, 0);
    bool toggle = pad_toggle(b) || InterlockedExchange(&g_toggle_req, 0) || (test_open && frames == (unsigned)test_open);
    g_pad_prev = b;
    if (toggle) set_open(true);
    {   // tests: NFSU2_SHOT_AT=ms[,ms...] saves the game's frame at those times as <NFSU2_SHOT_PREFIX><ms>.bmp
        static const char *at = getenv("NFSU2_SHOT_AT"), *prefix = getenv("NFSU2_SHOT_PREFIX");
        static double t0 = now_s();
        static int done;
        double ms = (now_s() - t0) * 1000;
        int i = 0;
        for (const char *e = at; e && *e; i++) {
            if (!(done & (1 << i)) && ms >= atoi(e)) {
                done |= 1 << i;
                char path[MAX_PATH];
                snprintf(path, sizeof path, "%s%d.bmp", prefix ? prefix : "shot_", atoi(e));
                save_backbuffer_bmp(dev, path);
            }
            e = strchr(e, ',');
            if (e) e++;
        }
    }
    if (!g_open) {
        if (nfs_setting(SET_SHOW_FPS) && bd.Width) {
            ImGuiIO &io = ImGui::GetIO();
            float scale = begin_frame((float)bd.Width, (float)bd.Height);
            EnterCriticalSection(&g_q_lock);
            g_q.clear();   // (nothing typed for the menu while it is closed)
            LeaveCriticalSection(&g_q_lock);
            (void)io;
            ImGui_ImplDX9_NewFrame();
            ImGui::NewFrame();
            draw_fps(scale, ImVec2((float)bd.Width, (float)bd.Height));
            ImGui::Render();
            render_into_backbuffer(dev);
        }
        return orig(dev, src, dst, wnd, rgn);
    }
    // ---- the menu: the game waits here, in its own Present
    take_snapshot(dev, bd.Width, bd.Height, bd.Format);
    mute_game(true);
    HRESULT hr = D3D_OK;
    unsigned menu_frames = 0;
    const char *shot = getenv("NFSU2_MENU_SHOT");
    int quit_code = -1;
    while (g_open) {
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) { quit_code = (int)m.wParam; set_open(false); break; }
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        if (!g_open) break;
        ImGuiIO &io = ImGui::GetIO();
        float scale = begin_frame((float)bd.Width, (float)bd.Height);
        uint32_t pb = feed_input(io);
        bool close_now = pad_toggle(pb) || InterlockedExchange(&g_toggle_req, 0) || (test_close && menu_frames == (unsigned)test_close);
        g_pad_prev = pb;
        ImGui_ImplDX9_NewFrame();
        ImGui::NewFrame();
        ImVec2 ds((float)bd.Width, (float)bd.Height);
        ImDrawList *bg = ImGui::GetBackgroundDrawList();
        if (g_snap) bg->AddImage((ImTextureID)(intptr_t)g_snap, ImVec2(0, 0), ds);
        else bg->AddRectFilled(ImVec2(0, 0), ds, IM_COL32(10, 14, 12, 255));
        bg->AddRectFilled(ImVec2(0, 0), ds, IM_COL32(0, 0, 0, 110));   // (the game dimmed behind the menu)
        if (settings_window(scale, true, ds)) close_now = true;
        draw_fps(scale, ds);   // (after the menu: on top of it)
        ImGui::Render();
        render_into_backbuffer(dev);
        if (shot && menu_frames == 20) save_backbuffer_bmp(dev, shot);
        {   // (test: NFSU2_MENU_SHOT_EVERY=<frames> with NFSU2_MENU_SHOT=<path>: also <path>_<frame>.bmp every n frames)
            static int every = env_int("NFSU2_MENU_SHOT_EVERY");
            if (shot && every > 0 && menu_frames % (unsigned)every == 0) {
                char f[MAX_PATH];
                snprintf(f, sizeof f, "%s_%04u.bmp", shot, menu_frames);
                save_backbuffer_bmp(dev, f);
            }
        }
        hr = orig(dev, NULL, NULL, NULL, NULL);
        menu_frames++;
        if (close_now) set_open(false);
        Sleep(15);
    }
    mute_game(false);
    if (quit_code >= 0) PostQuitMessage(quit_code);
    // the game's next frame is drawn over this one: the menu leaves nothing behind
    return hr;
}

// The game window's procedure, before the game's (d3d9_trace.c bg_wndproc): F1 opens / closes the menu; while it is open,
// every message is the menu's or Windows' default - the frozen game sees none of them. Returns true when it took one.
extern "C" int nfs_menu_wndproc(HWND h, UINT m, WPARAM w, LPARAM l, LRESULT *out) {
    if (!g_ctx_ready) return 0;
    if (m == WM_KEYDOWN && w == VK_F1 && !(l & (1 << 30))) { InterlockedExchange(&g_toggle_req, 1); *out = 0; return 1; }
    if (m == WM_KEYUP && w == VK_F1) { *out = 0; return 1; }
    if (!g_open) return 0;
    if (ui_input_message(m, w, l, g_mouse_sx, g_mouse_sy)) { *out = 0; return 1; }
    if (m == WM_SETCURSOR && LOWORD(l) == HTCLIENT) { SetCursor(LoadCursor(NULL, IDC_ARROW)); *out = TRUE; return 1; }
    if (m == WM_CLOSE) { *out = 0; return 1; }   // (the window's X while the game waits: the menu's Quit is the way out)
    *out = DefWindowProcW(h, m, w, l);
    return 1;
}

// ------------------------------------------------------------------ the start screen
static volatile LONG g_ss_quit;
static HWND g_ss_hold;              // the start screen's window, kept after PLAY until the game's window shows
static DWORD g_ss_hold_since;
extern "C" volatile LONG g_ss_handoff = 0;   // (1 meanwhile: guide_block.c does not lock the foreground)

static LRESULT CALLBACK ss_wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (h == g_ss_hold && h) {   // (held after PLAY: no input for the menu, no quitting)
        if (m == WM_CLOSE) return 0;
        if (m == WM_SETCURSOR) { SetCursor(NULL); return TRUE; }
        if ((m >= WM_KEYFIRST && m <= WM_KEYLAST) || (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST)) return 0;
        return DefWindowProcW(h, m, w, l);
    }
    if (ui_input_message(m, w, l, 1, 1)) return 0;
    if (m == WM_CLOSE) { InterlockedExchange(&g_ss_quit, 1); return 0; }
    if (m == WM_SETCURSOR && LOWORD(l) == HTCLIENT) { SetCursor(LoadCursor(NULL, IDC_ARROW)); return TRUE; }
    return DefWindowProcW(h, m, w, l);
}

// start-screen text: a soft shadow, then a top-to-bottom gradient (nxrecomp launcher.mm text_fx)
static void text_fx(ImDrawList *dl, ImFont *font, float size, ImVec2 p, ImU32 top, ImU32 bottom, const char *t, float shadow) {
    if (shadow > 0)
        for (float d : {shadow, shadow * 0.5f}) dl->AddText(font, size, ImVec2(p.x + d, p.y + d), IM_COL32(4, 8, 30, 110), t);
    int v0 = dl->VtxBuffer.Size;
    dl->AddText(font, size, p, top, t);
    if (top == bottom) return;
    float y0 = p.y + size * 0.2f, y1 = p.y + size * 0.85f;
    ImVec4 a = ImGui::ColorConvertU32ToFloat4(top), b = ImGui::ColorConvertU32ToFloat4(bottom);
    for (int i = v0; i < dl->VtxBuffer.Size; i++) {
        float f = (dl->VtxBuffer[i].pos.y - y0) / (y1 - y0);
        f = f < 0 ? 0 : f > 1 ? 1 : f;
        dl->VtxBuffer[i].col = ImGui::ColorConvertFloat4ToU32(ImVec4(a.x + (b.x - a.x) * f, a.y + (b.y - a.y) * f,
                                                                     a.z + (b.z - a.z) * f, a.w + (b.w - a.w) * f));
    }
}

// a start-screen item: the label, gold with a soft band when selected
static bool menu_item(const char *label, float s) {
    ImGui::PushFont(g_menu_font_big);
    ImVec2 at = ImGui::GetCursorScreenPos(), sz = ImGui::CalcTextSize(label);
    ImGui::PushID(label);
    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
    bool clicked = ImGui::InvisibleButton("##b", ImVec2(sz.x + 40 * s, sz.y + 6 * s), ImGuiButtonFlags_EnableNav);
    ImGui::PopStyleColor();
    bool hot = ImGui::IsItemFocused() || ImGui::IsItemHovered();
    ImGui::PopID();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    if (hot)
        dl->AddRectFilledMultiColor(ImVec2(at.x - 24 * s, at.y), ImVec2(at.x + sz.x + 140 * s, at.y + sz.y + 6 * s),
                                    IM_COL32(236, 194, 84, 70), IM_COL32(236, 194, 84, 0), IM_COL32(236, 194, 84, 0),
                                    IM_COL32(236, 194, 84, 70));
    float fs = ImGui::GetFontSize();
    text_fx(dl, ImGui::GetFont(), fs, ImVec2(at.x, at.y + 3 * s), hot ? IM_COL32(255, 232, 120, 255) : IM_COL32(240, 236, 224, 255),
            hot ? IM_COL32(255, 160, 60, 255) : IM_COL32(205, 205, 195, 255), label, 2 * s);
    ImGui::PopFont();
    return clicked;
}

// The first PLAY ever: where our menu is (it isn't obvious), OK starts the game
static bool menu_tip(float s, ImVec2 ds) {
    bool go = false;
    ImGui::SetNextWindowPos(ImVec2(ds.x * 0.5f, ds.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(fminf(ds.x * 0.8f, 900 * s), 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(36 * s, 28 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16 * s);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.03f, 0.04f, 0.05f, 0.94f));
    bool open = ImGui::BeginPopupModal("##menutip", NULL, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                                               ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    if (open) {
        ImGui::PushFont(g_menu_font);
        ImGui::PushTextWrapPos(0);
        ImGui::TextUnformatted("NFSU2 Recompiled has its own menu for settings, and to quit.");
        ImGui::Spacing();
        ImGui::TextUnformatted("Open it in the game with the controller's Xbox / PlayStation / Home button, or Back and "
                               "Start together (- and + on a Switch controller), or F1 on the keyboard.");
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0, 14 * s));
        ImGui::SetCursorPosX((ImGui::GetWindowWidth() - 180 * s) * 0.5f);
        ImGui::SetItemDefaultFocus();
        if (ImGui::Button("OK", ImVec2(180 * s, 56 * s)) || ImGui::IsKeyPressed(ImGuiKey_Enter) ||
            ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false)) {
            nfs_setting_set(SET_MENU_TIP_SEEN, 1);
            nfs_settings_save();
            ImGui::CloseCurrentPopup();
            go = true;
        }
        ImGui::PopFont();
        ImGui::EndPopup();
    }
    return go;
}

// Test (NFSU2_TEST_START_BEHIND=1): the game starts behind. A window of ours takes the front, locks it
// (LockSetForegroundWindow) and closes: the foreground is left with no window, and the game's window opens
// inactive, as when another app takes the focus while the game loads.
extern "C" void nfs_test_start_behind(void) {
    const char *e = getenv("NFSU2_TEST_START_BEHIND");
    if (!e || *e != '1') return;
    WNDCLASSW wc = {};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"NFSU2TestBehind";
    RegisterClassW(&wc);
    HWND h = CreateWindowExW(0, wc.lpszClassName, L"test", WS_POPUP | WS_VISIBLE, 0, 0, 640, 480, NULL, NULL, wc.hInstance, NULL);
    SetForegroundWindow(h);
    MSG m;
    for (int i = 0; i < 20; i++) {
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        Sleep(50);
    }
    LockSetForegroundWindow(LSFW_LOCK);
    DestroyWindow(h);
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    NFS_LOG(BOOT, "(test) NFSU2_TEST_START_BEHIND: the game starts with no window of ours in front");
}

// ---- the start screen's hand-over to the game window
static BOOL CALLBACK ss_find_game(HWND h, LPARAM lp) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId() || h == g_ss_hold || !IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
    RECT r;
    if (!GetWindowRect(h, &r) || (r.right - r.left) * (r.bottom - r.top) < 320 * 200) return TRUE;
    *(HWND *)lp = h;
    return FALSE;
}

// Called by the main thread while the game runs (main.c): once the game's window is showing, the start screen's
// window gives it the front and closes (after 60 s at most, whatever happened).
extern "C" void nfs_start_screen_handoff(void) {
    if (!g_ss_hold) return;
    HWND game = NULL;
    EnumWindows(ss_find_game, (LPARAM)&game);
    bool late = GetTickCount() - g_ss_hold_since > 60000;
    if (!game && !late) return;
    if (game) {
        LockSetForegroundWindow(LSFW_UNLOCK);
        AllowSetForegroundWindow(GetCurrentProcessId());
        SetForegroundWindow(game);
    }
    DestroyWindow(g_ss_hold);
    UnregisterClassW(L"NFSU2StartScreen", GetModuleHandleW(NULL));
    g_ss_hold = NULL;
    HWND fg = GetForegroundWindow();
    NFS_LOG(BOOT, "start screen: closed%s; the game window %s", game ? "" : " (no game window after 60 s)",
            game && fg == game ? "is in front" : "is NOT in front");
    InterlockedExchange(&g_ss_handoff, 0);
}

// Whether the start screen will show (skip: --play).
extern "C" int nfs_start_screen_shows(int skip) {
    const char *tap = getenv("NFSU2_TAP"), *bg = getenv("NFSU2_BACKGROUND");
    return !(skip || !nfs_setting(SET_START_SCREEN) || (tap && *tap) || (bg && *bg == '1'));
}

// Reset the start screen's device for a new size (the display changed: the TV connected and MyScreen made its
// virtual display the main one, or the device was lost). False: not yet (lost still), try again next frame.
static bool ss_reset(IDirect3DDevice9 *dev, D3DPRESENT_PARAMETERS &pp, int w, int h) {
    ImGui_ImplDX9_InvalidateDeviceObjects();
    pp.BackBufferWidth = w, pp.BackBufferHeight = h;
    HRESULT hr = dev->Reset(&pp);
    if (FAILED(hr)) return false;
    ImGui_ImplDX9_CreateDeviceObjects();
    return true;
}

// Before the game: returns when PLAY is chosen; QUIT ends the process. Shown unless switched off (see the top).
// While streaming it shows at once, on the main display, and follows that display when the TV connects (MyScreen
// then makes its virtual display the main one: another size); PLAY before the TV has connected waits for it (B or
// Esc: play on this screen).
extern "C" void nfs_start_screen(int skip) {
    if (!nfs_start_screen_shows(skip)) return;
    ui_context();
    int x, y, w, h;
    nfs_stream_main_display(&x, &y, &w, &h);   // (the main display, streaming or not)
    WNDCLASSW wc = {};
    wc.lpfnWndProc = ss_wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"NFSU2StartScreen";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon = LoadIcon(GetModuleHandleW(NULL), MAKEINTRESOURCE(1));
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"NFS Underground 2", WS_POPUP | WS_VISIBLE, x, y, w, h, NULL, NULL,
                                wc.hInstance, NULL);
    IDirect3D9 *d3d = hwnd ? Direct3DCreate9(D3D_SDK_VERSION) : NULL;
    IDirect3DDevice9 *dev = NULL;
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_UNKNOWN;
    pp.BackBufferWidth = w, pp.BackBufferHeight = h;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
    pp.hDeviceWindow = hwnd;
    if (d3d && FAILED(d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev)) &&
        FAILED(d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &dev)))
        dev = NULL;
    if (!dev || !ImGui_ImplDX9_Init(dev)) {
        NFS_LOG(BOOT, "start screen: no Direct3D device: the game starts at once");
        if (dev) dev->Release();
        if (d3d) d3d->Release();
        if (hwnd) DestroyWindow(hwnd);
        return;
    }
    SetForegroundWindow(hwnd);
    NFS_LOG(BOOT, "start screen: %dx%d at %d,%d", w, h, x, y);
    enum { MAIN, SETTINGS } page = MAIN;
    bool play = false, refocus_settings = false, first = true, wait_tv = false, need_reset = false;
    const char *shot = getenv("NFSU2_START_SHOT");
    int frames = 0;
    DWORD display_checked = 0;
    bool test_resized = false;
    {   // (a button already held, such as the Launcher's A that started the game, is not a press here)
        uint32_t held = 0; int lx, ly;
        nfs_pad_menu_state(&held, &lx, &ly, NULL, 0);
        g_pad_prev = held;
    }
    while (!play) {
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) InterlockedExchange(&g_ss_quit, 1);
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        if (g_ss_quit) break;
        // the main display changed (the TV connected: MyScreen's Stream layout, another size): follow it
        if (!test_resized && GetTickCount() - display_checked > 250) {
            display_checked = GetTickCount();
            int nx, ny, nw, nh;
            nfs_stream_main_display(&nx, &ny, &nw, &nh);
            if (nw > 0 && nh > 0 && (nx != x || ny != y || nw != w || nh != h)) {
                NFS_LOG(BOOT, "start screen: the main display is now %dx%d at %d,%d (was %dx%d): following it", nw, nh, nx,
                        ny, w, h);
                x = nx, y = ny, w = nw, h = nh;
                SetWindowPos(hwnd, HWND_TOP, x, y, w, h, SWP_SHOWWINDOW);
                need_reset = true;
            }
        }
        {   // (test: NFSU2_START_RESIZE=<frame>: as if the display became half its size then)
            static int at = -1;
            if (at < 0) { const char *e = getenv("NFSU2_START_RESIZE"); at = e && *e ? atoi(e) : 0; }
            if (at && frames == at) {
                w /= 2, h /= 2;
                SetWindowPos(hwnd, HWND_TOP, x, y, w, h, SWP_SHOWWINDOW);
                need_reset = true;
                test_resized = true;   // (no following the real display after this)
                NFS_LOG(BOOT, "start screen: (test) the display is now %dx%d", w, h);
            }
        }
        // a lost device (a display change loses it) is reset, or nothing would ever show again
        HRESULT coop = dev->TestCooperativeLevel();
        if (coop == D3DERR_DEVICENOTRESET) need_reset = true;
        if (coop == D3DERR_DEVICELOST) { Sleep(50); continue; }
        if (need_reset) {
            if (!ss_reset(dev, pp, w, h)) { Sleep(50); continue; }
            need_reset = false;
            NFS_LOG(BOOT, "start screen: Direct3D device reset for %dx%d", w, h);
        }
        ImGuiIO &io = ImGui::GetIO();
        begin_frame((float)w, (float)h);
        uint32_t prev = g_pad_prev;
        uint32_t pb = feed_input(io);
        g_pad_prev = pb;
        bool b_pressed = (pb & P_B) && !(prev & P_B);
        ImGui_ImplDX9_NewFrame();
        ImGui::NewFrame();
        ImVec2 ds((float)w, (float)h);
        float s = ds.y / 1080.0f;
        ImDrawList *bgl = ImGui::GetBackgroundDrawList();
        // (night city: deep blue to violet, the game's own colours, with the shadow banner of nxrecomp's start screen)
        bgl->AddRectFilledMultiColor(ImVec2(0, 0), ds, IM_COL32(26, 14, 46, 255), IM_COL32(66, 22, 70, 255),
                                     IM_COL32(18, 34, 60, 255), IM_COL32(8, 10, 22, 255));
        {
            const float stops[][2] = {{0.0f, 225}, {0.3f, 215}, {0.44f, 165}, {0.55f, 95}, {0.64f, 35}, {0.74f, 0}};
            for (int i = 0; i + 1 < (int)(sizeof stops / sizeof stops[0]); i++) {
                ImU32 a = IM_COL32(6, 8, 24, (int)stops[i][1]), b = IM_COL32(6, 8, 24, (int)stops[i + 1][1]);
                bgl->AddRectFilledMultiColor(ImVec2(ds.x * stops[i][0], 0), ImVec2(ds.x * stops[i + 1][0], ds.y), a, b, b, a);
            }
        }
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ds);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
        ImGui::Begin("##start", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                          ImGuiWindowFlags_NoBringToFrontOnFocus);
        ImGui::PopStyleColor();
        float x0 = 130 * s;
        if (page == MAIN) {
            ImDrawList *dl = ImGui::GetWindowDrawList();
            float ts = g_title_font->FontSize * s;
            text_fx(dl, g_title_font, ts, ImVec2(x0, 150 * s), IM_COL32(255, 232, 120, 255), IM_COL32(255, 120, 48, 255),
                    "Need for Speed", 3 * s);
            text_fx(dl, g_title_font, ts, ImVec2(x0, 150 * s + ts * 0.92f), IM_COL32(255, 232, 120, 255),
                    IM_COL32(255, 120, 48, 255), "Underground 2", 3 * s);
            text_fx(dl, g_menu_font, g_menu_font->FontSize * s, ImVec2(x0 + 6 * s, 150 * s + ts * 1.95f),
                    IM_COL32(190, 196, 220, 255), IM_COL32(190, 196, 220, 255), "Recompiled", 0);
            ImGui::SetCursorPos(ImVec2(x0, 560 * s));
            bool go = false;
            if (wait_tv) {
                // (PLAY came before the TV: the game starts once it connects, or here at once on B / Esc)
                ImGui::PushFont(g_menu_font);
                ImGui::TextColored(ImVec4(1.0f, 0.86f, 0.45f, 1), "Waiting for the TV to connect...");
                ImGui::PopFont();
                ImGui::SetCursorPosX(x0);
                ImGui::PushFont(g_font);
                ImGui::TextColored(ImVec4(0.78f, 0.80f, 0.86f, 1), "B or Esc: play on this screen now (the game moves to the TV when it connects)");
                ImGui::PopFont();
                if (!nfs_stream_starting() || b_pressed || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                    NFS_LOG(BOOT, "start screen: %s", nfs_stream_active() ? "the TV connected: the game starts"
                                                                          : "the game starts without the TV");
                    play = true;
                }
            } else {
                // (focus set from code must also show ImGui's nav cursor: A / Enter activate nothing while it is
                // hidden, and menu_item highlights the focused row anyway, so PLAY looked chosen and A did nothing
                // until a D-pad move showed the cursor)
                if (first || refocus_settings) {
                    if (!refocus_settings) ImGui::SetKeyboardFocusHere(), ImGui::SetNavCursorVisible(true);
                    first = false;
                }
                if (menu_item("PLAY", s)) {
                    if (!nfs_setting(SET_MENU_TIP_SEEN)) ImGui::OpenPopup("##menutip");
                    else go = true;
                }
                if (menu_tip(s, ds)) go = true;
                ImGui::SetCursorPosX(x0);
                if (refocus_settings) ImGui::SetKeyboardFocusHere(), ImGui::SetNavCursorVisible(true), refocus_settings = false;
                if (menu_item("SETTINGS", s)) { page = SETTINGS; g_focus_tab = 0, g_focus_frames = 0; }
                ImGui::SetCursorPosX(x0);
                if (menu_item("QUIT", s)) InterlockedExchange(&g_ss_quit, 1);
            }
            if (go) {
                if (nfs_stream_starting()) {
                    wait_tv = true;
                    NFS_LOG(BOOT, "start screen: PLAY before the TV connected: waiting for it (B / Esc: play here)");
                } else {
                    play = true;
                }
            }
            ImGui::PushFont(g_font);
            if (nfs_stream_wanted()) {   // (where the stream is)
                ImGui::SetCursorPos(ImVec2(x0, ds.y - 130 * s));
                if (nfs_stream_active()) ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.50f, 1), "On the TV");
                else if (nfs_stream_starting()) ImGui::TextColored(ImVec4(1.0f, 0.86f, 0.45f, 1), "Connecting to the TV...");
                else ImGui::TextColored(ImVec4(0.90f, 0.55f, 0.45f, 1), "Not on the TV: connect from the TV, the game follows");
            }
            ImGui::SetCursorPos(ImVec2(x0, ds.y - 90 * s));
            ImGui::TextColored(ImVec4(0.62f, 0.64f, 0.70f, 1), g_pad_count ? "%s" : "No controller: keyboard (arrows, Enter) or mouse",
                               g_pad_count ? g_pad_names[0] : "");
            ImGui::PopFont();
        } else {
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(0, 0), ds, IM_COL32(0, 0, 0, 110));
        }
        ImGui::End();
        if (page == SETTINGS && settings_window(s, false, ds)) {
            nfs_settings_save();
            page = MAIN, refocus_settings = true;
        }
        ImGui::Render();
        dev->Clear(0, NULL, D3DCLEAR_TARGET, D3DCOLOR_XRGB(8, 10, 22), 1.0f, 0);
        if (SUCCEEDED(dev->BeginScene())) {
            ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
            dev->EndScene();
        }
        if (++frames == 30 && shot) save_backbuffer_bmp(dev, shot);
        if (dev->Present(NULL, NULL, NULL, NULL) == D3DERR_DEVICELOST) Sleep(50);
    }
    ImGui_ImplDX9_Shutdown();
    // On PLAY the window stays up, last frame on screen, until the game's own window is showing
    // (nfs_start_screen_handoff): it hands the foreground straight to the game. Closed first, it would leave the
    // foreground with no window of ours, the game's window would open behind (Windows refuses a background process
    // the front), and the game's start-up crashes when it never becomes the active window (sub_0045A4E0).
    if (play) {
        dev->Clear(0, NULL, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);
        dev->Present(NULL, NULL, NULL, NULL);
    }
    dev->Release();
    d3d->Release();
    g_pad_prev = 0;
    if (play) {
        g_ss_hold = hwnd;
        g_ss_hold_since = GetTickCount();
        InterlockedExchange(&g_ss_handoff, 1);
    } else {
        DestroyWindow(hwnd);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
    }
    if (!play) {
        NFS_LOG(BOOT, "start screen: QUIT");
        nfs_settings_save();
        nfs_stream_end();
        guide_block_end();
        nfs_log_flush();
        ExitProcess(0);
    }
    ui_clear_input();               // (nor our menu's first A: ui_clear_input)
    nfs_pad_hold_until_release();   // (the A that chose PLAY doesn't reach the game's first screen)
    NFS_LOG(BOOT, "start screen: PLAY");
}
