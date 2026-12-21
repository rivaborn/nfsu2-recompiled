/* guide_block.h - the controller's Xbox / PS / Home button kept for the game (guide_block.c) */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
void guide_block_begin(void);  /* at start: recover a crashed run's change, start the watcher */
void guide_block_end(void);    /* every end of the run: Game Bar's setting put back */
void guide_block_press(void);  /* a Guide / PS press SDL saw */
#ifdef __cplusplus
}
#endif
