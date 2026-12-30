#include "input.h"

#include <fbink.h>

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_DEV 8
#define HOLD_MS 600
#define SLOP 40

/* Oasis page keys (both orientations), plus generic PgUp/PgDn */
#define KEY_PG_BACK_A 104
#define KEY_PG_FWD_A 109
#define KEY_PG_BACK_B 193
#define KEY_PG_FWD_B 191

static struct pollfd pfd[MAX_DEV + 4];
static int           ndev;
static int           touch_fd = -1;
static int           max_x, max_y;
static bool          swap_xy, mirror_x, mirror_y;
static int           nat_w = 1264, nat_h = 1680, rot;
static bool          keys_swapped;
static bool          touch_log; /* RK_TOUCH_LOG=1: log every mapped touch (checking a new device) */
static FILE*         power;
static pid_t         power_pid = -1;
static int           extra_fd = -1;
static int           sync_fd  = -1;
static int           accel_fd = -1;
static int           accel_turn = -1;
static FILE*         script;

/* touch state */
static bool down, held, moved;
static int  rx, ry, x0, y0, lx, ly;
static long t_down;

/* What one read() brought from one device. An event we return ends the look through it, and the rest
 * waits here: a finger lifted while the screen was still repainting comes in the same read as the
 * drag before it, and used to get lost. */
static struct input_event ie[64];
static int                ie_n, ie_i, ie_fd = -1;

static long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* lipc-wait-event -m runs until killed, so pclose() on it blocks until the next power event:
 * quitting (Exit, SIGTERM) used to hang there and leave the stock UI paused. Keep its pid. */
static FILE* power_open(void)
{
	int fds[2];
	if (pipe(fds)) return NULL;
	pid_t pid = fork();
	if (pid < 0) { close(fds[0]); close(fds[1]); return NULL; }
	if (pid == 0) {
		dup2(fds[1], STDOUT_FILENO);
		close(fds[0]);
		close(fds[1]);
		int nul = open("/dev/null", O_WRONLY);
		if (nul >= 0) dup2(nul, STDERR_FILENO);
		for (int fd = 3; fd < 256; fd++) close(fd); /* don't hold our input devices or the framebuffer */
		execlp("lipc-wait-event", "lipc-wait-event", "-m", "com.lab126.powerd", "goingToScreenSaver,outOfScreenSaver",
		       (char*) NULL);
		_exit(127);
	}
	close(fds[1]);
	fcntl(fds[0], F_SETFD, FD_CLOEXEC);
	FILE* f = fdopen(fds[0], "r");
	if (f) setvbuf(f, NULL, _IONBF, 0); /* or poll() doesn't see a second line that came along with the first */
	if (!f) { close(fds[0]); kill(pid, SIGTERM); waitpid(pid, NULL, 0); return NULL; }
	power_pid = pid;
	return f;
}

static void power_close(void)
{
	if (!power) return;
	if (power_pid > 0) kill(power_pid, SIGTERM);
	fclose(power);
	if (power_pid > 0) waitpid(power_pid, NULL, 0);
	power     = NULL;
	power_pid = -1;
}

bool input_scripted(void) { return script != NULL; }

static bool has_key(int fd, int code)
{
	unsigned long bits[KEY_MAX / (8 * sizeof(long)) + 1];
	memset(bits, 0, sizeof(bits));
	if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(bits)), bits) < 0) return false;
	return (bits[code / (8 * sizeof(long))] >> (code % (8 * sizeof(long)))) & 1;
}

/* Devices we read and grab: the touchscreen, and anything with page keys. Never a device with
 * KEY_POWER: grabbing it hides the power button from powerd, so the Kindle can't sleep
 * (on the Oasis 3 that's snvs-powerkey and max77796-key). Sleep/wake reach us over lipc instead. */
static bool wanted(const FBInkInputDevice* d)
{
	if (has_key(d->fd, KEY_POWER)) return false;
	if (d->type & INPUT_TOUCHSCREEN) return true;
	return has_key(d->fd, KEY_PG_BACK_A) || has_key(d->fd, KEY_PG_FWD_A) || has_key(d->fd, KEY_PG_BACK_B) ||
	       has_key(d->fd, KEY_PG_FWD_B);
}

/* The Oasis accelerometer is its own input device ("bma_interrupt" on the Oasis 3): EV_ABS /
 * ABS_PRESSURE carrying an orientation code, no keys, no touch. */
