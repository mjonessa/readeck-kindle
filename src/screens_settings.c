/* Sync settings, Device settings, Server setup (on-screen keyboard, approval sign-in, phone page). */
#include "app.h"
#include "device.h"
#include "setupd.h"
#include "sha256.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef RK_VERSION
#define VERSION RK_VERSION /* release builds: the tag without its leading v */
#else
#define VERSION "dev"
#endif

/* ------------------------------------------------------------ sync settings */

static const int COUNTS[] = { 5, 10, 20, 30, 50, 75, 100, 150, 200, 300 };
static const int LIMITS[] = { 100, 200, 300, 500, 750, 1000, 1500, 2000 }; /* "All": at most */
#define NLIMITS ((int) (sizeof(LIMITS) / sizeof(LIMITS[0])))
#define NCOUNTS ((int) (sizeof(COUNTS) / sizeof(COUNTS[0])))

static int count_pool(void)
{
	int n = 0;
	for (size_t i = 0; i < A.st.count; i++) {
		rk_item* it = &A.st.items[i];
		if (!it->has_article || it->excluded) continue;
		if (A.cfg.rule_collection[0]) { n += it->in_collection; continue; }
		if (A.cfg.pool == POOL_UNREAD && it->progress > 0) continue;
		if (A.cfg.pool == POOL_READING && it->progress >= 100) continue;
		if (A.cfg.rule_favs && !item_is_favourite(it)) continue;
		if (A.cfg.rule_label[0] && !item_has_label(it, A.cfg.rule_label)) continue;
		n++;
	}
	return n;
}

static void toggle_btn(int x, int y, int w, int h, const char* label, bool on, int act)
{
	char t[128];
	snprintf(t, sizeof(t), "%s%s", on ? "\xE2\x9C\x93 " : "", label);
	ui_button(x, y, w, h, t, on ? BTN_SELECTED : BTN_OUTLINE, S(14), act, 0);
}

