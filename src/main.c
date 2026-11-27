/* Readeck for Kindle — entry point, event loop, sync and shared helpers. */
#include "app.h"
#include "device.h"
#include "gfx.h"
#include "setupd.h"

#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

app_t A;
static volatile sig_atomic_t g_quit;
static const char* shot_dir;

static void on_signal(int s) { (void) s; g_quit = 1; }

/* ------------------------------------------------------------ helpers */

void app_clock(char* out, size_t n)
{
	time_t     t  = time(NULL);
	struct tm* tm = localtime(&t);
	strftime(out, n, "%H:%M", tm);
}

void app_battery(char* out, size_t n)
{
	/* lipc calls spawn a process each: refresh at most once a minute, not on every page turn */
	static time_t at;
	static int    level = -1;
	static bool   charging;
	time_t        now = time(NULL);
	if (!at || now - at >= 60 || A.woke) {
		level    = dev_battery();
		charging = level >= 0 && dev_charging();
		at       = now;
		A.woke   = false;
	}
	if (level < 0) out[0] = '\0';
	else snprintf(out, n, "%d%%%s", level, charging ? "+" : "");
}

int app_body_px(void) { return A.cfg.font_size_pt * G.dpi / 72; }

void app_refresh(bool full)
{
	if (full || ++A.partials >= 6) {
		A.partials = 0;
		gfx_refresh(RF_FULL);
	} else {
		gfx_refresh(RF_PARTIAL);
	}
}

void app_status(const char* msg)
{
	int px = S(14), h = S(44), y = G.H - h;
	gfx_fill(0, y, G.W, h, 0xFF);
	gfx_fill(0, y, G.W, S(2), 0x00);
	gfx_text(S(20), y + (h - px) / 2, G.W - S(40), msg, TX_ITALIC, px, AL_CENTER);
	gfx_refresh_rect(0, y, G.W, h, RF_FAST);
}

void app_save_settings(void) { settings_save(&A.cfg); }

static void load_fonts(void)
{
	char        r[4][1200];
	const char* reg[4];
	const char* serif[4] = { "DejaVuSerif.ttf", "DejaVuSerif-Italic.ttf", "DejaVuSerif-Bold.ttf", "DejaVuSerif-BoldItalic.ttf" };
	const char* sans[4]  = { "DejaVuSans.ttf", "DejaVuSans-Oblique.ttf", "DejaVuSans-Bold.ttf", "DejaVuSans-BoldOblique.ttf" };
	const char** names   = A.cfg.font == FONT_SANS ? sans : serif;
	for (int i = 0; i < 4; i++) {
		snprintf(r[i], sizeof(r[i]), "%s/%s", A.cfg.fonts_dir, names[i]);
		reg[i] = r[i];
	}
	if (A.cfg.font == FONT_OWN) {
		/* "My fonts": own_font, or the first .ttf/.otf in fonts/own/ ; variants by common suffixes */
		static char own[4][1200];
		char        dir[1100];
		snprintf(dir, sizeof(dir), "%s/own", A.cfg.fonts_dir);
		const char* base = A.cfg.own_font;
		char        found[1200] = "";
		if (!base[0]) {
			char cmd[1300];
			snprintf(cmd, sizeof(cmd), "ls -1 '%s' 2>/dev/null | grep -i -E '\\.(ttf|otf)$' | grep -v -i -E 'bold|italic|oblique' | head -n 1", dir);
			FILE* p = popen(cmd, "r");
			if (p) {
				char line[600] = "";
				if (fgets(line, sizeof(line), p)) {
					line[strcspn(line, "\r\n")] = 0;
					if (line[0]) snprintf(found, sizeof(found), "%s/%s", dir, line);
				}
				pclose(p);
			}
			base = found;
		}
		if (base[0] && !access(base, R_OK)) {
			snprintf(own[0], sizeof(own[0]), "%s", base);
			const char* suf[4] = { "", "Italic", "Bold", "BoldItalic" };
			for (int i = 1; i < 4; i++) {
				char  stem[1100];
				snprintf(stem, sizeof(stem), "%s", base);
				char* dot = strrchr(stem, '.');
				char  ext[16];
				snprintf(ext, sizeof(ext), "%s", dot ? dot : ".ttf");
				if (dot) *dot = 0;
				char* dash = strrchr(stem, '-');
				if (dash && (strstr(dash, "Regular") || strstr(dash, "regular"))) *dash = 0;
				snprintf(own[i], sizeof(own[i]), "%s-%s%s", stem, suf[i], ext);
				if (access(own[i], R_OK)) snprintf(own[i], sizeof(own[i]), "%s", r[i]);
			}
			for (int i = 0; i < 4; i++) reg[i] = own[i];
		}
	}
	char mono[1200];
	snprintf(mono, sizeof(mono), "%s/DejaVuSansMono.ttf", A.cfg.fonts_dir);
	if (gfx_load_fonts(reg, mono)) {
		/* fall back to the bundled serif */
		for (int i = 0; i < 4; i++) {
			snprintf(r[i], sizeof(r[i]), "%s/%s", A.cfg.fonts_dir, serif[i]);
			reg[i] = r[i];
		}
		gfx_load_fonts(reg, mono);
	}
}