static bool is_accel(int fd)
{
	unsigned long ev = 0, abs[ABS_MAX / (8 * sizeof(long)) + 1];
	if (ioctl(fd, EVIOCGBIT(0, sizeof(ev)), &ev) < 0 || !(ev & (1UL << EV_ABS)) || (ev & (1UL << EV_KEY))) return false;
	memset(abs, 0, sizeof(abs));
	if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs)), abs) < 0) return false;
	bool pressure = (abs[0] >> ABS_PRESSURE) & 1;
	bool xy       = ((abs[0] >> ABS_X) & 1) || ((abs[ABS_MT_POSITION_X / (8 * sizeof(long))] >> (ABS_MT_POSITION_X % (8 * sizeof(long)))) & 1);
	return pressure && !xy;
}

/* orientation code -> how the picture must turn (as G.turn). Measured on an Oasis 3 (FW 5.17.1),
 * held upright and turned: 15 upright (page buttons on the right), 17 buttons at the bottom (the
 * picture's top along the panel's left edge: turn 3, the fixed landscape), 16 upside down,
 * 18 buttons at the top. Other codes (flat on a table, say) leave the screen as it is. */
static int accel_code_turn(int v)
{
	switch (v) {
	case 15: return 0;
	case 16: return 2;
	case 17: return 3;
	case 18: return 1;
	default: return -1;
	}
}

static void accel_open(void)
{
	for (int i = 0; i < 16 && accel_fd < 0; i++) {
		char p[32];
		snprintf(p, sizeof(p), "/dev/input/event%d", i);
		int fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0) continue;
		if (!is_accel(fd)) { close(fd); continue; }
		accel_fd = fd;
		/* grab it like the touchscreen: otherwise the paused stock UI's Xorg still turns and repaints
		 * its own toolbar (the search bar) over ours whenever the Kindle is rotated */
		ioctl(fd, EVIOCGRAB, 1);
		struct input_absinfo a;
		memset(&a, 0, sizeof(a));
		if (!ioctl(fd, EVIOCGABS(ABS_PRESSURE), &a)) accel_turn = accel_code_turn(a.value);
		char name[80] = "";
		ioctl(fd, EVIOCGNAME(sizeof(name)), name);
		fprintf(stderr, "readeck: accelerometer %s (%s), code %d -> turn %d\n", p, name, a.value, accel_turn);
	}
}

int input_orientation(void) { return accel_turn; }

int input_open(void)
{
	const char* sp = getenv("RK_SCRIPT");
	if (sp) {
		script = fopen(sp, "r");
		return script ? 0 : -1;
	}
	size_t            n   = 0;
	FBInkInputDevice* dev = fbink_input_scan(INPUT_TOUCHSCREEN | INPUT_PAGINATION_BUTTONS | INPUT_KEY, 0, 0, &n);
	ndev                  = 0;
	for (size_t i = 0; dev && i < n; i++) {
		if (!dev[i].matched || dev[i].fd < 0 || ndev >= MAX_DEV || !wanted(&dev[i])) {
			if (dev[i].fd >= 0) close(dev[i].fd);
			continue;
		}
		ioctl(dev[i].fd, EVIOCGRAB, 1); /* the paused stock UI shouldn't see our taps */
		if (dev[i].type & INPUT_TOUCHSCREEN) {
			struct input_absinfo a;
			if (!ioctl(dev[i].fd, EVIOCGABS(ABS_MT_POSITION_X), &a) && a.maximum > 0) max_x = a.maximum;
			else if (!ioctl(dev[i].fd, EVIOCGABS(ABS_X), &a)) max_x = a.maximum;
			if (!ioctl(dev[i].fd, EVIOCGABS(ABS_MT_POSITION_Y), &a) && a.maximum > 0) max_y = a.maximum;
			else if (!ioctl(dev[i].fd, EVIOCGABS(ABS_Y), &a)) max_y = a.maximum;
			touch_fd = dev[i].fd;
		}
		pfd[ndev].fd     = dev[i].fd;
		pfd[ndev].events = POLLIN;
		ndev++;
	}
	free(dev);
	FBInkState st;
	FBInkConfig c;
	memset(&c, 0, sizeof(c));
	fbink_get_state(&c, &st);
	swap_xy  = st.touch_swap_axes;
	mirror_x = st.touch_mirror_x;
	mirror_y = st.touch_mirror_y;
	power    = power_open();
	accel_open();
	return 0;
}