void ss_draw(void)
{
	static const char* const R[]  = { "Device \xE2\x80\xBA" };
	static const int         RA[] = { A_SS_DEVICE };
	int                      RW[] = { S(128) };
	int y = ui_header("Sync settings", "\xE2\x80\xB9 Library", A_SS_BACK, R, 1, RA, RW);
	int x = S(24), w = G.W - S(48), bh = S(44), lab = S(14), gap = S(10);
	y += S(12);
	gfx_text(x, y, w, "What to keep on this Kindle", TX_BOLD, S(17), AL_LEFT);
	y += S(30);
	gfx_text(x, y, w, "Pick", 0, lab, AL_LEFT);
	y += S(22);
	const char* modes[4] = { "Newest", "Oldest", "Random", "All" };
	ui_segmented(x, y, w, bh, modes, 4, (int) A.cfg.rule, S(15), A_SS_MODE);
	y += bh + gap;
	{
		bool all = A.cfg.rule == RULE_ALL;
		gfx_text(x, y + (bh - lab) / 2, w / 2, all ? "At most (the newest)" : "How many", 0, lab, AL_LEFT);
		int bx = x + w - S(56) * 2 - S(72);
		ui_button(bx, y, S(56), bh, "\xE2\x88\x92", BTN_OUTLINE, S(20), A_SS_DEC, 0);
		char n[16];
		snprintf(n, sizeof(n), "%d", all ? A.cfg.max_articles : A.cfg.rule_count);
		gfx_frame(bx + S(54), y, S(76), bh, S(2), 0x00);
		gfx_text(bx + S(56), y + (bh - S(19)) / 2, S(72), n, TX_BOLD, S(19), AL_CENTER);
		ui_button(bx + S(128), y, S(56), bh, "+", BTN_OUTLINE, S(20), A_SS_INC, 0);
		y += bh + gap;
	}
	char cb[200];
	snprintf(cb, sizeof(cb), "From collection: %s \xE2\x96\xBE", A.cfg.rule_collection[0] ? A.cfg.rule_collection_name : "none");
	ui_button(x, y, w, bh, cb, A.cfg.rule_collection[0] ? BTN_SELECTED : BTN_THIN, S(15), A_SS_COLL, 0);
	y += bh + gap;
	if (A.cfg.rule_collection[0]) {
		gfx_text_box(x, y, w, S(44),
		             "The collection's own filters decide what's eligible. Change them in Readeck; they apply at the next sync.",
		             TX_ITALIC, S(13), false, false);
		y += S(44) + gap;
	} else {
		gfx_text(x, y, w, "From", 0, lab, AL_LEFT);
		y += S(22);
		const char* pools[3] = { "Unread", "+ In progress", "All unarchived" };
		ui_segmented(x, y, w, bh, pools, 3, (int) A.cfg.pool, S(15), A_SS_POOL);
		y += bh + gap;
		char lb[160];
		snprintf(lb, sizeof(lb), "Label: %s \xE2\x96\xBE", A.cfg.rule_label[0] ? A.cfg.rule_label : "any");
		ui_button(x, y, w / 2 - S(3), bh, lb, BTN_THIN, S(15), A_SS_LABEL, 0);
		toggle_btn(x + w / 2 + S(3), y, w / 2 - S(3), bh, "\xE2\x98\x85 Favourites only", A.cfg.rule_favs, A_SS_FAVS);
		y += bh + gap;
	}
	if (A.cfg.rule == RULE_RANDOM) {
		gfx_text(x, y + (bh - lab) / 2, S(130), "Reshuffle", 0, lab, AL_LEFT);
		const char* sh[3] = { "Every sync", "Daily", "Never" };
		ui_segmented(x + S(130), y, w - S(130), bh, sh, 3, (int) A.cfg.shuffle, S(14), A_SS_SHUFFLE);
		y += bh + gap;
	}
	toggle_btn(x, y, w, bh, "Download article images", A.cfg.download_images, A_SS_IMAGES);
	y += bh + gap;
	ui_hline(x, y, w, 1, 0xBB);
	y += gap;
	gfx_text(x, y + S(14), w / 2, "Default at the end of an article", 0, lab, AL_LEFT);
	toggle_btn(x + w - S(210), y, S(210), bh, A.cfg.show_end_screen ? "Show end screen" : "End screen off",
	           A.cfg.show_end_screen, A_SS_ENDSCREEN);
	y += bh + S(6);
	const char* fin[3] = { "Read + archive", "Read + keep", "Leave as is" };
	ui_segmented(x, y, w, bh, fin, 3, (int) A.cfg.finish, S(14), A_SS_FINISH);
	y += bh + S(4);
	gfx_text(x, y, w,
	         A.cfg.show_end_screen ? "Page past the end to see these options; page-forward again takes the default."
	                               : "Paging past the end applies the default straight away.",
	         TX_ITALIC, S(13), AL_LEFT);
	y += S(24);
	char so[64];
	if (A.cfg.sync_open_after_min > 0)
		snprintf(so, sizeof(so), "Sync on open (if %d+ min)", A.cfg.sync_open_after_min);
	else snprintf(so, sizeof(so), "Sync on open");
	toggle_btn(x, y, w / 2 - S(3), bh, so, A.cfg.sync_on_start, A_SS_ONOPEN);
	toggle_btn(x + w / 2 + S(3), y, w / 2 - S(3), bh, "Sync on exit", A.cfg.sync_on_exit, A_SS_ONEXIT);

	/* preview + sync now */
	int  fy = G.H - S(76);
	ui_hline(0, fy, G.W, S(2), 0x00);
	int  most = A.cfg.rule == RULE_ALL ? A.cfg.max_articles : A.cfg.rule_count;
	int  pool = count_pool(), kept = pool < most ? pool : most;
	bool capped = A.cfg.rule == RULE_ALL && pool > most;
	int  pinned = 0, inprog = 0;
	for (size_t i = 0; i < A.st.count; i++) {
		rk_item* it = &A.st.items[i];
		pinned += it->pinned;
		inprog += !it->pinned && it->progress > 0 && it->progress < 100 && !it->excluded;
	}
	char rule[160], pv[300];
	rule_summary(&A.cfg, rule, sizeof(rule));
	if (A.cfg.rule_collection[0] && !pool)
		snprintf(pv, sizeof(pv), "Keeps %s, plus %d pinned and %d in progress. Sync to read the collection.", rule, pinned, inprog);
	else if (A.st.count)
		snprintf(pv, sizeof(pv), "Keeps %d%s (%s) of %d, plus %d pinned and %d in progress.", kept, capped ? ", your limit," : "", rule, pool, pinned, inprog);
	else snprintf(pv, sizeof(pv), "Keeps %s, plus pinned and in-progress articles. Sync to see numbers.", rule);
	gfx_text_box(x, fy + S(12), w - S(150), S(56), pv, 0, S(14), false, false);
	ui_button(G.W - S(24) - S(130), fy + S(14), S(130), S(48), "Sync now", BTN_PRIMARY, S(16), A_SS_SYNCNOW, 0);

	if (A.ov == OV_COLLECTION) {
		ui_hit(0, 0, G.W, G.H, A_OV_CLOSE, 0);
		int top = S(110), px0 = S(40), pw = G.W - S(80), ph = G.H - top - S(80);
		gfx_fill(px0 + S(6), top + S(6), pw, ph, 0x00);
		gfx_fill(px0, top, pw, ph, 0xFF);
		gfx_frame(px0, top, pw, ph, S(2), 0x00);
		gfx_text(px0 + S(18), top + S(16), pw - S(140), "Sync from a collection", TX_BOLD, S(17), AL_LEFT);
		ui_button(px0 + pw - S(110), top + S(8), S(96), S(44), "Close", BTN_THIN, S(15), A_OV_CLOSE, 0);
		int yy = top + S(64);
		ui_button(px0 + S(18), yy, pw - S(36), S(52), "None: use the filters on this screen",
		          A.cfg.rule_collection[0] ? BTN_THIN : BTN_SELECTED, S(15), A_COLL_NONE, 0);
		yy += S(64);
		int i = 0;
		for (jval* c = A.colls ? A.colls->child : NULL; c && yy + S(60) < top + ph - S(70); c = c->next, i++) {
			const char* id   = json_str(c, "id", "");
			const char* name = json_str(c, "name", "(unnamed)");
			bool        sel  = !strcmp(id, A.cfg.rule_collection);
			gfx_frame(px0 + S(18), yy + S(16), S(24), S(24), 2, 0x00);
			if (sel) gfx_fill(px0 + S(23), yy + S(21), S(14), S(14), 0x00);
			gfx_text(px0 + S(58), yy + S(18), pw - S(80), name, sel ? TX_BOLD : 0, S(17), AL_LEFT);
			ui_hline(px0 + S(18), yy + S(56) - 1, pw - S(36), 1, 0xDD);
			ui_hit(px0, yy, pw, S(56), A_COLL_PICK, i);
			yy += S(56);
		}
		const char* msg = A.coll_msg[0] ? A.coll_msg
		                  : (A.colls && !A.colls->child) ? "No collections yet. Save a search as a collection in Readeck first."
		                                                 : "Only bookmarks in the collection are eligible; pick, how many and reshuffle still apply.";
		gfx_text_box(px0 + S(18), top + ph - S(66), pw - S(36), S(56), msg, TX_ITALIC, S(13), false, false);
	}
}

static void collections_open(void)
{
	A.coll_msg[0] = '\0';
	json_free(A.colls);
	A.colls = NULL;
	app_status("Asking Readeck for your collections\xE2\x80\xA6");
	if (!app_wifi()) {
		snprintf(A.coll_msg, sizeof(A.coll_msg), "Wi-Fi isn't connected. Collections are listed live from the server.");
	} else {
		api_ctx a;
		api_init(&a, &A.cfg, A.tmp);
		A.colls = api_collections(&a);
		if (!A.colls)
			snprintf(A.coll_msg, sizeof(A.coll_msg),
			         a.last.status ? "Readeck answered HTTP %d for collections." : "Couldn't reach your Readeck server.", a.last.status);
	}
	app_wifi_done();
	A.ov = OV_COLLECTION;
}

