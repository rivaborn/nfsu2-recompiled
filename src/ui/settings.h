/* settings.h - the host's settings (the menu's rows), kept in settings.ini beside the exe.
 *
 * An environment variable that names a setting wins over the file for that run, and the menu shows
 * that row greyed out (the launchers' and the stream's switches: LARECOMP_HIDE_CURSOR=0 and so on).
 * The file keeps the player's own choice. */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif

enum {
    SET_SHOW_FPS,        /* the frame rate and HDR state in the top right corner (rule 9) */
    SET_PAD_BY_LABEL,    /* face buttons by their labels (a Switch controller's A is A) or by position */
    SET_DEADZONE,        /* stick dead zone, percent */
    SET_KEEP_RUNNING,    /* the game keeps running, with its controller and sound, when another window has the focus (rule 12) */
    SET_HIDE_POINTER,    /* no mouse pointer over the game (rule 10) */
    SET_GUIDE_BLOCK,     /* the Xbox / PS / Home button only opens our menu (rule 8) */
    SET_START_SCREEN,    /* the start screen before the game (rule 6) */
    SET_MENU_TIP_SEEN,   /* (the start screen's first PLAY told how to open the menu) */
    SET_COUNT
};

int nfs_setting(int id);                  /* the value in effect */
int nfs_setting_forced(int id);           /* set by an environment variable this run (the menu greys it out) */
const char *nfs_setting_env(int id);      /* that variable's name */
void nfs_setting_set(int id, int value);  /* changes it (not when forced) and applies it at once */
void nfs_settings_load(void);             /* at the start, before the controllers and the window */
void nfs_settings_save(void);

#ifdef __cplusplus
}
#endif