void input_close(void)
{
	for (int i = 0; i < ndev; i++) {
		ioctl(pfd[i].fd, EVIOCGRAB, 0);
		close(pfd[i].fd);
	}
	ndev = 0;
	if (accel_fd >= 0) { ioctl(accel_fd, EVIOCGRAB, 0); close(accel_fd); }
	accel_fd = -1;
	power_close();
	if (script) { fclose(script); script = NULL; }
}

void input_set_geometry(int native_w, int native_h, int rotation, bool swap_keys)
{
	touch_log    = getenv("RK_TOUCH_LOG") != NULL;
	nat_w        = native_w;
	nat_h        = native_h;
	rot          = rotation;
	keys_swapped = swap_keys;
}

void input_watch_fd(int fd) { extra_fd = fd; }
void input_watch_sync(int fd) { sync_fd = fd; }

/* raw touch -> native portrait pixels -> logical (rotated) coordinates */
static void map(int ax, int ay, int* ox, int* oy)
{
	if (swap_xy) { int t = ax; ax = ay; ay = t; }
	int mx = swap_xy ? max_y : max_x, my = swap_xy ? max_x : max_y;
	if (mx > 0 && mx + 1 != nat_w) ax = (int) ((long) ax * nat_w / (mx + 1));
	if (my > 0 && my + 1 != nat_h) ay = (int) ((long) ay * nat_h / (my + 1));
	if (mirror_x) ax = nat_w - 1 - ax;
	if (mirror_y) ay = nat_h - 1 - ay;
	switch (rot) { /* native portrait -> the turned picture (Linux fb rotation semantics) */
	case 1: *ox = ay; *oy = nat_w - 1 - ax; break;               /* quarter clockwise: top along the right edge */
	case 2: *ox = nat_w - 1 - ax; *oy = nat_h - 1 - ay; break;   /* upside down */
	case 3: *ox = nat_h - 1 - ay; *oy = ax; break;               /* quarter counter-clockwise: top along the left edge */
	default: *ox = ax; *oy = ay; break;
	}
	if (touch_log) fprintf(stderr, "readeck: touch native %d,%d turn %d -> %d,%d\n", ax, ay, rot, *ox, *oy);
}

static in_event script_event(void)
{
	in_event ev;
	memset(&ev, 0, sizeof(ev));
	char line[256];
	for (;;) {
		if (!fgets(line, sizeof(line), script)) { ev.kind = IN_QUIT; return ev; }
		char cmd[32] = "", a[64] = "";
		int  p1 = 0, p2 = 0, p3 = 0, p4 = 0;
		if (line[0] == '#' || sscanf(line, "%31s", cmd) != 1) continue;
		if (!strcmp(cmd, "tap") && sscanf(line, "%*s %d %d", &p1, &p2) == 2) { ev.kind = IN_TAP; ev.x = p1; ev.y = p2; }
		else if (!strcmp(cmd, "hold") && sscanf(line, "%*s %d %d", &p1, &p2) == 2) { ev.kind = IN_HOLD; ev.x = p1; ev.y = p2; }
		else if (!strcmp(cmd, "drag") && sscanf(line, "%*s %d %d", &p1, &p2) == 2) { ev.kind = IN_DRAG; ev.x = p1; ev.y = p2; }
		else if (!strcmp(cmd, "release") && sscanf(line, "%*s %d %d", &p1, &p2) == 2) { ev.kind = IN_HOLD_END; ev.x = p1; ev.y = p2; }
		else if (!strcmp(cmd, "swipe") && sscanf(line, "%*s %63s %d %d", a, &p3, &p4) >= 1) {
			ev.kind = IN_SWIPE;
			ev.x    = p3 ? p3 : 600;
			ev.y    = p4 ? p4 : 800;
			ev.dx   = a[0] == 'l' ? -400 : a[0] == 'r' ? 400 : 0;
			ev.dy   = a[0] == 'u' ? -400 : a[0] == 'd' ? 400 : 0;
		} else if (!strcmp(cmd, "key") && sscanf(line, "%*s %63s", a) == 1) ev.kind = !strcmp(a, "fwd") ? IN_KEY_FWD : IN_KEY_BACK;
		else if (!strcmp(cmd, "sleep")) ev.kind = IN_SLEEP;
		else if (!strcmp(cmd, "wake")) ev.kind = IN_WAKE;
		else if (!strcmp(cmd, "tick")) ev.kind = IN_TICK;
		else if (!strcmp(cmd, "turn") && sscanf(line, "%*s %d", &p1) == 1 && p1 >= 0 && p1 <= 3) {
			accel_turn = p1;
			ev.kind    = IN_ORIENT;
			ev.x       = p1;
		}
		else if (!strcmp(cmd, "wait") && sscanf(line, "%*s %d", &p1) == 1) { usleep((useconds_t) p1 * 1000000u); ev.kind = IN_TICK; }
		else if (!strcmp(cmd, "shot") && sscanf(line, "%*s %63s", ev.name) == 1) ev.kind = IN_SHOT;
		else if (!strcmp(cmd, "quit")) ev.kind = IN_QUIT;
		else continue;
		(void) p3;
		return ev;
	}
}