void app_apply_reading_settings(void)
{
	int want = A.cfg.orient == ORIENT_LANDSCAPE ? 1 : 0;
	if (want != G.rotation) {
		gfx_set_rotation(want);
		input_set_geometry(G.native_w, G.native_h, G.rotation, A.cfg.swap_page_keys);
	}
	input_set_geometry(G.native_w, G.native_h, G.rotation, A.cfg.swap_page_keys);
	gfx_set_dark(A.cfg.dark);
	ui_set_scale();
	load_fonts();
	if (A.screen == SCR_READER || A.screen == SCR_CONTENTS || A.screen == SCR_END) reader_relayout();
}

/* ------------------------------------------------------------ sync */

static void sync_cb(void* u, const char* msg, int done, int total)
{
	(void) u;
	char line[256];
	if (total > 0) snprintf(line, sizeof(line), "%s (%d of %d)", msg, done + 1, total);
	else snprintf(line, sizeof(line), "%s\xE2\x80\xA6", msg);
	app_status(line);
}

static void wifi_status(const char* m) { app_status(m); }

void app_sync(bool full)
{
	app_status("Syncing with Readeck\xE2\x80\xA6");
	bool turned_on = false;
	if (!dev_wifi_ensure(30, &turned_on, wifi_status)) {
		snprintf(A.err, sizeof(A.err), "Wi-Fi didn't connect. Your changes are saved on the Kindle and will go up next time.");
		snprintf(A.err_detail, sizeof(A.err_detail), "Wi-Fi: not connected after 30 s\n");
		A.err_open = false;
		app_redraw(true);
		return;
	}
	sync_result r;
	int         rc;
	if (full) rc = sync_run(&A.cfg, &A.st, A.tmp, sync_cb, NULL, &r);
	else rc = sync_push_only(&A.cfg, &A.st, A.tmp, &r);
	if (turned_on && A.cfg.wifi_off_after_sync) dev_wifi_off();
	char ts[16];
	app_clock(ts, sizeof(ts));
	if (rc == 0) {
		free(A.st.last_sync);
		A.st.last_sync = strdup(ts);
		A.err[0]       = '\0';
		A.synced_at    = time(NULL);
		store_save(&A.st);
	} else {
		snprintf(A.err, sizeof(A.err), "%s%s", r.error[0] ? r.error : "Sync didn't finish.",
		         r.pending ? (r.pending == 1 ? " Your 1 change is saved and will go up next time."
		                                     : " Your changes are saved and will go up next time.")
		                   : "");
		snprintf(A.err_detail, sizeof(A.err_detail), "%s", r.detail);
		A.err_open = false;
	}
	if (A.screen == SCR_LIBRARY) lib_build_visible();
	app_redraw(true);
}

/* ------------------------------------------------------------ screens */

void app_set_screen(screen_id s)
{
	if (A.screen == SCR_SERVER && s != SCR_SERVER) server_close();
	A.prev_screen = A.screen;
	A.screen      = s;
	A.ov          = OV_NONE;
	if (s == SCR_LIBRARY) lib_build_visible();
	app_redraw(true);
}

