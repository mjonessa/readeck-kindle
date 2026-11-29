/* Touch, page keys and power events -> gestures. RK_SCRIPT=<file> replays a script instead
 * (tap x y | hold x y | drag x0 y0 x1 y1 | swipe l|r|u|d [x y] | key fwd|back | sleep | wake | turn 0-3 | shot name | wait s) */
#ifndef RK_INPUT_H
#define RK_INPUT_H

#include <stdbool.h>

typedef enum {
	IN_NONE,
	IN_TAP,
	IN_HOLD,      /* finger held still ~0.6 s */
	IN_DRAG,      /* moved while held (after IN_HOLD) */
	IN_HOLD_END,  /* lifted after a hold */
	IN_SWIPE,     /* dx/dy set */
	IN_KEY_FWD,
	IN_KEY_BACK,
	IN_SLEEP,
	IN_WAKE,
	IN_TICK,      /* timeout elapsed */
	IN_FD,        /* an extra fd is readable (fd set) */
	IN_SHOT,      /* script: take a screenshot (name set) */
	IN_SYNC,      /* the background sync pipe is readable */
	IN_ORIENT,    /* the device was turned: x = physical turn (0 upright, 1 CW, 2 upside down, 3 CCW) */
	IN_QUIT,
} in_kind;

typedef struct {
	in_kind kind;
	int     x, y;   /* logical screen coordinates */
	int     dx, dy;
	int     fd;
	char    name[64];
} in_event;

int      input_open(void);
void     input_close(void);
void     input_set_geometry(int native_w, int native_h, int turn, bool swap_keys); /* turn: as G.turn */
void     input_watch_fd(int fd);  /* -1 clears */
void     input_watch_sync(int fd); /* background sync pipe, -1 clears; scripts wait for it to finish */
in_event input_wait(int timeout_ms); /* -1 = forever */
bool     input_scripted(void);
int      input_orientation(void); /* last physical turn the accelerometer reported, -1 if none/unknown */

#endif