static bool lifts(const struct input_event* e)
{
	return (e->type == EV_ABS && e->code == ABS_MT_TRACKING_ID && e->value < 0) ||
	       (e->type == EV_KEY && e->code == BTN_TOUCH && !e->value);
}

static bool presses(const struct input_event* e)
{
	return (e->type == EV_ABS && e->code == ABS_MT_TRACKING_ID && e->value >= 0) ||
	       (e->type == EV_KEY && e->code == BTN_TOUCH && e->value);
}

/* Is there another whole tap in what's been read? Someone tapping again because nothing seemed to
 * happen means one tap, not a second one on whatever is there by then ("Get" would undo itself). */
static bool tapped_again(void)
{
	bool pressed = false;
	for (int i = ie_i; i < ie_n; i++) {
		if (presses(&ie[i])) pressed = true;
		else if (pressed && lifts(&ie[i])) return true;
	}
	return false;
}

static void press(void)
{
	down = true;
	held = moved = false;
	t_down       = now_ms();
	x0           = -1;
}

/* Go on with the events read so far, up to the next gesture. false: none left. */
static bool next_event(in_event* ev)
{
	bool drag = false;
	while (ie_i < ie_n) {
		const struct input_event* e = &ie[ie_i];
		if (drag && lifts(e)) break; /* where the finger got to first, then that it's gone */
		ie_i++;
		if (e->type == EV_KEY && e->value == 1 && ie_fd != touch_fd) {
			bool fwd  = e->code == KEY_PG_FWD_A || e->code == KEY_PG_FWD_B || e->code == KEY_PAGEDOWN;
			bool back = e->code == KEY_PG_BACK_A || e->code == KEY_PG_BACK_B || e->code == KEY_PAGEUP;
			/* the setting is for portrait. Turned a quarter counter-clockwise (the Oasis 3's landscape)
			 * or upside down, the grip buttons end up in reverse order (the upper one lands on the
			 * right), so flip them; a clockwise turn keeps them in order. */
			bool flip = keys_swapped != (rot == 2 || rot == 3);
			if (flip) { bool t = fwd; fwd = back; back = t; }
			if (fwd || back) { ev->kind = fwd ? IN_KEY_FWD : IN_KEY_BACK; return true; }
		} else if (down && lifts(e)) {
			down = false;
			if (x0 < 0) { map(rx, ry, &x0, &y0); lx = x0; ly = y0; }
			int dx = lx - x0, dy = ly - y0;
			ev->x = x0;
			ev->y = y0;
			if (held) { ev->kind = IN_HOLD_END; ev->x = lx; ev->y = ly; }
			else if (moved && (abs(dx) > 120 || abs(dy) > 120)) { ev->kind = IN_SWIPE; ev->dx = dx; ev->dy = dy; }
			else if (tapped_again()) continue;
			else ev->kind = IN_TAP;
			return true;
		} else if (e->type == EV_ABS) {
			if (e->code == ABS_MT_POSITION_X || e->code == ABS_X) rx = e->value;
			else if (e->code == ABS_MT_POSITION_Y || e->code == ABS_Y) ry = e->value;
			else if (e->code == ABS_MT_TRACKING_ID && e->value >= 0 && !down) press(); /* a new finger */
		} else if (e->type == EV_KEY && e->code == BTN_TOUCH) {
			if (e->value && !down) press();
		} else if (e->type == EV_SYN && e->code == SYN_REPORT && down) {
			int mx, my;
			map(rx, ry, &mx, &my);
			if (x0 < 0) { x0 = mx; y0 = my; lx = mx; ly = my; }
			if (abs(mx - x0) > SLOP || abs(my - y0) > SLOP) moved = true;
			if (held && (abs(mx - lx) > 8 || abs(my - ly) > 8)) {
				drag  = true; /* the last one read is enough: each costs a repaint */
				ev->x = mx;
				ev->y = my;
			}
			lx = mx;
			ly = my;
		}
	}
	if (drag) ev->kind = IN_DRAG;
	return drag;
}

