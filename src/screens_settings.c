/* Settings: a menu and a page for each subject, all set out as rows of a label and its choices.
 * Server setup (on-screen keyboard, approval sign-in, phone page). */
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

/* ------------------------------------------------------------ rows
 * Every settings page is a column of rows: a label on the left, its choices on the right, under
 * headings. A row stays where it is whatever is chosen. Each one remembers what it showed, so a tap
 * refreshes only the rows that now show something else. */

static struct { int y, h; unsigned sum; } rows[32], rows_was[32];
static int nrows, nrows_was;
static int fy, frh; /* where the next row goes, and how high rows are */

#define FX S(24)
#define FLW S(150)
#define HEAD_H S(36)

static unsigned sum_str(unsigned h, const char* s)
{
	for (; s && *s; s++) h = (h ^ (unsigned char) *s) * 16777619u;
	return (h ^ 0xFF) * 16777619u;
}

static void row_shown(int y, int h, unsigned sum)
{
	if (nrows >= (int) (sizeof(rows) / sizeof(rows[0]))) return;
	rows[nrows].y     = y;
	rows[nrows].h     = h;
	rows[nrows++].sum = sum;
}

/* n rows and some headings between y and bottom: lower rows if there's little room (landscape) */
static void form_start(int y, int bottom, int n, int heads)
{
	memcpy(rows_was, rows, sizeof(rows));
	nrows_was = nrows;
	nrows     = 0;
	fy        = y + S(4);
	frh       = n ? (bottom - fy - heads * HEAD_H) / n : 0;
	if (frh > S(54)) frh = S(54);
}

static void form_head(const char* title)
{
	if (nrows) ui_hline(FX, fy + S(5), G.W - 2 * FX, 1, 0xBB);
	gfx_text(FX, fy + S(13), G.W - 2 * FX, title, TX_BOLD, S(16), AL_LEFT);
	fy += HEAD_H;
}

static void form_label(const char* label) { gfx_text(FX, fy + (frh - S(6) - S(15)) / 2, FLW - S(8), label, 0, S(15), AL_LEFT); }

/* arg: base + the option's number */
static void form_choice(const char* label, const char* const* opts, int n, int sel, int act, int base)
{
	unsigned h = sum_str(2166136261u + (unsigned) sel, label);
	form_label(label);
	int x = FX + FLW, gap = S(4), w = G.W - FX - x, bw = (w - gap * (n - 1)) / n;
	for (int i = 0; i < n; i++) {
		int bx = x + i * (bw + gap);
		ui_button(bx, fy, i == n - 1 ? x + w - bx : bw, frh - S(6), opts[i], i == sel ? BTN_SELECTED : BTN_THIN, S(14), act, base + i);
		h = sum_str(h, opts[i]);
	}
	row_shown(fy, frh, h);
	fy += frh;
}

static void form_switch(const char* label, bool on, int act)
{
	static const char* const o[2] = { "On", "Off" };
	form_choice(label, o, 2, on ? 0 : 1, act, 0);
}

/* - value + */
static void form_steps(const char* label, const char* less, const char* value, const char* more, int act_less, int arg_less, int act_more,
                       int arg_more)
{
	form_label(label);
	int x = FX + FLW, gap = S(4), w = G.W - FX - x, bw = (w - 2 * gap) / 3, bh = frh - S(6);
	ui_button(x, fy, bw, bh, less, BTN_THIN, S(17), act_less, arg_less);
	gfx_text(x + bw + gap, fy + (bh - S(17)) / 2, bw, value, TX_BOLD, S(17), AL_CENTER);
	ui_button(x + 2 * (bw + gap), fy, w - 2 * (bw + gap), bh, more, BTN_THIN, S(17), act_more, arg_more);
	row_shown(fy, frh, sum_str(sum_str(2166136261u, label), value));
	fy += frh;
}