void ss_action(const hit* h)
{
	int i;
	if (A.ov == OV_COLLECTION) {
		if (h->action == A_COLL_NONE) {
			A.cfg.rule_collection[0] = A.cfg.rule_collection_name[0] = '\0';
		} else if (h->action == A_COLL_PICK) {
			int k = 0;
			for (jval* c = A.colls ? A.colls->child : NULL; c; c = c->next, k++)
				if (k == h->arg) {
					snprintf(A.cfg.rule_collection, sizeof(A.cfg.rule_collection), "%s", json_str(c, "id", ""));
					snprintf(A.cfg.rule_collection_name, sizeof(A.cfg.rule_collection_name), "%s", json_str(c, "name", ""));
				}
		}
		A.ov = OV_NONE;
		app_save_settings();
		app_redraw(false);
		return;
	}
	switch (h->action) {
	case A_SS_COLL: collections_open(); app_redraw(false); return;
	case A_SS_BACK: app_set_screen(SCR_LIBRARY); return;
	case A_SS_DEVICE: app_set_screen(SCR_DEVICE); return;
	case A_SS_MODE: A.cfg.rule = (rule_mode) h->arg; break;
	case A_SS_DEC:
	case A_SS_INC: {
		bool       all = A.cfg.rule == RULE_ALL;
		const int* v   = all ? LIMITS : COUNTS;
		int        n = all ? NLIMITS : NCOUNTS, *cur = all ? &A.cfg.max_articles : &A.cfg.rule_count;
		for (i = 0; i < n && v[i] < *cur; i++) {}
		i += h->action == A_SS_INC ? (i < n && v[i] == *cur ? 1 : 0) : -1;
		if (i < 0) i = 0;
		if (i >= n) i = n - 1;
		*cur = v[i];
		break;
	}
	case A_SS_POOL: A.cfg.pool = (rule_pool) h->arg; break;
	case A_SS_LABEL: A.label_for = LABEL_FOR_RULE; A.label_page = 0; A.ov = OV_LABEL_PICK; break;
	case A_SS_FAVS: A.cfg.rule_favs = !A.cfg.rule_favs; break;
	case A_SS_SHUFFLE: A.cfg.shuffle = (rule_shuffle) h->arg; break;
	case A_SS_IMAGES: A.cfg.download_images = !A.cfg.download_images; break;
	case A_SS_FINISH: A.cfg.finish = (finish_action) h->arg; break;
	case A_SS_ENDSCREEN: A.cfg.show_end_screen = !A.cfg.show_end_screen; break;
	case A_SS_ONOPEN: A.cfg.sync_on_start = !A.cfg.sync_on_start; break;
	case A_SS_ONEXIT: A.cfg.sync_on_exit = !A.cfg.sync_on_exit; break;
	case A_SS_SYNCNOW:
		app_save_settings();
		A.screen = SCR_LIBRARY;
		lib_build_visible();
		app_sync(true);
		return;
	}
	app_save_settings();
	app_redraw(false);
}

/* ------------------------------------------------------------ device settings */

static char dv_msg[300];
static bool update_ready; /* an update is unpacked: the button becomes Relaunch */

static void storage(size_t* text, size_t* img)
{
	*text = *img = 0;
	for (size_t i = 0; i < A.st.count; i++) {
		rk_item* it = &A.st.items[i];
		if (!it->downloaded) continue;
		char p[1200];
		struct stat sb = { 0 };
		store_article_path(&A.st, it->id, p, sizeof(p));
		if (!stat(p, &sb)) *text += (size_t) sb.st_size;
		size_t total = store_measure(&A.st, it);
		*img += total > (size_t) sb.st_size ? total - (size_t) sb.st_size : 0;
	}
}

static void mb(size_t b, char* out, size_t n)
{
	if (b < 1024 * 1024) snprintf(out, n, "%zu KB", b / 1024);
	else snprintf(out, n, "%.1f MB", (double) b / (1024.0 * 1024.0));
}

void dv_draw(void)
{
	int y = ui_header("Device", "\xE2\x80\xB9 Sync settings", A_DV_BACK, NULL, 0, NULL, NULL);
	int x = S(24), w = G.W - S(48), bh = S(46);
	y += S(12);
	/* server row */
	gfx_frame(x, y, w, S(62), 2, 0x00);
	gfx_text(x + S(14), y + S(8), w - S(60), "Server", TX_BOLD, S(16), AL_LEFT);
	char sv[600];
	snprintf(sv, sizeof(sv), "%s%s%s%s", A.cfg.server[0] ? A.cfg.server : "not set up",
	         A.st.server_version && A.st.server_version[0] ? " \xC2\xB7 Readeck " : "", A.st.server_version ? A.st.server_version : "",
	         A.cfg.token[0] ? " \xC2\xB7 signed in" : " \xC2\xB7 not signed in");
	gfx_text(x + S(14), y + S(34), w - S(60), sv, TX_ITALIC, S(13), AL_LEFT);
	gfx_text(x + w - S(36), y + S(18), S(24), "\xE2\x80\xBA", 0, S(22), AL_LEFT);
	ui_hit(x, y, w, S(62), A_DV_SERVER, 0);
	y += S(62) + S(14);

	size_t t, im;
	storage(&t, &im);
	char a[32], b[32], line[200];
	mb(t, a, sizeof(a));
	mb(im, b, sizeof(b));
	snprintf(line, sizeof(line), "%s text, %s images", a, b);
	gfx_text(x, y, w / 3, "Storage", 0, S(14), AL_LEFT);
	gfx_text(x + w / 3, y, w * 2 / 3, line, 0, S(14), AL_RIGHT);
	y += S(24);
	gfx_frame(x, y, w, S(12), 1, 0x00);
	size_t total = t + im ? t + im : 1;
	size_t cap   = total > 200u * 1024 * 1024 ? total : 200u * 1024 * 1024;
	int    tw    = (int) ((double) t / (double) cap * (w - 2)), iw = (int) ((double) im / (double) cap * (w - 2));
	gfx_fill(x + 1, y + 1, tw, S(12) - 2, 0x00);
	for (int i = 0; i < iw; i += 5) gfx_fill(x + 1 + tw + i, y + 1, 2, S(12) - 2, 0x00);
	y += S(20);
	ui_button(x, y, w / 2 - S(3), bh, "Clear images", BTN_THIN, S(14), A_DV_CLEAR_IMG, 0);
	ui_button(x + w / 2 + S(3), y, w / 2 - S(3), bh, "Clear all downloads", BTN_THIN, S(14), A_DV_CLEAR_ALL, 0);
	y += bh + S(14);

	gfx_text(x, y, w, "Background sync while the Kindle sleeps", 0, S(14), AL_LEFT);
	y += S(22);
	const char* sc[3] = { "Off", "Nightly 3 am", "Every 6 hours" };
	ui_segmented(x, y, w, bh, sc, 3, (int) A.cfg.schedule, S(14), A_DV_SCHED);
	y += bh + S(14);
	gfx_text(x, y, w, "When I exit Readeck, go to", 0, S(14), AL_LEFT);
	y += S(22);
	const char* ex[2] = { "Kindle home", "Where I came from" };
	ui_segmented(x, y, w, bh, ex, 2, A.cfg.exit_to_home ? 0 : 1, S(14), A_DV_EXIT);
	y += bh + S(14);
	char wl[120];
	snprintf(wl, sizeof(wl), "%sTurn Wi-Fi off after a sync, if Readeck turned it on", A.cfg.wifi_off_after_sync ? "\xE2\x9C\x93 " : "");
	ui_button(x, y, w, bh, wl, A.cfg.wifi_off_after_sync ? BTN_SELECTED : BTN_OUTLINE, S(14), A_DV_WIFI, 0);
	y += bh + S(14);
	ui_hline(x, y, w, 1, 0xBB);
	y += S(12);
	gfx_text(x, y, w - S(200), "Readeck for Kindle " VERSION, 0, S(15), AL_LEFT);
	gfx_text(x, y + S(24), w - S(200), A.cfg.update_repo[0] ? "Checks the project's GitHub releases" : "Set update_repo in config.ini to enable updates",
	         TX_ITALIC, S(13), AL_LEFT);
	if (update_ready) ui_button(x + w - S(190), y, S(190), bh, "Relaunch", BTN_SELECTED, S(14), A_DV_RELAUNCH, 0);
	else ui_button(x + w - S(190), y, S(190), bh, "Check for update", BTN_OUTLINE, S(14), A_DV_UPDATE, 0);
	y += bh + S(14);
	ui_button(x, y, S(160), bh, "Show log", BTN_THIN, S(14), A_DV_LOG, 0);
	if (dv_msg[0]) gfx_text_box(x, G.H - S(70), w, S(60), dv_msg, TX_ITALIC, S(13), false, false);
}