in_event input_wait(int timeout_ms)
{
	in_event ev;
	memset(&ev, 0, sizeof(ev));
	if (script) {
		if (sync_fd >= 0) { /* deterministic tests: finish the background sync before the next step */
			struct pollfd q = { sync_fd, POLLIN, 0 };
			if (poll(&q, 1, -1) > 0) { ev.kind = IN_SYNC; ev.fd = sync_fd; return ev; }
		}
		if (extra_fd >= 0) { /* let pending fds be served between script steps */
			struct pollfd q = { extra_fd, POLLIN, 0 };
			if (poll(&q, 1, 0) > 0) { ev.kind = IN_FD; ev.fd = extra_fd; return ev; }
		}
		return script_event();
	}
	if (next_event(&ev)) return ev;
	long deadline = timeout_ms >= 0 ? now_ms() + timeout_ms : -1;
	for (;;) {
		int n = ndev;
		if (power) { pfd[n].fd = fileno(power); pfd[n].events = POLLIN; n++; }
		if (extra_fd >= 0) { pfd[n].fd = extra_fd; pfd[n].events = POLLIN; n++; }
		if (sync_fd >= 0) { pfd[n].fd = sync_fd; pfd[n].events = POLLIN; n++; }
		if (accel_fd >= 0) { pfd[n].fd = accel_fd; pfd[n].events = POLLIN; n++; }
		int wait = -1;
		if (down && !held) wait = (int) (t_down + HOLD_MS - now_ms());
		if (deadline >= 0) {
			int left = (int) (deadline - now_ms());
			if (wait < 0 || left < wait) wait = left;
		}
		if (wait < 0 && (deadline >= 0 || (down && !held))) wait = 0;
		int r = poll(pfd, (nfds_t) n, wait);
		if (r < 0) {
			if (errno == EINTR) { ev.kind = IN_TICK; return ev; }
			ev.kind = IN_QUIT;
			return ev;
		}
		if (r == 0) {
			if (down && !held && !moved && now_ms() - t_down >= HOLD_MS) {
				held    = true;
				ev.kind = IN_HOLD;
				map(rx, ry, &ev.x, &ev.y);
				return ev;
			}
			if (deadline >= 0 && now_ms() >= deadline) { ev.kind = IN_TICK; return ev; }
			continue;
		}
		for (int i = 0; i < n; i++) {
			/* a finished sync child closes its pipe: that's POLLHUP, maybe without POLLIN */
			if (pfd[i].fd == sync_fd && (pfd[i].revents & (POLLIN | POLLHUP | POLLERR))) {
				ev.kind = IN_SYNC;
				ev.fd   = sync_fd;
				return ev;
			}
			if (!(pfd[i].revents & POLLIN)) continue;
			if (power && pfd[i].fd == fileno(power)) {
				char line[256];
				if (!fgets(line, sizeof(line), power)) { power_close(); continue; }
				ev.kind = strstr(line, "goingToScreenSaver") ? IN_SLEEP : IN_WAKE;
				return ev;
			}
			if (pfd[i].fd == extra_fd) { ev.kind = IN_FD; ev.fd = extra_fd; return ev; }
			if (pfd[i].fd == accel_fd) {
				struct input_event ae[16];
				ssize_t            got = read(accel_fd, ae, sizeof(ae));
				int                turn = -1;
				for (ssize_t k = 0; k < got / (ssize_t) sizeof(ae[0]); k++) {
					if (ae[k].type != EV_ABS || ae[k].code != ABS_PRESSURE) continue;
					int t = accel_code_turn(ae[k].value);
					fprintf(stderr, "readeck: accelerometer code %d -> turn %d\n", ae[k].value, t);
					if (t >= 0) turn = t;
				}
				if (turn >= 0 && turn != accel_turn) {
					accel_turn = turn;
					ev.kind    = IN_ORIENT;
					ev.x       = turn;
					return ev;
				}
				continue;
			}
			ssize_t got = read(pfd[i].fd, ie, sizeof(ie));
			ie_n        = got > 0 ? (int) (got / (ssize_t) sizeof(ie[0])) : 0;
			ie_i        = 0;
			ie_fd       = pfd[i].fd;
			if (next_event(&ev)) return ev;
		}
	}
}