/* One wide button, or just words when act is 0 */
static void form_button(const char* label, const char* text, bool dark, int act)
{
	form_label(label);
	int x = FX + FLW, w = G.W - FX - x, bh = frh - S(6);
	if (act) ui_button(x, fy, w, bh, text, dark ? BTN_SELECTED : BTN_THIN, S(14), act, 0);
	else gfx_text(x, fy + (bh - S(14)) / 2, w, text, TX_ITALIC, S(14), AL_LEFT);
	row_shown(fy, frh, sum_str(sum_str(2166136261u + dark, label), text) + (unsigned) act);
	fy += frh;
}

/* A line or two of small print in h, at y */
static void form_note(int y, int w, int h, const char* text)
{
	if (*text) gfx_text_box(FX, y, w, h, text, TX_ITALIC, S(13), false, false);
	row_shown(y, h, sum_str(2166136261u, text));
}

/* Draw the page again after a tap, and refresh the rows that changed */
static void form_redraw(void)
{
	if (A.ov != OV_NONE) { app_redraw(false); return; }
	ui_reset_hits();
	gfx_clear();
	settings_draw();
	bool same = nrows == nrows_was;
	for (int i = 0; same && i < nrows; i++) same = rows[i].y == rows_was[i].y && rows[i].h == rows_was[i].h;
	if (!same) { app_refresh(false); return; }
	for (int i = 0; i < nrows; i++)
		if (rows[i].sum != rows_was[i].sum) app_refresh_part(rows[i].y, rows[i].h);
}

/* ------------------------------------------------------------ pages */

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

static char dv_msg[300];
static bool update_ready; /* an update is unpacked: the button becomes Relaunch */

/* Looks at every file there is, so only again when the library has changed */
static void storage(size_t* text_out, size_t* img_out)
{
	static size_t text, img, for_n, for_bytes;
	size_t        n = 1, bytes = 0;
	for (size_t i = 0; i < A.st.count; i++)
		if (A.st.items[i].downloaded) { n++; bytes += A.st.items[i].bytes; }
	if (n == for_n && bytes == for_bytes) { *text_out = text; *img_out = img; return; }
	text = img = bytes = 0;
	for (size_t i = 0; i < A.st.count; i++) {
		rk_item* it = &A.st.items[i];
		if (!it->downloaded) continue;
		char p[1200];
		struct stat sb = { 0 };
		store_article_path(&A.st, it->id, p, sizeof(p));
		if (!stat(p, &sb)) text += (size_t) sb.st_size;
		size_t total = store_measure(&A.st, it);
		img += total > (size_t) sb.st_size ? total - (size_t) sb.st_size : 0;
		bytes += total;
	}
	for_n     = n;
	for_bytes = bytes;
	*text_out = text;
	*img_out  = img;
}

static void mb(size_t b, char* out, size_t n)
{
	if (b < 1024 * 1024) snprintf(out, n, "%zu KB", b / 1024);
	else snprintf(out, n, "%.1f MB", (double) b / (1024.0 * 1024.0));
}