/* Write the scheduler flag the launcher's background helper reads */
static void write_schedule(void)
{
	char p[1100];
	snprintf(p, sizeof(p), "%s/schedule", A.cfg.data_dir);
	const char* v = A.cfg.schedule == SCHED_NIGHTLY ? "nightly\n" : A.cfg.schedule == SCHED_6H ? "6h\n" : "off\n";
	write_file_atomic(p, v, strlen(v));
	/* and start the helper at boot while it's on (an upstart job; Off removes it) */
	char cmd[1300];
	snprintf(cmd, sizeof(cmd), "sh '%s/bin/bootjob.sh' %s >>/tmp/readeck-kindle.log 2>&1", A.cfg.base_dir,
	         A.cfg.schedule == SCHED_OFF ? "remove" : "install");
	if (system(cmd)) fprintf(stderr, "readeck: couldn't %s the boot job for background sync\n", A.cfg.schedule == SCHED_OFF ? "remove" : "add");
}

/* "0.5.1" > "0.5.0"? Builds without a version ("dev") take any release. */
static int version_cmp(const char* a, const char* b)
{
	if (!isdigit((unsigned char) *b)) return isdigit((unsigned char) *a) ? 1 : strcmp(a, b) != 0;
	if (!isdigit((unsigned char) *a)) return -1;
	while (*a || *b) {
		long x = strtol(a, (char**) &a, 10), y = strtol(b, (char**) &b, 10);
		if (x != y) return x > y ? 1 : -1;
		if (*a == '.') a++;
		if (*b == '.') b++;
		if (!isdigit((unsigned char) *a) || !isdigit((unsigned char) *b)) break;
	}
	return 0;
}

