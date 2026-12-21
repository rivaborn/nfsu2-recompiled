/*
 * settings.c - the host's settings: settings.ini beside the exe (one "name = value" a line), and the
 * environment variables that win over it for a run. See settings.h.
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "settings.h"
#include "nfs_log.h"

static const struct {
    const char *name;   /* in the file */
    int def, lo, hi;
    const char *env;    /* the variable that wins over the file ("" none) */
    int env_inverted;   /* the variable says the opposite (NFSU2_PAD_POSITIONAL=1: not by label) */
} k_set[SET_COUNT] = {
    [SET_SHOW_FPS]      = { "show_fps", 1, 0, 1, "NFSU2_SHOW_FPS", 0 },
    [SET_PAD_BY_LABEL]  = { "face_buttons_by_label", 1, 0, 1, "NFSU2_PAD_POSITIONAL", 1 },
    [SET_DEADZONE]      = { "stick_deadzone", 15, 0, 50, "NFSU2_PAD_DEADZONE", 0 },
    [SET_KEEP_RUNNING]  = { "keep_running_in_background", 1, 0, 1, "NFSU2_BACKGROUND", 0 },
    [SET_HIDE_POINTER]  = { "hide_pointer", 1, 0, 1, "LARECOMP_HIDE_CURSOR", 0 },
    [SET_GUIDE_BLOCK]   = { "guide_button_only_for_the_game", 1, 0, 1, "LARECOMP_GUIDE_BLOCK", 0 },
    [SET_START_SCREEN]  = { "start_screen", 1, 0, 1, "NFSU2_START_SCREEN", 0 },
    [SET_MENU_TIP_SEEN] = { "menu_tip_seen", 0, 0, 1, "", 0 },
};

static int g_file[SET_COUNT], g_value[SET_COUNT], g_forced[SET_COUNT];

int nfs_setting(int id) { return id >= 0 && id < SET_COUNT ? g_value[id] : 0; }
int nfs_setting_forced(int id) { return id >= 0 && id < SET_COUNT && g_forced[id]; }
const char *nfs_setting_env(int id) { return id >= 0 && id < SET_COUNT ? k_set[id].env : ""; }

static void path(char *out, size_t n) {
    char exe[MAX_PATH];
    DWORD len = GetModuleFileNameA(NULL, exe, MAX_PATH);
    while (len && exe[len - 1] != '\\') len--;
    exe[len] = 0;
    snprintf(out, n, "%ssettings.ini", exe);
}

static int clampv(int id, int v) { return v < k_set[id].lo ? k_set[id].lo : v > k_set[id].hi ? k_set[id].hi : v; }

/* what the settings drive elsewhere, applied at the start and whenever one changes */
static void apply(int id) {
    extern void nfs_pad_set_positional(int), nfs_pad_set_deadzone(int);
    if (id == SET_PAD_BY_LABEL) nfs_pad_set_positional(!g_value[id]);
    if (id == SET_DEADZONE) nfs_pad_set_deadzone(g_value[id]);
}

void nfs_settings_load(void) {
    char p[MAX_PATH];
    path(p, sizeof p);
    for (int i = 0; i < SET_COUNT; i++) g_file[i] = k_set[i].def;
    FILE *f = fopen(p, "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof line, f)) {
            char name[96]; int v;
            if (sscanf(line, " %95[^= \t] = %d", name, &v) != 2) continue;
            for (int i = 0; i < SET_COUNT; i++)
                if (!strcmp(name, k_set[i].name)) g_file[i] = clampv(i, v);
        }
        fclose(f);
    }
    for (int i = 0; i < SET_COUNT; i++) {
        g_value[i] = g_file[i];
        const char *e = *k_set[i].env ? getenv(k_set[i].env) : NULL;
        if (e && *e) {
            int v = atoi(e);
            if (k_set[i].hi == 1) v = (v != 0) != (k_set[i].env_inverted != 0);
            g_value[i] = clampv(i, v);
            g_forced[i] = 1;
        }
        apply(i);
    }
    NFS_LOG(BOOT, "settings: %s%s; fps %d, face buttons by %s, dead zone %d %%, keep running %d, hide pointer %d, "
            "guide button for the game %d, start screen %d", p, f ? "" : " (not there yet: defaults)",
            g_value[SET_SHOW_FPS], g_value[SET_PAD_BY_LABEL] ? "label" : "position", g_value[SET_DEADZONE],
            g_value[SET_KEEP_RUNNING], g_value[SET_HIDE_POINTER], g_value[SET_GUIDE_BLOCK], g_value[SET_START_SCREEN]);
}

void nfs_settings_save(void) {
    char p[MAX_PATH], tmp[MAX_PATH + 8];
    path(p, sizeof p);
    snprintf(tmp, sizeof tmp, "%s.new", p);
    FILE *f = fopen(tmp, "w");
    if (!f) { NFS_LOG(BOOT, "settings: cannot write %s", tmp); return; }
    fprintf(f, "# NFSU2 Recompiled settings (the in-game menu writes this file; an environment variable wins for a run)\n");
    for (int i = 0; i < SET_COUNT; i++) fprintf(f, "%s = %d\n", k_set[i].name, g_file[i]);
    fclose(f);
    if (!MoveFileExA(tmp, p, MOVEFILE_REPLACE_EXISTING)) NFS_LOG(BOOT, "settings: cannot replace %s", p);
}

void nfs_setting_set(int id, int value) {
    if (id < 0 || id >= SET_COUNT || g_forced[id]) return;
    value = clampv(id, value);
    if (g_value[id] == value) return;
    g_value[id] = g_file[id] = value;
    apply(id);
    NFS_LOG(BOOT, "settings: %s = %d", k_set[id].name, value);
}