static void collection_list_draw(void)
{
	ui_hit(0, 0, G.W, G.H, A_OV_CLOSE, 0);
	int top = S(110), px0 = S(40), pw = G.W - S(80), ph = G.H - top - S(80);
	gfx_fill(px0 + S(6), top + S(6), pw, ph, 0x00);
	gfx_fill(px0, top, pw, ph, 0xFF);
	gfx_frame(px0, top, pw, ph, S(2), 0x00);
	gfx_text(px0 + S(18), top + S(16), pw - S(140), "Sync from a collection", TX_BOLD, S(17), AL_LEFT);
	ui_button(px0 + pw - S(110), top + S(8), S(96), S(44), "Close", BTN_THIN, S(15), A_OV_CLOSE, 0);
	int yy = top + S(64);
	ui_button(px0 + S(18), yy, pw - S(36), S(52), "None: use the filters on this page",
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

static int clear_armed; /* the Clear button tapped once: it asks for a second tap */

/* What the page is for, at the bottom, next to Sync now */
static int footer_y(void) { return G.H - S(76); }

static void footer(const char* text)
{
	int y = footer_y();
	ui_hline(0, y, G.W, S(2), 0x00);
	gfx_text_box(FX, y + S(12), G.W - 2 * FX - S(150), S(56), text, 0, S(14), false, false);
	ui_button(G.W - FX - S(130), y + S(14), S(130), S(48), "Sync now", BTN_PRIMARY, S(16), A_SS_SYNCNOW, 0);
	row_shown(y + S(4), G.H - y - S(4), sum_str(2166136261u, text));
}

static void menu_row(const char* title, const char* text, screen_id to)
{
	int h = frh;
	gfx_text(FX, fy + h / 2 - S(23), G.W - 2 * FX - S(40), title, TX_BOLD, S(18), AL_LEFT);
	gfx_text(FX, fy + h / 2 + S(4), G.W - 2 * FX - S(40), text, TX_ITALIC, S(14), AL_LEFT);
	gfx_text(G.W - FX - S(20), fy + (h - S(22)) / 2, S(20), "\xE2\x80\xBA", 0, S(22), AL_RIGHT);
	ui_hline(FX, fy + h - 1, G.W - 2 * FX, 1, 0xBB);
	ui_hit(0, fy, G.W, h, A_ST_GO, (int) to);
	fy += h;
}

static const char* font_name(void)
{
	return A.cfg.font == FONT_KINDLE ? A.cfg.kindle_font : A.cfg.font == FONT_OWN ? "My fonts" : A.cfg.font == FONT_SANS ? "Sans" : "Serif";
}

static const char* const FINISH[3] = { "Read + archive", "Read + keep", "Leave as is" };

static void menu_draw(void)
{
	int y = ui_header("Settings", "\xE2\x80\xB9 Library", A_ST_BACK, NULL, 0, NULL, NULL);
	form_start(y, G.H, 5, 0);
	frh = (G.H - fy) / 5 < S(92) ? (G.H - fy) / 5 : S(92);
	char t[700];
	rule_summary(&A.cfg, t, sizeof(t));
	t[0] = (char) toupper((unsigned char) t[0]);
	menu_row("Articles to keep", t, SCR_KEEP);

	static const char* const WHEN[2][2] = { { "Only when you tap Sync", "On exit" }, { "On open", "On open and exit" } };
	bool                     bg         = A.cfg.schedule != SCHED_OFF;
	const char*              when       = WHEN[A.cfg.sync_on_start][A.cfg.sync_on_exit];
	const char*              asleep     = A.cfg.schedule == SCHED_NIGHTLY ? "Nightly at 3 am" : "Every 6 hours";
	if (bg && !A.cfg.sync_on_start && !A.cfg.sync_on_exit) snprintf(t, sizeof(t), "%s", asleep);
	else snprintf(t, sizeof(t), "%s%s%s", when, bg ? " \xC2\xB7 " : "", bg ? asleep : "");
	menu_row("Syncing", t, SCR_SYNCING);

	snprintf(t, sizeof(t), "%s, %d pt \xC2\xB7 At the end: %s", font_name(), A.cfg.font_size_pt, FINISH[A.cfg.finish]);
	menu_row("Reading", t, SCR_READING);

	size_t n = 0, bytes = 0;
	for (size_t i = 0; i < A.st.count; i++)
		if (A.st.items[i].downloaded) { n++; bytes += A.st.items[i].bytes; }
	char a[32];
	mb(bytes, a, sizeof(a));
	snprintf(t, sizeof(t), "%zu article%s, %s \xC2\xB7 Version " VERSION, n, n == 1 ? "" : "s", a);
	menu_row("This Kindle", t, SCR_DEVICE);

	if (!A.cfg.server[0]) snprintf(t, sizeof(t), "Not set up");
	else snprintf(t, sizeof(t), "%s \xC2\xB7 %s", A.cfg.server, A.cfg.token[0] ? "signed in" : "not signed in");
	menu_row("Server", t, SCR_SERVER);
}

static void keep_draw(void)
{
	static const char* const MODES[4] = { "Newest", "Oldest", "Random", "All" };
	static const char* const POOLS[3] = { "Unread", "+ In progress", "All unarchived" };
	static const char* const SHUF[3]  = { "Every sync", "Daily", "Never" };
	int  y    = ui_header("Articles to keep", "\xE2\x80\xB9 Settings", A_ST_BACK, NULL, 0, NULL, NULL);
	bool all  = A.cfg.rule == RULE_ALL, coll = A.cfg.rule_collection[0];
	char t[300];
	form_start(y, footer_y() - S(26), 8, 3);
	form_head("Choose from");
	snprintf(t, sizeof(t), "%s \xE2\x96\xBE", coll ? A.cfg.rule_collection_name : "None");
	form_button("Collection", t, coll, A_SS_COLL);
	if (coll) {
		form_button("Articles", "Set by the collection, in Readeck", false, 0);
		form_button("Label", "Set by the collection", false, 0);
		form_button("Favourites only", "Set by the collection", false, 0);
	} else {
		form_choice("Articles", POOLS, 3, (int) A.cfg.pool, A_SS_POOL, 0);
		snprintf(t, sizeof(t), "%s \xE2\x96\xBE", A.cfg.rule_label[0] ? A.cfg.rule_label : "Any");
		form_button("Label", t, A.cfg.rule_label[0], A_SS_LABEL);
		form_switch("Favourites only", A.cfg.rule_favs, A_SS_FAVS);
	}
	form_head("Keep");
	form_choice("Pick", MODES, 4, (int) A.cfg.rule, A_SS_MODE, 0);
	snprintf(t, sizeof(t), "%d", all ? A.cfg.max_articles : A.cfg.rule_count);
	form_steps(all ? "At most" : "How many", "\xE2\x88\x92", t, "+", A_SS_DEC, 0, A_SS_INC, 0);
	if (A.cfg.rule == RULE_RANDOM) form_choice("Reshuffle", SHUF, 3, (int) A.cfg.shuffle, A_SS_SHUFFLE, 0);
	else form_button("Reshuffle", "For Random only", false, 0);
	form_head("Download");
	form_switch("Images", A.cfg.download_images, A_SS_IMAGES);
	form_note(fy + S(4), G.W - 2 * FX, S(20), "Pinned articles and ones you've started are kept as well.");

	int  most = all ? A.cfg.max_articles : A.cfg.rule_count;
	int  pool = count_pool(), kept = pool < most ? pool : most;
	bool capped = all && pool > most;
	int  pinned = 0, inprog = 0;
	for (size_t i = 0; i < A.st.count; i++) {
		rk_item* it = &A.st.items[i];
		pinned += it->pinned;
		inprog += !it->pinned && it->progress > 0 && it->progress < 100 && !it->excluded;
	}
	char rule[160], pv[300];
	rule_summary(&A.cfg, rule, sizeof(rule));
	if (coll && !pool)
		snprintf(pv, sizeof(pv), "Keeps %s, plus %d pinned and %d in progress. Sync to read the collection.", rule, pinned, inprog);
	else if (A.st.count)
		snprintf(pv, sizeof(pv), "Keeps %d%s (%s) of %d, plus %d pinned and %d in progress.", kept, capped ? ", your limit," : "", rule, pool, pinned, inprog);
	else snprintf(pv, sizeof(pv), "Keeps %s, plus pinned and in-progress articles. Sync to see numbers.", rule);
	footer(pv);
	if (A.ov == OV_COLLECTION) collection_list_draw();
}

static void syncing_draw(void)
{
	static const char* const SC[3] = { "Off", "Nightly 3 am", "Every 6 hours" };
	int  y = ui_header("Syncing", "\xE2\x80\xB9 Settings", A_ST_BACK, NULL, 0, NULL, NULL);
	char t[200];
	form_start(y, footer_y() - S(90), 4, 3);
	form_head("When you use Readeck");
	form_switch("Sync on open", A.cfg.sync_on_start, A_SS_ONOPEN);
	form_switch("Sync on exit", A.cfg.sync_on_exit, A_SS_ONEXIT);
	form_head("While the Kindle sleeps");
	form_choice("Background sync", SC, 3, (int) A.cfg.schedule, A_DV_SCHED, 0);
	form_head("Wi-Fi");
	form_switch("Off after a sync", A.cfg.wifi_off_after_sync, A_DV_WIFI);
	t[0] = '\0';
	if (A.cfg.sync_open_after_min > 0)
		snprintf(t, sizeof(t), "Sync on open waits until the last sync is %d minutes old. ", A.cfg.sync_open_after_min);
	snprintf(t + strlen(t), sizeof(t) - strlen(t), "Wi-Fi only goes off if Readeck turned it on.");
	form_note(fy + S(4), G.W - 2 * FX, S(38), t);
	form_note(fy + S(44), G.W - 2 * FX, S(38), dv_msg);

	if (app_syncing()) snprintf(t, sizeof(t), "A sync is running.");
	else if (A.st.last_sync_at) {
		char      d[60];
		time_t    at = (time_t) A.st.last_sync_at;
		struct tm tm;
		localtime_r(&at, &tm);
		strftime(d, sizeof(d), "%e %b at %H:%M", &tm);
		snprintf(t, sizeof(t), "Last synced %s.", *d == ' ' ? d + 1 : d);
	} else snprintf(t, sizeof(t), "Not synced yet.");
	footer(t);
}

static void reading_draw(void)
{
	static const char* const END[2] = { "Show", "Skip" };
	int y = ui_header("Reading", "\xE2\x80\xB9 Settings", A_ST_BACK, NULL, 0, NULL, NULL);
	form_start(y, G.H - S(24), 12, 3);
	for (int r = 0; r < 10; r++) {
		const char* o[3];
		int         sel, n = reading_row(r, o, &sel);
		if (r == 0) form_head("Text");
		if (r == 5) form_head("Page");
		if (r == 1) form_steps(READING_LABELS[r], o[0], o[1], o[2], A_TX_ROW, 10, A_TX_ROW, 12);
		else form_choice(READING_LABELS[r], o, n, sel, A_TX_ROW, r * 10);
	}
	form_head("At the end of an article");
	form_choice("End screen", END, 2, A.cfg.show_end_screen ? 0 : 1, A_SS_ENDSCREEN, 0);
	form_choice("Then", FINISH, 3, (int) A.cfg.finish, A_SS_FINISH, 0);
	form_note(fy, G.W - 2 * FX, S(20),
	          A.cfg.show_end_screen ? "The end screen offers all three; paging on from it does the one picked here."
	                                : "Paging past the end does this straight away.");
	if (A.ov == OV_FONT) font_sheet_draw();
}

static void device_draw(void)
{
	static const char* const EX[2] = { "Kindle home", "Where I came from" };
	int    y = ui_header("This Kindle", "\xE2\x80\xB9 Settings", A_ST_BACK, NULL, 0, NULL, NULL);
	size_t t, im;
	char   a[32], b[32], line[200];
	storage(&t, &im);
	mb(t, a, sizeof(a));
	mb(im, b, sizeof(b));
	snprintf(line, sizeof(line), "%s text, %s images", a, b);
	form_start(y, G.H - S(100), 6, 3);
	form_head("Storage");
	form_button("Used", line, false, 0);
	static const char* const SURE = "Tap again to clear";
	form_button("Images", clear_armed == A_DV_CLEAR_IMG ? SURE : "Clear images", clear_armed == A_DV_CLEAR_IMG, A_DV_CLEAR_IMG);
	form_button("Everything", clear_armed == A_DV_CLEAR_ALL ? SURE : "Clear all downloads", clear_armed == A_DV_CLEAR_ALL, A_DV_CLEAR_ALL);
	form_head("Leaving Readeck");
	form_choice("Exit goes to", EX, 2, A.cfg.exit_to_home ? 0 : 1, A_DV_EXIT, 0);
	form_head("About");
	if (update_ready) form_button("Version " VERSION, "Relaunch", true, A_DV_RELAUNCH);
	else form_button("Version " VERSION, "Check for update", false, A_DV_UPDATE);
	form_button("Log", "Show log", false, A_DV_LOG);
	form_note(fy + S(8), G.W - 2 * FX, S(76), dv_msg);
}

void settings_draw(void)
{
	switch (A.screen) {
	case SCR_SETTINGS: menu_draw(); break;
	case SCR_KEEP: keep_draw(); break;
	case SCR_SYNCING: syncing_draw(); break;
	case SCR_READING: reading_draw(); break;
	case SCR_DEVICE: device_draw(); break;
	default: break;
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

/* From one settings page to another: no flash, unlike app_set_screen */
static void settings_go(screen_id s)
{
	if (s == SCR_SERVER) server_open();
	A.prev_screen = A.screen;
	A.screen      = s;
	A.ov          = OV_NONE;
	dv_msg[0]     = '\0';
	clear_armed   = 0;
	app_redraw(false);
}

static void step_count(int up)
{
	bool       all = A.cfg.rule == RULE_ALL;
	const int* v   = all ? LIMITS : COUNTS;
	int        i, n = all ? NLIMITS : NCOUNTS, *cur = all ? &A.cfg.max_articles : &A.cfg.rule_count;
	for (i = 0; i < n && v[i] < *cur; i++) {}
	i += up ? (i < n && v[i] == *cur ? 1 : 0) : -1;
	if (i < 0) i = 0;
	if (i >= n) i = n - 1;
	*cur = v[i];
}

/* Clears on the second tap in a row */
static void clear_tap(int what)
{
	if (app_syncing()) { snprintf(dv_msg, sizeof(dv_msg), "A sync is running. Try again when it finishes."); return; }
	if (clear_armed != what) {
		clear_armed = what;
		snprintf(dv_msg, sizeof(dv_msg), what == A_DV_CLEAR_IMG ? "This removes the images and stops downloading them."
		                                                        : "This removes every article from the Kindle. They stay in Readeck.");
		return;
	}
	clear_armed = 0;
	app_status("Clearing\xE2\x80\xA6");
	for (size_t i = 0; i < A.st.count; i++) {
		rk_item* it = &A.st.items[i];
		if (what == A_DV_CLEAR_ALL) { store_delete_files(&A.st, it); continue; }
		store_delete_images(&A.st, it);
		if (it->downloaded) store_measure(&A.st, it);
	}
	store_save(&A.st);
	if (what == A_DV_CLEAR_IMG) {
		A.cfg.download_images = false;
		snprintf(dv_msg, sizeof(dv_msg), "Images cleared. Image downloads are now off; switch them back on in Articles to keep and the next sync fetches them again.");
	} else snprintf(dv_msg, sizeof(dv_msg), "All downloads cleared. The next sync fetches what you've chosen to keep.");
}

static void collection_pick(const hit* h)
{
	if (h && h->action == A_COLL_NONE) {
		A.cfg.rule_collection[0] = A.cfg.rule_collection_name[0] = '\0';
	} else if (h && h->action == A_COLL_PICK) {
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
}

void settings_action(const hit* h)
{
	if (A.ov == OV_COLLECTION) { collection_pick(h); return; }
	if (A.ov == OV_FONT) {
		bool picked = font_pick(h);
		A.ov        = OV_NONE;
		app_redraw(picked);
		return;
	}
	if (!h) return;
	dv_msg[0] = '\0';
	if (h->action != A_DV_CLEAR_IMG && h->action != A_DV_CLEAR_ALL) clear_armed = 0;
	int i = h->arg;
	switch (h->action) {
	case A_ST_BACK:
		if (A.screen == SCR_SETTINGS) app_set_screen(SCR_LIBRARY);
		else settings_go(SCR_SETTINGS);
		return;
	case A_ST_GO: settings_go((screen_id) i); return;
	/* articles to keep */
	case A_SS_COLL: collections_open(); app_redraw(false); return;
	case A_SS_MODE: A.cfg.rule = (rule_mode) i; break;
	case A_SS_DEC: step_count(0); break;
	case A_SS_INC: step_count(1); break;
	case A_SS_POOL: A.cfg.pool = (rule_pool) i; break;
	case A_SS_LABEL: A.label_for = LABEL_FOR_RULE; A.label_page = 0; A.ov = OV_LABEL_PICK; break;
	case A_SS_FAVS: A.cfg.rule_favs = i == 0; break;
	case A_SS_SHUFFLE: A.cfg.shuffle = (rule_shuffle) i; break;
	case A_SS_IMAGES: A.cfg.download_images = i == 0; break;
	case A_SS_SYNCNOW:
		app_save_settings();
		A.screen = SCR_LIBRARY;
		lib_build_visible();
		app_sync(true);
		app_redraw(true);
		return;
	/* syncing */
	case A_SS_ONOPEN: A.cfg.sync_on_start = i == 0; break;
	case A_SS_ONEXIT: A.cfg.sync_on_exit = i == 0; break;
	case A_DV_SCHED:
		if (A.cfg.schedule != (sync_schedule) i) {
			A.cfg.schedule = (sync_schedule) i;
			form_redraw(); /* changing the boot job takes a moment */
			write_schedule();
		}
		if (A.cfg.schedule != SCHED_OFF)
			snprintf(dv_msg, sizeof(dv_msg), "Background sync runs while Readeck is closed, if your Kindle allows waking on a timer.");
		break;
	case A_DV_WIFI: A.cfg.wifi_off_after_sync = i == 0; break;
	/* reading */
	case A_TX_ROW: {
		bool whole = i / 10 == 0 || i / 10 == 5 || i / 10 == 6; /* the font, dark pages and turning the screen change everything */
		reading_set(i / 10, i % 10);
		if (A.ov == OV_NONE && whole) app_redraw(true);
		else form_redraw();
		return;
	}
	case A_SS_FINISH: A.cfg.finish = (finish_action) i; break;
	case A_SS_ENDSCREEN: A.cfg.show_end_screen = i == 0; break;
	/* this Kindle */
	case A_DV_CLEAR_IMG:
	case A_DV_CLEAR_ALL:
		clear_tap(h->action);
		if (!clear_armed) { app_save_settings(); app_redraw(false); return; } /* the status line covered the bottom */
		break;
	case A_DV_EXIT: A.cfg.exit_to_home = i == 0; break;
	case A_DV_UPDATE: check_update(); app_wifi_done(); app_redraw(false); return;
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
	default: return;
	}
	app_save_settings();
	form_redraw();
}

/* ------------------------------------------------------------ server setup */

#define SETUP_PORT 8080

/* The form, which a phone can fill in as well while it's open */
static void server_form(void)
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

/* Signed in already: show that first, rather than a keyboard */
void server_open(void)
{
	if (!A.cfg.server[0] || !A.cfg.token[0]) { server_form(); return; }
	snprintf(A.srv_server, sizeof(A.srv_server), "%s", A.cfg.server);
	A.srv_msg[0] = '\0';
	A.srv_stage  = 4;
}

void server_close(void)
{
	if (setupd_fd() >= 0) {
		dev_firewall(SETUP_PORT, false);
		setupd_stop();
		input_watch_fd(-1);
	}
}

static int field_y, field_h; /* the box being typed in */

static void field_box(const char* value, bool focus, bool secret)
{
	int x = S(24), y = field_y, w = G.W - S(48), h = field_h;
	gfx_fill(x, y, w, h, 0xFF);
	gfx_frame(x, y, w, h, focus ? S(3) : 2, 0x00);
	char shown[600];
	if (secret) {
		size_t n = strlen(value);
		if (n > 6) snprintf(shown, sizeof(shown), "%.4s\xE2\x80\xA6%s (%zu characters)", value, value + n - 2, n);
		else snprintf(shown, sizeof(shown), "%s", value);
	} else snprintf(shown, sizeof(shown), "%s", value);
	int tw = gfx_text(x + S(12), y + (h - S(17)) / 2, w - S(30), focus ? ui_tail(shown, w - S(30), 0, S(17)) : shown, 0, S(17), AL_LEFT);
	if (focus) gfx_fill(x + S(12) + tw + S(2), y + S(12), 2, h - S(24), 0x00);
}

static void field(int x, int y, int w, const char* label, const char* value, bool focus, bool secret, int act, int arg)
{
	int was_y = field_y;
	gfx_text(x, y, w, label, 0, S(14), AL_LEFT);
	field_y = y + S(22);
	field_h = S(50);
	field_box(value, focus, secret);
	ui_hit(x, y, w, field_h + S(22), act, arg);
	if (!focus && arg) field_y = was_y; /* the first one has it */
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

static bool keys_changed;
bool        keyboard_changed(void) { return keys_changed; }

void keyboard_type(char* buf, size_t n, int key)
{
	size_t len = strlen(buf);
	const char* add = NULL;
	char        one[2] = { 0, 0 };
	keys_changed = key == K_SHIFT || key == K_SYM || (A.kb_shift && key < K_SHIFT);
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
	const char* back = A.prev_screen == SCR_SETTINGS ? "\xE2\x80\xB9 Settings" : "\xE2\x80\xB9 Library";
	int y = ui_header("Server", back, A_SV_BACK, NULL, 0, NULL, NULL);
	if (A.srv_stage == 4) {
		form_start(y, G.H - S(120), 5, 2);
		form_head("Connected to");
		form_button("Address", A.cfg.server, false, 0);
		form_button("Readeck", A.st.server_version && A.st.server_version[0] ? A.st.server_version : "Version not known yet", false, 0);
		form_button("Account", "Signed in", false, 0);
		form_head("Change");
		form_button("Server", "Change server or sign in again", false, A_SV_CHANGE);
		form_button("This Kindle", "Sign out", false, A_SV_SIGNOUT);
		form_note(fy + S(8), G.W - 2 * FX, S(60), A.srv_msg);
		return;
	}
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
	app_save_settings_now();
	A.srv_stage = 2;
	snprintf(A.srv_msg, sizeof(A.srv_msg), "\xE2\x9C\x93 Connected to %s. Syncing your reading list\xE2\x80\xA6", A.cfg.server);
	app_redraw(false);
	server_close();
	A.screen = SCR_LIBRARY;
	lib_build_visible();
	app_sync(true);
	app_redraw(true);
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
		if (A.prev_screen == SCR_SETTINGS) settings_go(SCR_SETTINGS);
		else app_set_screen(SCR_LIBRARY);
		app_wifi_done();
		return;
	case A_SV_FOCUS: A.srv_focus = h->arg; break;
	case A_SV_TOGGLE_TOKEN: A.srv_use_token = !A.srv_use_token; A.srv_focus = A.srv_use_token ? 1 : 0; A.srv_msg[0] = 0; break;
	case A_SV_CONNECT: connect(); break;
	case A_SV_CHANGE: server_form(); break;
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
		app_save_settings_now();
		server_form();
		snprintf(A.srv_msg, sizeof(A.srv_msg), "Signed out. Revoke this Kindle in Readeck too if you no longer use it.");
		break;
	case A_SV_KEY:
		if (h->arg == K_NEXT) { A.srv_focus = A.srv_use_token ? !A.srv_focus : 0; break; }
		if (A.srv_focus == 1) keyboard_type(A.srv_token, sizeof(A.srv_token), h->arg);
		else keyboard_type(A.srv_server, sizeof(A.srv_server), h->arg);
		if (keyboard_changed()) { /* only the keys look different */
			ui_reset_hits();
			gfx_clear();
			server_draw();
			app_refresh_part(G.H - S(250), S(250));
		} else field_box(A.srv_focus == 1 ? A.srv_token : A.srv_server, true, false);
		app_refresh_part(field_y, field_h);
		return;
	}
	app_redraw(false);
}