void app_redraw(bool full)
{
	ui_reset_hits();
	gfx_clear();
	switch (A.screen) {
	case SCR_LIBRARY: lib_draw(); break;
	case SCR_LABELS: labels_draw(); break;
	case SCR_BROWSE: browse_draw(); break;
	case SCR_SYNC_SETTINGS: ss_draw(); break;
	case SCR_DEVICE: dv_draw(); break;
	case SCR_SERVER: server_draw(); break;
	case SCR_READER: reader_draw(); break;
	case SCR_CONTENTS: contents_draw(); break;
	case SCR_END: end_draw(); break;
	case SCR_LOG: log_draw(); break;
	}
	if (A.ov == OV_LABEL_PICK) label_pick_draw();
	app_refresh(full);
}

static void dispatch_tap(const in_event* ev)
{
	const hit* h = ui_find(ev->x, ev->y);
	if (A.ov == OV_LABEL_PICK) {
		if (h && (h->action == A_LABEL_PICK || h->action == A_LABEL_PREV || h->action == A_LABEL_NEXT ||
		          h->action == A_LABEL_ANY || h->action == A_OV_CLOSE))
			label_pick_action(h);
		else { A.ov = OV_NONE; app_redraw(false); }
		return;
	}
	switch (A.screen) {
	case SCR_LIBRARY: lib_action(h, ev); break;
	case SCR_LABELS: if (h) labels_action(h); break;
	case SCR_BROWSE: if (h) browse_action(h); break;
	case SCR_SYNC_SETTINGS:
		if (h) ss_action(h);
		else if (A.ov == OV_COLLECTION) { A.ov = OV_NONE; app_redraw(false); }
		break;
	case SCR_DEVICE: if (h) dv_action(h); break;
	case SCR_SERVER: if (h) server_action(h); break;
	case SCR_READER: reader_action(h, ev); break;
	case SCR_CONTENTS: if (h) contents_action(h); break;
	case SCR_END: if (h) end_action(h); break;
	case SCR_LOG: if (h) { A.screen = A.prev_screen == SCR_LOG ? SCR_LIBRARY : A.prev_screen; app_redraw(true); } break;
	}
}

static void page_event(int dir)
{
	in_event e;
	memset(&e, 0, sizeof(e));
	e.kind = dir > 0 ? IN_KEY_FWD : IN_KEY_BACK;
	if (A.screen == SCR_READER) { reader_event(&e); return; }
	hit h  = { 0, 0, 0, 0, 0, 0 };
	switch (A.screen) {
	case SCR_LIBRARY: h.action = dir > 0 ? A_LIB_NEXT : A_LIB_PREV; lib_action(&h, &e); break;
	case SCR_LABELS: h.action = dir > 0 ? A_LABEL_NEXT : A_LABEL_PREV; labels_action(&h); break;
	case SCR_BROWSE: h.action = dir > 0 ? A_BR_NEXT : A_BR_PREV; browse_action(&h); break;
	case SCR_CONTENTS: h.action = dir > 0 ? A_CT_NEXT : A_CT_PREV; contents_action(&h); break;
	case SCR_END: if (dir > 0) { h.action = A_END_ARCHIVE + (int) A.cfg.finish; end_action(&h); } else { h.action = A_END_BACK; end_action(&h); } break;
	default: break;
	}
}

static void handle(const in_event* ev)
{
	switch (ev->kind) {
	case IN_TAP: dispatch_tap(ev); break;
	case IN_HOLD:
	case IN_DRAG:
	case IN_HOLD_END:
		if (A.screen == SCR_READER) reader_event(ev);
		else if (A.screen == SCR_LIBRARY && ev->kind == IN_HOLD) lib_hold(ev->x, ev->y);
		break;
	case IN_EDGE:
		if (A.screen == SCR_READER) reader_event(ev);
		break;
	case IN_SWIPE:
		if (A.screen == SCR_READER) { reader_event(ev); break; }
		if (abs(ev->dx) > abs(ev->dy)) page_event(ev->dx < 0 ? 1 : -1);
		break;
	case IN_KEY_FWD: page_event(1); break;
	case IN_KEY_BACK: page_event(-1); break;
	case IN_SLEEP:
		if (A.screen == SCR_READER) reader_save();
		store_save(&A.st);
		ui_reset_hits();
		gfx_clear();
		sleep_draw();
		gfx_refresh(RF_FULL);
		break;
	case IN_WAKE: A.woke = true; app_redraw(true); break;
	case IN_TICK:
		if (A.screen == SCR_SERVER) server_tick();
		break;
	case IN_FD:
		if (A.screen == SCR_SERVER) server_fd();
		break;
	case IN_SHOT:
		if (shot_dir) {
			char p[PATH_MAX];
			snprintf(p, sizeof(p), "%s/%s.pgm", shot_dir, ev->name);
			gfx_screenshot(p);
		}
		break;
	case IN_QUIT: A.running = false; break;
	default: break;
	}
}