static void check_update(void)
{
	if (!A.cfg.update_repo[0]) {
		snprintf(dv_msg, sizeof(dv_msg), "No update source set. Add update_repo = owner/repo to config.ini.");
		return;
	}
	app_status("Checking for updates\xE2\x80\xA6");
	if (!app_wifi()) { snprintf(dv_msg, sizeof(dv_msg), "Wi-Fi isn't connected."); return; }
	http_ctx h = { .curl_path = A.cfg.curl, .tmp_dir = A.tmp, .timeout_s = 30 };
	char     url[600];
	snprintf(url, sizeof(url), "https://api.github.com/repos/%s/releases/latest", A.cfg.update_repo);
	http_resp r;
	if (http_request(&h, "GET", url, NULL, NULL, &r) || r.status != 200) {
		snprintf(dv_msg, sizeof(dv_msg), "Couldn't check (%s).", r.status ? "GitHub said no" : http_error_text(&r));
		http_resp_free(&r);
		return;
	}
	jval* v = json_parse(r.body);
	http_resp_free(&r);
	const char* tag = json_str(v, "tag_name", "");
	const char* t   = *tag == 'v' ? tag + 1 : tag;
	if (!*t || version_cmp(t, VERSION) <= 0) {
		snprintf(dv_msg, sizeof(dv_msg), "You're up to date (%s).", VERSION);
		json_free(v);
		return;
	}
	/* the zip, and the SHA-256 that CI publishes next to it (readeck-kindle.sha256: no ".zip" in
	 * the name, since v0.5.0 and older take any asset with ".zip" in it for the zip) */
	const char* asset = NULL;
	char        zip_name[200] = "";
	jval*       as            = json_get(v, "assets");
	for (jval* a = as ? as->child : NULL; a; a = a->next) {
		const char* n = json_str(a, "name", "");
		size_t      l = strlen(n);
		if (l > 4 && !strcmp(n + l - 4, ".zip")) { asset = json_str(a, "browser_download_url", NULL); snprintf(zip_name, sizeof(zip_name), "%s", n); }
	}
	const char* sum_asset = NULL;
	for (jval* a = as ? as->child : NULL; a && zip_name[0]; a = a->next) {
		char want[220];
		snprintf(want, sizeof(want), "%.*s.sha256", (int) strlen(zip_name) - 4, zip_name);
		if (!strcmp(json_str(a, "name", ""), want)) sum_asset = json_str(a, "browser_download_url", NULL);
	}
	if (!asset) { snprintf(dv_msg, sizeof(dv_msg), "%s is out, but has no zip to install.", tag); json_free(v); return; }
	if (!sum_asset) {
		snprintf(dv_msg, sizeof(dv_msg), "%s is out, but has no checksum, so it isn't installed. Update over USB instead.", tag);
		json_free(v);
		return;
	}
	app_status("Downloading the update\xE2\x80\xA6");
	char want[80] = "";
	if (http_request(&h, "GET", sum_asset, NULL, NULL, &r) || r.status != 200 || !r.body) {
		snprintf(dv_msg, sizeof(dv_msg), "Download failed.");
		http_resp_free(&r);
		json_free(v);
		return;
	}
	sscanf(r.body, "%64[0-9a-fA-F]", want);
	http_resp_free(&r);
	char zip[600];
	snprintf(zip, sizeof(zip), "%s/update.zip", A.tmp);
	h.timeout_s = 300; /* a few MB over slow Wi-Fi */
	if (http_request(&h, "GET", asset, NULL, zip, &r) || r.status != 200) {
		snprintf(dv_msg, sizeof(dv_msg), "Download failed.");
		http_resp_free(&r);
		json_free(v);
		return;
	}
	http_resp_free(&r);
	char got[65] = "";
	for (char* c = want; *c; c++) *c = (char) tolower((unsigned char) *c);
	if (strlen(want) != 64 || sha256_file(zip, got) || strcmp(got, want)) {
		fprintf(stderr, "readeck: update checksum mismatch: want %s, got %s\n", want, got);
		snprintf(dv_msg, sizeof(dv_msg), "The download was damaged (checksum mismatch), so nothing was installed. Try again.");
		unlink(zip);
		json_free(v);
		return;
	}
	app_status("Installing\xE2\x80\xA6");
	char cmd[3000];
	snprintf(cmd, sizeof(cmd), "sh '%s/bin/apply-update.sh' '%s' '%s' '%s' >>/tmp/readeck-kindle.log 2>&1", A.cfg.base_dir, zip,
	         A.cfg.base_dir, A.tmp);
	int st = system(cmd);
	int rc = st == -1 ? -1 : WIFEXITED(st) ? WEXITSTATUS(st) : -1;
	unlink(zip);
	if (rc == 0) snprintf(dv_msg, sizeof(dv_msg), "Installed %s. Tap Relaunch to start it.", tag);
	else if (rc == 2) snprintf(dv_msg, sizeof(dv_msg), "%s's zip isn't a Readeck build. Nothing was installed.", tag);
	else snprintf(dv_msg, sizeof(dv_msg), "Couldn't install %s; the current version was kept.", tag);
	update_ready = rc == 0;
	json_free(v);
}

void dv_action(const hit* h)
{
	dv_msg[0] = '\0';
	switch (h->action) {
	case A_DV_BACK: app_set_screen(SCR_SYNC_SETTINGS); return;
	case A_DV_SERVER: server_open(); app_set_screen(SCR_SERVER); return;
	case A_DV_CLEAR_IMG:
		if (app_syncing()) { snprintf(dv_msg, sizeof(dv_msg), "A sync is running \xE2\x80\x94 try again when it finishes."); break; }
		for (size_t i = 0; i < A.st.count; i++) {
			char p[1200], cmd[1300];
			store_image_dir(&A.st, A.st.items[i].id, p, sizeof(p));
			snprintf(cmd, sizeof(cmd), "rm -rf '%s'", p);
			if (system(cmd)) {}
			A.st.items[i].images_done = false; /* so they come back once downloads are on again */
			A.st.items[i].image_tries = 0;
			if (A.st.items[i].downloaded) store_measure(&A.st, &A.st.items[i]);
		}
		store_save(&A.st);
		A.cfg.download_images = false;
		snprintf(dv_msg, sizeof(dv_msg), "Images cleared. Image downloads are now off; switch them back on in Sync settings and the next sync fetches them again.");
		break;
	case A_DV_CLEAR_ALL:
		if (app_syncing()) { snprintf(dv_msg, sizeof(dv_msg), "A sync is running \xE2\x80\x94 try again when it finishes."); break; }
		for (size_t i = 0; i < A.st.count; i++) store_delete_files(&A.st, &A.st.items[i]);
		store_save(&A.st);
		snprintf(dv_msg, sizeof(dv_msg), "All downloads cleared. The next sync fetches what the rule keeps.");
		break;
	case A_DV_SCHED:
		A.cfg.schedule = (sync_schedule) h->arg;
		write_schedule();
		if (A.cfg.schedule != SCHED_OFF)
			snprintf(dv_msg, sizeof(dv_msg), "Runs while Readeck is closed, if your Kindle allows waking on a timer.");
		break;
	case A_DV_EXIT: A.cfg.exit_to_home = h->arg == 0; break;
	case A_DV_WIFI: A.cfg.wifi_off_after_sync = !A.cfg.wifi_off_after_sync; break;
	case A_DV_UPDATE: check_update(); app_wifi_done(); break;
	case A_DV_RELAUNCH: {
		/* readeck.sh swaps in the staged files after we exit; this flag tells it to start us again
		 * straight away instead of handing the screen back to the Kindle */
		char p[1200];
		snprintf(p, sizeof(p), "%s/relaunch", A.tmp);
		FILE* f = fopen(p, "w");
		if (f) fclose(f);
		app_status("Restarting Readeck\xE2\x80\xA6");
		A.running = false;
		return;
	}
	case A_DV_LOG: A.prev_screen = SCR_DEVICE; A.screen = SCR_LOG; app_redraw(true); return;
	}
	app_save_settings();
	app_redraw(false);
}

/* ------------------------------------------------------------ server setup */

#define SETUP_PORT 8080

