/*
 * nfs_stream.h - Stream to TV through MyScreen (Sunshine + Moonlight).
 *
 * Turned on by --tv or LARECOMP_STREAM=1 (the "Stream ... to TV" launchers);
 * LARECOMP_STREAM_BLANK=1 also blacks out this PC's screens while the game is
 * on the TV. The workspace's other recompilers use the same variables
 * (coding_workflow knowledge/general/08-hdr-output.md).
 */
#ifndef NFS_STREAM_H
#define NFS_STREAM_H

/* Ask MyScreen for the stream. wait: block (at most 50 s) for the TV to
 * connect, so the game's window opens on the display Sunshine captures (no
 * start screen); else return at once (the start screen shows meanwhile and
 * waits only if PLAY comes first: nfs_stream_starting). Does nothing unless
 * streaming was asked for. Call once, before the game starts. */
void nfs_stream_begin(int requested, int wait);

/* The stream was asked for and MyScreen has not answered yet (TV not connected,
 * not given up). */
int nfs_stream_starting(void);

/* Streaming wanted (the launcher asked for it), whether or not the TV is on. */
int nfs_stream_wanted(void);

/* The game is on the TV now. */
int nfs_stream_active(void);

/* The game's window (class GameFrame), once it exists: placed borderless on
 * the main display while streaming, and again when the TV connects later. */
void nfs_stream_set_window(void *hwnd);

/* Fill *x,*y,*w,*h with the main display's rectangle (the one Sunshine
 * captures). */
void nfs_stream_main_display(int *x, int *y, int *w, int *h);

/* End the blanking, and the stream if the game started it. Safe to call more
 * than once; called on the guest's ExitProcess and when the entry returns. */
void nfs_stream_end(void);

#endif