static void base_dir_from(const char* argv0, char* out, size_t n)
{
	char buf[PATH_MAX];
	if (!realpath(argv0, buf)) snprintf(buf, sizeof(buf), "%s", argv0);
	char* s = strrchr(buf, '/');
	if (s) *s = '\0';
	s = strrchr(buf, '/');
	if (s && !strcmp(s, "/bin")) *s = '\0';
	snprintf(out, n, "%s", buf);
}

int main(int argc, char** argv)
{
	memset(&A, 0, sizeof(A));
	char base[PATH_MAX];
	if (argc > 1) snprintf(base, sizeof(base), "%s", argv[1]);
	else base_dir_from(argv[0], base, sizeof(base));
	snprintf(A.tmp, sizeof(A.tmp), "%s", getenv("RK_TMP") ? getenv("RK_TMP") : "/tmp/readeck-kindle");
	mkdir(A.tmp, 0700);
	shot_dir = getenv("RK_SHOTS");

	config_defaults(&A.cfg, base);
	char p[PATH_MAX];
	snprintf(p, sizeof(p), "%s/config.ini", base);
	config_load(&A.cfg, p);
	settings_load(&A.cfg);
	if (store_open(&A.st, A.cfg.data_dir)) fprintf(stderr, "readeck: library.json unreadable, starting fresh\n");

	if (gfx_open(A.cfg.dpi)) { fprintf(stderr, "readeck: can't open the framebuffer\n"); return 1; }
	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	signal(SIGHUP, on_signal);
	signal(SIGPIPE, SIG_IGN);
	input_open();
	app_apply_reading_settings();

	A.running = true;
	A.screen  = SCR_LIBRARY;
	A.sel_hl  = -1;
	lib_build_visible();
	if (!A.cfg.server[0] || !A.cfg.token[0]) {
		A.screen = SCR_SERVER;
		server_open();
	}
	app_redraw(true);
	bool overdue = !A.st.last_sync_at || A.cfg.sync_open_after_min <= 0 ||
	               (long) time(NULL) - A.st.last_sync_at >= (long) A.cfg.sync_open_after_min * 60L;
	if (A.screen == SCR_LIBRARY && A.cfg.sync_on_start && overdue && !getenv("RK_NO_SYNC")) app_sync(true);

	dev_poke_idle(true);
	while (A.running && !g_quit) {
		int      timeout = A.screen == SCR_SERVER ? 1000 : -1;
		in_event ev      = input_wait(timeout);
		if (ev.kind >= IN_TAP && ev.kind <= IN_KEY_BACK) dev_poke_idle(false);
		else if (ev.kind == IN_WAKE) dev_poke_idle(true);
		handle(&ev);
	}

	if (A.screen == SCR_READER) reader_save();
	store_save(&A.st);
	bool pending = false;
	for (size_t i = 0; i < A.st.count; i++) pending |= item_pending(&A.st.items[i]);
	if (A.cfg.sync_on_exit && pending && !g_quit && !getenv("RK_NO_SYNC")) app_sync(false);
	server_close();
	/* tell the launcher where to go */
	snprintf(p, sizeof(p), "%s/exit-home", A.tmp);
	if (A.cfg.exit_to_home) write_file_atomic(p, "1\n", 2);
	else unlink(p);
	ui_reset_hits();
	gfx_clear();
	gfx_refresh(RF_FULL);
	if (G.rotation) gfx_set_rotation(0);
	input_close();
	gfx_close();
	store_close(&A.st);
	free(A.vis);
	return 0;
}