void server_open(void)
{
	snprintf(A.srv_server, sizeof(A.srv_server), "%s", A.cfg.server[0] ? A.cfg.server : "https://");
	A.srv_token[0]  = '\0';
	A.srv_focus     = 0;
	A.srv_stage     = 0;
	A.srv_msg[0]    = '\0';
	A.srv_use_token = false;
	A.ip[0]         = '\0';
	{
		unsigned seed = (unsigned) time(NULL) ^ (unsigned) getpid();
		FILE*    r    = fopen("/dev/urandom", "rb");
		if (r) { if (fread(&seed, sizeof(seed), 1, r) != 1) {} fclose(r); }
		snprintf(A.setup_pin, sizeof(A.setup_pin), "%04u", seed % 10000u);
		if (getenv("RK_SETUP_PIN")) snprintf(A.setup_pin, sizeof(A.setup_pin), "%.4s", getenv("RK_SETUP_PIN")); /* tests */
	}
	if (!dev_ip(A.ip, sizeof(A.ip)) && setupd_start(SETUP_PORT) >= 0) {
		dev_firewall(SETUP_PORT, true);
		input_watch_fd(setupd_fd());
	}
}

void server_close(void)
{
	if (setupd_fd() >= 0) {
		dev_firewall(SETUP_PORT, false);
		setupd_stop();
		input_watch_fd(-1);
	}
}

static void field(int x, int y, int w, const char* label, const char* value, bool focus, bool secret, int act, int arg)
{
	gfx_text(x, y, w, label, 0, S(14), AL_LEFT);
	y += S(22);
	int h = S(50);
	gfx_frame(x, y, w, h, focus ? S(3) : 2, 0x00);
	char shown[600];
	if (secret) {
		size_t n = strlen(value);
		if (n > 6) snprintf(shown, sizeof(shown), "%.4s\xE2\x80\xA6%s (%zu characters)", value, value + n - 2, n);
		else snprintf(shown, sizeof(shown), "%s", value);
	} else snprintf(shown, sizeof(shown), "%s", value);
	int tw = gfx_text(x + S(12), y + (h - S(17)) / 2, w - S(30), focus ? ui_tail(shown, w - S(30), 0, S(17)) : shown, 0, S(17), AL_LEFT);
	if (focus) gfx_fill(x + S(12) + tw + S(2), y + S(12), 2, h - S(24), 0x00);
	ui_hit(x, y - S(22), w, h + S(22), act, arg);
}

static const char* const KB_ROWS[2][3] = {
	{ "qwertyuiop", "asdfghjkl", "zxcvbnm" },
	{ "1234567890", "-/:;()$&@\"", ".,?!'#%*+=" },
};
enum { K_SHIFT = 1000, K_BACK, K_SYM, K_SPACE, K_DOTCOM, K_NEXT, K_DOT, K_SLASH };

void keyboard_draw(int y, int h)
{
	gfx_fill(0, y, G.W, h, 0xF0);
	gfx_fill(0, y, G.W, S(2), 0x00);
	int kh = (h - S(16) - S(6) * 3) / 4, kw = S(55), gap = S(5);
	int ky = y + S(8);
	for (int r = 0; r < 3; r++) {
		const char* row = KB_ROWS[A.kb_sym][r];
		int         n   = (int) strlen(row);
		int         extra = r == 2 ? (S(76) + gap) * 2 : 0;
		int         x   = (G.W - (n * kw + (n - 1) * gap + extra)) / 2;
		if (r == 2) {
			ui_button(x, ky, S(76), kh, "\xE2\x87\xA7", A.kb_shift ? BTN_SELECTED : BTN_THIN, S(18), A_SV_KEY, K_SHIFT);
			x += S(76) + gap;
		}
		for (int i = 0; i < n; i++) {
			char c[2] = { row[i], 0 };
			if (A.kb_shift && c[0] >= 'a' && c[0] <= 'z') c[0] = (char) (c[0] - 32);
			gfx_fill(x, ky, kw, kh, 0xFF);
			ui_button(x, ky, kw, kh, c, BTN_THIN, S(18), A_SV_KEY, (unsigned char) c[0]);
			x += kw + gap;
		}
		if (r == 2) ui_button(x, ky, S(76), kh, "\xE2\x8C\xAB", BTN_THIN, S(18), A_SV_KEY, K_BACK);
		ky += kh + S(6);
	}
	struct { const char* l; int w, k; bool dark; } last[] = {
		{ A.kb_sym ? "abc" : "?123", 76, K_SYM, false }, { ".", 46, K_DOT, false }, { "/", 46, K_SLASH, false },
		{ "space", 170, K_SPACE, false }, { ".com", 72, K_DOTCOM, false }, { "Next", 92, K_NEXT, true },
	};
	int tot = 0;
	for (int i = 0; i < 6; i++) tot += S(last[i].w) + (i ? gap : 0);
	int x = (G.W - tot) / 2;
	for (int i = 0; i < 6; i++) {
		gfx_fill(x, ky, S(last[i].w), kh, 0xFF);
		ui_button(x, ky, S(last[i].w), kh, last[i].l, last[i].dark ? BTN_PRIMARY : BTN_THIN, S(16), A_SV_KEY, last[i].k);
		x += S(last[i].w) + gap;
	}
}

bool keyboard_is_enter(int key) { return key == K_NEXT; }

void keyboard_type(char* buf, size_t n, int key)
{
	size_t len = strlen(buf);
	const char* add = NULL;
	char        one[2] = { 0, 0 };
	switch (key) {
	case K_SHIFT: A.kb_shift = !A.kb_shift; return;
	case K_SYM: A.kb_sym = !A.kb_sym; return;
	case K_BACK:
		while (len && (buf[len - 1] & 0xC0) == 0x80) len--;
		if (len) buf[--len] = '\0';
		buf[len] = '\0';
		return;
	case K_SPACE: add = " "; break;
	case K_DOTCOM: add = ".com"; break;
	case K_DOT: add = "."; break;
	case K_SLASH: add = "/"; break;
	case K_NEXT: return;
	default:
		one[0] = (char) key;
		add    = one;
		A.kb_shift = false;
	}
	if (len + strlen(add) + 1 < n) strcat(buf, add);
}

void server_draw(void)
{
	const char* back = A.prev_screen == SCR_DEVICE ? "\xE2\x80\xB9 Device" : "\xE2\x80\xB9 Library";
	int y = ui_header("Server", back, A_SV_BACK, NULL, 0, NULL, NULL);
	int x = S(24), w = G.W - S(48);
	y += S(14);
	bool kb = A.srv_stage == 0;
	field(x, y, w, "Server address", A.srv_server, A.srv_focus == 0 && kb, false, A_SV_FOCUS, 0);
	y += S(82);
	if (A.srv_use_token) {
		field(x, y, w, "API token (Readeck \xE2\x86\x92 Profile \xE2\x86\x92 API tokens)", A.srv_token, A.srv_focus == 1 && kb, A.srv_focus != 1, A_SV_FOCUS, 1);
		y += S(82);
	}
	if (A.srv_stage == 3) {
		int  ph = S(190);
		char line[900];
		gfx_frame(x, y, w, ph, S(2), 0x00);
		gfx_text(x + S(16), y + S(14), w - S(32), "Switch and lose unsent changes?", TX_BOLD, S(17), AL_LEFT);
		snprintf(line, sizeof(line), "%d article%s on this Kindle still %s changes that haven't gone to %s. Switching removes them, along with that library.",
		         A.srv_unsent, A.srv_unsent == 1 ? "" : "s", A.srv_unsent == 1 ? "has" : "have",
		         A.st.owner_server[0] ? A.st.owner_server : "your old account");
		gfx_text_box(x + S(16), y + S(44), w - S(32), S(80), line, 0, S(14), false, false);
		int bw = (w - S(40)) / 2;
		ui_button(x + S(16), y + S(128), bw, S(48), "Keep the old server", BTN_PRIMARY, S(15), A_SV_STAY, 0);
		ui_button(x + S(24) + bw, y + S(128), bw, S(48), "Switch and lose them", BTN_THIN, S(15), A_SV_SWITCH, 0);
		y += ph + S(10);
	} else if (A.srv_stage == 1) {
		int ph = S(176);
		gfx_frame(x, y, w, ph, S(2), 0x00);
		ui_qr(A.flow.verify_uri_complete, x + S(16), y + S(16), ph - S(32));
		int tx = x + ph, tw = w - ph - S(16);
		char line[700];
		snprintf(line, sizeof(line), "Scan with your phone, or open %s and enter:", A.flow.verify_uri);
		int th = gfx_text_box(tx, y + S(16), tw, S(80), line, 0, S(14), false, true);
		gfx_text_box(tx, y + S(16), tw, S(80), line, 0, S(14), false, false);
		gfx_text(tx, y + S(24) + th, tw, A.flow.user_code, TX_BOLD, S(30), AL_LEFT);
		long left = A.flow.expires_at - (long) time(NULL);
		snprintf(line, sizeof(line), "Waiting for approval\xE2\x80\xA6 code expires in %ld:%02ld", left > 0 ? left / 60 : 0, left > 0 ? left % 60 : 0);
		gfx_text(tx, y + S(30) + th + S(40), tw, line, TX_ITALIC, S(13), AL_LEFT);
		y += ph + S(10);
		ui_button(x, y, w, S(48), "Cancel", BTN_THIN, S(15), A_SV_CANCEL, 0);
		y += S(58);
	} else {
		ui_button(x, y, S(250), S(50), A.srv_use_token ? "Save token" : "Connect with Readeck", BTN_PRIMARY, S(16), A_SV_CONNECT, 0);
		ui_button(x + S(262), y, w - S(262), S(50), A.srv_use_token ? "Approve from my phone instead" : "Use an API token instead",
		          BTN_PLAIN, S(14), A_SV_TOGGLE_TOKEN, 0);
		y += S(60);
	}
	const char* msg = A.srv_msg[0] ? A.srv_msg
	                  : A.srv_use_token ? "The token is stored on this Kindle only (data/token, readable by root)."
	                                    : "No password needed: you approve this Kindle in Readeck, on your phone or computer.";
	gfx_text_box(x, y, w, S(60), msg, TX_ITALIC, S(14), false, false);
	if (A.cfg.token[0] && A.srv_stage != 1 && A.srv_stage != 3) ui_button(x + w - S(150), y + S(40), S(150), S(44), "Sign out", BTN_THIN, S(14), A_SV_SIGNOUT, 0);

	int kbh = kb ? S(250) : 0;
	int ty  = G.H - kbh - S(36);
	ui_hline(0, ty, G.W, 1, 0xBB);
	char tip[200];
	if (setupd_fd() >= 0)
		snprintf(tip, sizeof(tip), "Or type on your phone instead: open http://%s:%d and enter code %s.", A.ip, SETUP_PORT, A.setup_pin);
	else snprintf(tip, sizeof(tip), "Connect to Wi-Fi to set this up from your phone instead.");
	gfx_text(x, ty + S(10), w, tip, TX_ITALIC, S(13), AL_LEFT);
	if (kb) keyboard_draw(G.H - kbh, kbh);
}

/* Signed in. If that's another server or account, the library here isn't its library: empty it, but
 * ask first when that would lose changes that were never sent. */
static void server_done(const char* token, bool confirmed)
{
	if (!A.st.owner_server[0] && A.st.count) snprintf(A.st.owner_server, sizeof(A.st.owner_server), "%s", A.cfg.server);
	rk_config to = A.cfg;
	snprintf(to.token, sizeof(to.token), "%s", token);
	snprintf(to.server, sizeof(to.server), "%s", A.srv_server);
	config_normalise_server(to.server);
	/* can't tell (-1): go on, the sync checks again and refuses rather than lose anything */
	if (confirmed || sync_check_library(&to, &A.st, A.tmp) == 1) {
		A.srv_unsent = confirmed ? 0 : store_unsent(&A.st);
		if (A.srv_unsent) {
			if (token != A.srv_new_token) snprintf(A.srv_new_token, sizeof(A.srv_new_token), "%s", token);
			A.srv_stage  = 3;
			A.srv_msg[0] = '\0';
			app_redraw(true);
			return;
		}
		app_status("Switching server\xE2\x80\xA6");
		store_reset(&A.st);
		store_save(&A.st);
		A.item = NULL;
		A.rid[0] = A.item_id[0] = '\0';
		A.lib_filter = 0;
		A.lib_page   = 0;
		/* a collection is known by its id on the old server */
		A.cfg.rule_collection[0] = A.cfg.rule_collection_name[0] = '\0';
	}
	snprintf(A.cfg.token, sizeof(A.cfg.token), "%s", token);
	snprintf(A.cfg.server, sizeof(A.cfg.server), "%s", A.srv_server);
	config_normalise_server(A.cfg.server);
	app_save_settings();
	A.srv_stage = 2;
	snprintf(A.srv_msg, sizeof(A.srv_msg), "\xE2\x9C\x93 Connected to %s. Syncing your reading list\xE2\x80\xA6", A.cfg.server);
	app_redraw(false);
	server_close();
	A.screen = SCR_LIBRARY;
	lib_build_visible();
	app_sync(true);
}

static void connect(void)
{
	config_normalise_server(A.srv_server);
	if (!A.srv_server[0] || !strcmp(A.srv_server, "https://")) {
		snprintf(A.srv_msg, sizeof(A.srv_msg), "Type your Readeck address first, e.g. https://readeck.example.com");
		return;
	}
	if (A.srv_stage == 3) A.srv_stage = 0; /* a new address from the phone while we were asking */
	if (app_syncing()) { snprintf(A.srv_msg, sizeof(A.srv_msg), "A sync is running. Try again when it finishes."); return; }
	app_status("Contacting your server\xE2\x80\xA6");
	if (!app_wifi()) { snprintf(A.srv_msg, sizeof(A.srv_msg), "Wi-Fi didn't connect."); return; }
	api_ctx a;
	rk_config tmp = A.cfg;
	snprintf(tmp.server, sizeof(tmp.server), "%s", A.srv_server);
	if (A.srv_use_token) {
		snprintf(tmp.token, sizeof(tmp.token), "%s", A.srv_token);
		api_init(&a, &tmp, A.tmp);
		int st = api_profile(&a);
		if (st == 200) { server_done(A.srv_token, false); return; }
		if (!st) snprintf(A.srv_msg, sizeof(A.srv_msg), "Couldn't reach %s: %s.", A.srv_server, http_error_text(&a.last));
		else if (st == 401 || st == 403) snprintf(A.srv_msg, sizeof(A.srv_msg), "Readeck didn't accept that token.");
		else snprintf(A.srv_msg, sizeof(A.srv_msg), "Unexpected answer (HTTP %d). Is that the Readeck address?", st);
		return;
	}
	api_init(&a, &tmp, A.tmp);
	if (oauth_start(&a, A.srv_server, &A.flow, A.srv_msg, sizeof(A.srv_msg))) return;
	A.srv_stage = 1;
	A.next_poll = time(NULL) + A.flow.interval;
	A.srv_msg[0] = '\0';
}

void server_tick(void)
{
	setupd_tick();
	input_watch_fd(setupd_fd());
	if (A.srv_stage != 1) return;
	if (time(NULL) < A.next_poll) {
		/* refresh the countdown every ~10 s without flashing */
		static time_t last;
		if (time(NULL) - last >= 10) { last = time(NULL); app_redraw(false); }
		return;
	}
	api_ctx a;
	api_init(&a, &A.cfg, A.tmp);
	char tok[512] = "";
	int  r        = oauth_poll(&a, A.srv_server, &A.flow, tok, sizeof(tok), A.srv_msg, sizeof(A.srv_msg));
	A.next_poll   = time(NULL) + A.flow.interval;
	if (r == 1) { server_done(tok, false); return; }
	if (r < 0) { A.srv_stage = 0; app_redraw(false); }
}

void server_fd(void)
{
	char sv[512] = "", tok[512] = "";
	bool got = setupd_serve(A.srv_server, A.setup_pin, sv, sizeof(sv), tok, sizeof(tok));
	input_watch_fd(setupd_fd()); /* the open connection while it's mid-request, else the listener */
	if (!got) return;
	snprintf(A.srv_server, sizeof(A.srv_server), "%s", sv);
	snprintf(A.srv_token, sizeof(A.srv_token), "%s", tok);
	A.srv_use_token = tok[0] != '\0'; /* left empty: approve it in Readeck, as the page says */
	snprintf(A.srv_msg, sizeof(A.srv_msg), "Received from your phone. Connecting\xE2\x80\xA6");
	app_redraw(false);
	connect();
	app_redraw(false);
}

void server_action(const hit* h)
{
	switch (h->action) {
	case A_SV_BACK:
		server_close();
		app_set_screen(A.prev_screen == SCR_DEVICE ? SCR_DEVICE : SCR_LIBRARY);
		app_wifi_done();
		return;
	case A_SV_FOCUS: A.srv_focus = h->arg; break;
	case A_SV_TOGGLE_TOKEN: A.srv_use_token = !A.srv_use_token; A.srv_focus = A.srv_use_token ? 1 : 0; A.srv_msg[0] = 0; break;
	case A_SV_CONNECT: connect(); break;
	case A_SV_CANCEL: A.srv_stage = 0; A.srv_msg[0] = 0; break;
	case A_SV_SWITCH: server_done(A.srv_new_token, true); return;
	case A_SV_STAY:
		A.srv_new_token[0] = '\0';
		A.srv_stage        = 0;
		snprintf(A.srv_server, sizeof(A.srv_server), "%s", A.cfg.server);
		snprintf(A.srv_msg, sizeof(A.srv_msg), "Nothing changed. Sync to send your changes, then switch.");
		break;
	case A_SV_SIGNOUT:
		A.cfg.token[0] = '\0';
		app_save_settings();
		snprintf(A.srv_msg, sizeof(A.srv_msg), "Signed out. Revoke this Kindle in Readeck too if you no longer use it.");
		break;
	case A_SV_KEY:
		if (h->arg == K_NEXT) { A.srv_focus = A.srv_use_token ? !A.srv_focus : 0; break; }
		if (A.srv_focus == 1) keyboard_type(A.srv_token, sizeof(A.srv_token), h->arg);
		else keyboard_type(A.srv_server, sizeof(A.srv_server), h->arg);
		/* the keyboard only repaints itself and the field: fast update */
		ui_reset_hits();
		gfx_clear();
		server_draw();
		gfx_refresh(RF_FAST);
		return;
	}
	app_redraw(false);
}
