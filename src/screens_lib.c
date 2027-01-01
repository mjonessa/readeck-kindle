/* Library, sort menu, article actions, labels, label picker, Browse server, log. */
#include "app.h"
#include "device.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char* const SORT_NAMES[SORT__COUNT] = { "Date added \xC2\xB7 newest", "Date added \xC2\xB7 oldest",
	                                             "Reading time \xC2\xB7 shortest", "Reading time \xC2\xB7 longest",
	                                             "Progress \xC2\xB7 most read", "Site \xC2\xB7 A\xE2\x80\x93Z",
	                                             "Title \xC2\xB7 A\xE2\x80\x93Z", "Shuffle" };
static const char* const SORT_SHORT[SORT__COUNT] = { "Newest", "Oldest", "Shortest", "Longest", "Progress", "Site", "Title", "Shuffle" };

void item_length(const rk_item* it, char* out, size_t n)
{
	if (it->picture[0]) snprintf(out, n, "picture");
	else snprintf(out, n, "%d min", it->word_count > 0 ? (it->word_count + 199) / 200 : 0);
}

static void date_short(const char* iso, char* out, size_t n)
{
	static const char* M[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
	int y = 0, m = 0, d = 0;
	if (sscanf(iso, "%d-%d-%d", &y, &m, &d) == 3 && m >= 1 && m <= 12) snprintf(out, n, "%d %s", d, M[m - 1]);
	else out[0] = '\0';
}

/* ------------------------------------------------------------ visible list */

static long shuffle_key;
static int cmp_items(const void* a, const void* b)
{
	const rk_item* x = &A.st.items[*(const size_t*) a];
	const rk_item* y = &A.st.items[*(const size_t*) b];
	int            c = 0;
	switch (A.cfg.sort) {
	case SORT_ADDED_DESC: c = strcmp(y->created, x->created); break;
	case SORT_ADDED_ASC: c = strcmp(x->created, y->created); break;
	case SORT_LEN_ASC: c = x->word_count - y->word_count; break;
	case SORT_LEN_DESC: c = y->word_count - x->word_count; break;
	case SORT_PROGRESS: c = y->progress - x->progress; break;
	case SORT_SITE: c = strcasecmp(x->site, y->site); break;
	case SORT_TITLE: c = strcasecmp(x->title, y->title); break;
	case SORT_SHUFFLE: {
		unsigned long hx = 2166136261UL ^ (unsigned long) shuffle_key, hy = hx;
		for (const char* p = x->id; *p; p++) hx = (hx ^ (unsigned char) *p) * 16777619UL;
		for (const char* p = y->id; *p; p++) hy = (hy ^ (unsigned char) *p) * 16777619UL;
		c = hx < hy ? -1 : hx > hy;
		break;
	}
	default: break;
	}
	return c ? c : strcmp(x->id, y->id);
}

/* Archived articles go straight away, but one that Readeck has archived while refusing a highlight
 * comes back: the highlight is only here, and this is where to look at it or remove it. */
static bool on_kindle(const rk_item* it)
{
	return it->downloaded && (!it->want_archive || it->archive_sent) && !it->excluded;
}

/* The snippet a search found in this article, NULL if it isn't one of the results */
static const char* found_text(const rk_item* it)
{
	for (size_t i = 0; i < A.nfound; i++)
		if (!strcmp(A.found[i].id, it->id)) return A.found[i].snippet;
	return NULL;
}

/* Reads every article on the Kindle: a few seconds for a few hundred */
static void lib_find(const char* text)
{
	search_query q;
	free(A.found);
	A.found    = NULL;
	A.nfound   = 0;
	A.lib_page = 0;
	snprintf(A.lib_search, sizeof(A.lib_search), "%s", text);
	if (!search_parse(text, &q)) { A.lib_filter = 0; return; }
	app_status("Searching\xE2\x80\xA6");
	A.found = calloc(A.st.count ? A.st.count : 1, sizeof(*A.found));
	if (!A.found) abort();
	for (size_t i = 0; i < A.st.count; i++) {
		const rk_item* it = &A.st.items[i];
		if (!on_kindle(it) || !search_item(&A.st, it, &q, A.found[A.nfound].snippet, sizeof(A.found->snippet))) continue;
		snprintf(A.found[A.nfound++].id, sizeof(A.found->id), "%s", it->id);
	}
	A.lib_filter = 5;
}

int lib_build_visible(void)
{
	free(A.vis);
	A.vis  = calloc(A.st.count ? A.st.count : 1, sizeof(size_t));
	A.nvis = 0;
	for (size_t i = 0; i < A.st.count; i++) {
		rk_item* it = &A.st.items[i];
		if (!on_kindle(it)) continue;
		if (A.lib_filter == 1 && !(it->progress > 0 && it->progress < 100)) continue;
		if (A.lib_filter == 2 && !it->pinned) continue;
		if (A.lib_filter == 3 && !item_is_favourite(it)) continue;
		if (A.lib_filter == 4 && !item_has_label(it, A.lib_label)) continue;
		if (A.lib_filter == 5 && !found_text(it)) continue;
		A.vis[A.nvis++] = i;
	}
	if (!shuffle_key) shuffle_key = (long) time(NULL);
	qsort(A.vis, A.nvis, sizeof(size_t), cmp_items);
	A.hl_unsent = links_count(&A.st) > 0 || store_hl_pending(&A.st) > 0;
	return (int) A.nvis;
}

/* The article itself may have dropped out of the list by now (finished, archived, filtered), so go
 * by where it would be. Past the end, start again from the top. */
rk_item* lib_next_unread(const char* id)
{
	lib_build_visible();
	rk_item* cur  = store_find(&A.st, id);
	size_t   ci   = cur ? (size_t) (cur - A.st.items) : 0;
	rk_item* first = NULL;
	for (size_t i = 0; i < A.nvis; i++) {
		rk_item* n = &A.st.items[A.vis[i]];
		if (n == cur || n->progress >= 100) continue;
		if (!cur || cmp_items(&A.vis[i], &ci) > 0) return n;
		if (!first) first = n;
	}
	return first;
}

/* "14:32", "yesterday 14:32" or "28 Dec": when the last sync that worked was, whoever ran it */
static void synced_when(char* out, size_t n)
{
	out[0] = '\0';
	if (!A.st.last_sync_at) return;
	time_t    at = (time_t) A.st.last_sync_at, now = time(NULL), day = now - 86400;
	struct tm t  = *localtime(&at), today = *localtime(&now), yest = *localtime(&day);
	if (t.tm_year == today.tm_year && t.tm_yday == today.tm_yday) strftime(out, n, "%H:%M", &t);
	else if (t.tm_year == yest.tm_year && t.tm_yday == yest.tm_yday) strftime(out, n, "yesterday %H:%M", &t);
	else {
		char iso[16];
		strftime(iso, sizeof(iso), "%Y-%m-%d", &t);
		date_short(iso, out, n);
	}
}

static int count_where(int f)
{
	int n = 0;
	for (size_t i = 0; i < A.st.count; i++) {
		rk_item* it = &A.st.items[i];
		if (!on_kindle(it)) continue;
		if (f == 0 || (f == 1 && it->progress > 0 && it->progress < 100) || (f == 2 && it->pinned)) n++;
	}
	return n;
}

/* ------------------------------------------------------------ library */

static int row_h(void) { return S(108); }
static int lib_top, lib_rows;

static void draw_error_banner(int* y)
{
	int x = S(20), w = G.W - S(40);
	int px = S(15);
	int th = gfx_text_box(x + S(60), *y + S(14), w - S(76), G.H, A.err, 0, px, false, true);
	int h  = S(14) + S(22) + th + S(14) + S(48) + S(14);
	gfx_frame(x, *y, w, h, S(3), 0x00);
	/* warning triangle */
	int tx = x + S(18), ty = *y + S(16);
	for (int i = 0; i < S(26); i++) gfx_fill(tx + S(13) - i / 2, ty + i, i + 1, 1, i < 3 || i > S(24) ? 0x00 : 0xFF);
	gfx_fill(tx + S(12), ty + S(9), S(3), S(9), 0x00);
	gfx_fill(tx + S(12), ty + S(20), S(3), S(3), 0x00);
	gfx_text(x + S(60), *y + S(12), w - S(76), "Sync problem", TX_BOLD, S(17), AL_LEFT);
	gfx_text_box(x + S(60), *y + S(14) + S(24), w - S(76), th + px, A.err, 0, px, false, false);
	int by = *y + S(14) + S(24) + th + S(12), bw = (w - S(32) - S(16)) / 3;
	ui_button(x + S(16), by, bw, S(48), "Retry", BTN_PRIMARY, S(15), A_ERR_RETRY, 0);
	ui_button(x + S(16) + bw + S(8), by, bw, S(48), A.err_open ? "Hide details" : "Details", BTN_THIN, S(15), A_ERR_DETAILS, 0);
	ui_button(x + S(16) + 2 * (bw + S(8)), by, bw, S(48), "Dismiss", BTN_THIN, S(15), A_ERR_DISMISS, 0);
	*y += h + S(10);
	if (A.err_open && A.err_detail[0]) {
		int dh = gfx_text_box(x, *y, w, G.H, A.err_detail, TX_MONO, S(12), false, true);
		gfx_fill(x, *y, w, dh + S(16), 0xEE);
		gfx_text_box(x + S(10), *y + S(8), w - S(20), dh + S(8), A.err_detail, TX_MONO, S(12), false, false);
		*y += dh + S(26);
	}
}

static void draw_sort_menu(void)
{
	ui_hit(0, 0, G.W, G.H, A_OV_CLOSE, 0); /* tap outside closes; options registered after win */
	int w = S(340), x = G.W - w - S(28), y = S(170);
	int rh = S(52);
	int h  = S(46) + rh * SORT__COUNT;
	gfx_fill(x + S(6), y + S(6), w, h, 0x00);
	gfx_fill(x, y, w, h, 0xFF);
	gfx_frame(x, y, w, h, S(2), 0x00);
	gfx_text(x + S(18), y + S(12), w, "Sort by", TX_BOLD, S(15), AL_LEFT);
	ui_hline(x, y + S(44), w, 1, 0xBB);
	for (int i = 0; i < SORT__COUNT; i++) {
		int ry = y + S(46) + i * rh;
		if ((int) A.cfg.sort == i) gfx_fill(x + S(2), ry, w - S(4), rh, 0xE6);
		gfx_text(x + S(18), ry + (rh - S(15)) / 2, w - S(60), SORT_NAMES[i], (int) A.cfg.sort == i ? TX_BOLD : 0, S(15), AL_LEFT);
		if ((int) A.cfg.sort == i) gfx_text(x + w - S(40), ry + (rh - S(18)) / 2, S(30), "\xE2\x9C\x93", 0, S(18), AL_LEFT);
		ui_hline(x, ry + rh - 1, w, 1, 0xDD);
		ui_hit(x, ry, w, rh, A_SORT_PICK, i);
	}
}

static void draw_item_sheet(void)
{
	rk_item* it = store_find(&A.st, A.item_id);
	if (!it) { A.ov = OV_NONE; return; }
	bool notes = A.st.server_notes;
	int  h = S(352) + (notes ? S(58) : 0), y = G.H - h;
	ui_hit(0, 0, G.W, y, A_OV_CLOSE, 0);
	gfx_fill(0, y, G.W, h, 0xFF);
	gfx_fill(0, y, G.W, S(2), 0x00);
	gfx_text(S(20), y + S(18), G.W - S(150), it->title, TX_BOLD, S(16), AL_LEFT);
	ui_button(G.W - S(100), y + S(10), S(80), S(44), "Close", BTN_THIN, S(15), A_OV_CLOSE, 0);
	int gx = S(20), gy = y + S(66), gw = (G.W - S(46)) / 2, bh = S(52), gap = S(6);
	bool fav = item_is_favourite(it);
	const char* labels[8] = { "Open", fav ? "\xE2\x98\x85 Favourite" : "\xE2\x98\x86 Favourite",
		                      it->progress >= 100 ? "Mark unread" : "Mark read", it->pinned ? "Pinned: keep" : "Pin to Kindle",
		                      "Labels\xE2\x80\xA6", "Re-download article", "Archive in Readeck", "Remove from Kindle" };
	int acts[8] = { A_ITEM_OPEN, A_ITEM_FAV, A_ITEM_READ, A_ITEM_PIN, A_ITEM_LABELS, A_ITEM_REFRESH, A_ITEM_ARCHIVE, A_ITEM_REMOVE };
	for (int i = 0; i < 8; i++) {
		int bx = gx + (i % 2) * (gw + gap), by = gy + (i / 2) * (bh + gap);
		btn_style st = i == 0 ? BTN_PRIMARY : ((i == 1 && fav) || (i == 3 && it->pinned)) ? BTN_SELECTED : BTN_THIN;
		ui_button(bx, by, gw, bh, labels[i], st, S(15), acts[i], 0);
	}
	if (notes) {
		char* l = malloc(strlen(it->note) + 16);
		if (!l) abort();
		sprintf(l, it->note[0] ? "Note: %s" : "Add a note\xE2\x80\xA6", it->note);
		ui_button(gx, gy + 4 * (bh + gap), 2 * gw + gap, bh, l, BTN_THIN, S(15), A_ITEM_NOTE, 0);
		free(l);
		gy += bh + gap;
	}
	gfx_text(S(20), gy + 4 * (bh + gap) + S(8), G.W - S(40), A.status[0] ? A.status : "Changes go to Readeck at the next sync.",
	         TX_ITALIC, S(13), AL_LEFT);
}

static int sync_line_y = -1;

/* background sync progress: repaint just the status line, not the whole page */
void lib_draw_sync_line(void)
{
	if (sync_line_y < 0 || A.asleep) return;
	if (!A.sync_msg[0]) { app_redraw(false); return; }
	/* each repaint holds up the screen for the next tap, and a sync can report many times a second */
	static long last;
	long        now = app_ms();
	if (last && now - last < 1000) return;
	last = now;
	int h = S(26);
	gfx_fill(S(28), sync_line_y - S(2), G.W - S(200), h, 0xFF);
	gfx_text(S(28), sync_line_y, G.W - S(200), A.sync_msg, TX_ITALIC, S(14), AL_LEFT);
	gfx_refresh_rect(S(28), sync_line_y - S(2), G.W - S(200), h, RF_FAST);
}

/* actions that change the library over the network wait for a background sync */
static bool busy_syncing(void)
{
	if (!app_syncing()) return false;
	snprintf(A.status, sizeof(A.status), "A sync is running \xE2\x80\x94 try again when it finishes.");
	app_status(A.status);
	return true;
}

void lib_draw(void)
{
	static const char* const R[]  = { "Search", "Browse", "Sync", "Settings", "Exit" };
	static const int         RA[] = { A_LIB_FIND, A_LIB_BROWSE, A_LIB_SYNC, A_LIB_SETTINGS, A_LIB_EXIT };
	int                      RW[] = { S(96), S(104), S(88), S(108), S(72) };
	int                      y    = ui_header("Readeck", NULL, 0, R, 5, RA, RW);

	/* status line */
	char rule[160], info[300], clk[16], bat[16], right[48];
	rule_summary(&A.cfg, rule, sizeof(rule));
	int pend = A.hl_unsent;
	char when[32];
	synced_when(when, sizeof(when));
	for (size_t i = 0; i < A.st.count; i++) pend += item_pending(&A.st.items[i]);
	bool more = pend || A.sync_note[0]; /* no room for the rule as well, and these matter more */
	snprintf(info, sizeof(info), "%d on Kindle%s%s%s%s%s%s%s", count_where(0), more ? "" : " \xC2\xB7 ", more ? "" : rule,
	         when[0] ? " \xC2\xB7 synced " : "", when,
	         pend ? " \xC2\xB7 changes waiting" : "", A.sync_note[0] ? " \xC2\xB7 " : "", A.sync_note);
	app_clock(clk, sizeof(clk));
	app_battery(bat, sizeof(bat));
	snprintf(right, sizeof(right), "%s%s%s", clk, bat[0] ? " \xC2\xB7 " : "", bat);
	int px = S(14);
	sync_line_y = y + S(10);
	gfx_text(S(28), y + S(10), G.W - S(200), A.sync_msg[0] ? A.sync_msg : info, TX_ITALIC, px, AL_LEFT);
	gfx_text(G.W - S(170), y + S(10), S(142), right, 0, px, AL_RIGHT);
	y += S(38);
	ui_hline(0, y, G.W, 1, 0xBB);
	y += S(12);

	if (A.err[0]) draw_error_banner(&y);

	/* filter chips + sort */
	char c0[32], c1[32], c2[32];
	snprintf(c0, sizeof(c0), "All %d", count_where(0));
	snprintf(c1, sizeof(c1), "In progress %d", count_where(1));
	snprintf(c2, sizeof(c2), "Pinned %d", count_where(2));
	const char* chips[3] = { c0, c1, c2 };
	int         cx       = S(28), ch = S(44);
	for (int i = 0; i < 3; i++) {
		int w = gfx_text_width(chips[i], 0, S(15)) + S(24);
		ui_button(cx, y, w, ch, chips[i], A.lib_filter == i ? BTN_SELECTED : BTN_OUTLINE, S(15), A_LIB_FILTER, i);
		cx += w + S(8);
	}
	char lab[160];
	if (A.lib_filter == 3) snprintf(lab, sizeof(lab), "\xE2\x98\x85 \xC3\x97");
	else if (A.lib_filter == 4) snprintf(lab, sizeof(lab), "%s \xC3\x97", A.lib_label);
	else if (A.lib_filter == 5) snprintf(lab, sizeof(lab), "\xE2\x80\x9C%.60s\xE2\x80\x9D %zu \xC3\x97", A.lib_search, A.nvis);
	else snprintf(lab, sizeof(lab), "Labels");
	char sortl[48];
	snprintf(sortl, sizeof(sortl), "\xE2\x87\x85 %s", SORT_SHORT[A.cfg.sort]);
	int sw = gfx_text_width(sortl, 0, S(15)) + S(24);
	int lw = gfx_text_width(lab, 0, S(15)) + S(24), room = G.W - S(28) - sw - S(8) - cx;
	if (lw > room) lw = room;
	ui_button(cx, y, lw, ch, lab, A.lib_filter >= 3 ? BTN_SELECTED : BTN_OUTLINE, S(15),
	          A.lib_filter >= 3 ? A_LIB_CLEAR_LABEL : A_LIB_LABELS, 0);
	ui_button(G.W - S(28) - sw, y, sw, ch, sortl, BTN_THIN, S(15), A_LIB_SORT, 0);
	y += ch + S(8);

	/* rows */
	lib_top      = y;
	int footer   = S(60) + S(28);
	lib_rows     = (G.H - y - footer) / row_h();
	if (lib_rows < 1) lib_rows = 1;
	size_t pages = A.nvis ? (A.nvis + (size_t) lib_rows - 1) / (size_t) lib_rows : 1;
	if (A.lib_page >= pages) A.lib_page = pages - 1;

	if (!A.nvis) {
		const char* msg = !A.cfg.token[0] ? "Not connected yet.\nOpen Settings \xE2\x86\x92 Device \xE2\x86\x92 Server to sign in."
		                  : A.lib_filter == 5 ? "No article on the Kindle has all of those words.\nBrowse can search the server."
		                  : A.lib_filter ? "Nothing here with this filter."
		                                 : "Nothing on the Kindle yet.\nTap Sync, or Browse to pick articles.";
		gfx_text_box(S(40), G.H / 3, G.W - S(80), G.H / 3, msg, 0, S(18), true, false);
	}
	for (int r = 0; r < lib_rows; r++) {
		size_t vi = A.lib_page * (size_t) lib_rows + (size_t) r;
		if (vi >= A.nvis) break;
		rk_item* it = &A.st.items[A.vis[vi]];
		int      ry = y + r * row_h();
		int      tp = S(19);
		const char* tt = it->title[0] ? it->title : it->url;
		int nl = gfx_text_lines(S(28), ry + S(12), G.W - S(56), ui_line_h(tp), 2, tt, TX_BOLD, tp, false);
		int th = (nl > 0 ? nl : 1) * ui_line_h(tp);
		char meta[300], d[24], prog[32] = "";
		date_short(it->created, d, sizeof(d));
		char len[24];
		item_length(it, len, sizeof(len));
		if (it->progress >= 100) snprintf(prog, sizeof(prog), " \xC2\xB7 read");
		else if (it->progress > 0) snprintf(prog, sizeof(prog), " \xC2\xB7 %d%%", it->progress);
		snprintf(meta, sizeof(meta), "%s%s%s%s%s%s%s%s%s", it->site, it->site[0] ? " \xC2\xB7 " : "", len,
		         d[0] ? " \xC2\xB7 added " : "", d, prog, it->pinned ? " \xC2\xB7 pinned" : "",
		         it->note[0] ? " \xC2\xB7 note" : "", item_is_favourite(it) ? " \xC2\xB7 \xE2\x98\x85" : "");
		int my = ry + S(12) + th + S(8);
		const char* where = A.lib_filter == 5 ? found_text(it) : NULL;
		if (where && *where) snprintf(meta, sizeof(meta), "%s%s%s", it->site, it->site[0] ? " \xC2\xB7 " : "", where);
		else where = NULL;
		gfx_text(S(28), my, where ? G.W - S(56) : G.W - S(250), meta, TX_ITALIC, S(14), AL_LEFT);
		if (!where && it->downloaded && it->downloaded_words && it->word_count && abs(it->word_count - it->downloaded_words) > 20) {
			const char* b = "updated in Readeck";
			int         bw = gfx_text_width(b, 0, S(12)) + S(14);
			gfx_frame(G.W - S(28) - bw, my - S(2), bw, S(22), 1, 0x00);
			gfx_text(G.W - S(28) - bw + S(7), my + S(2), bw, b, 0, S(12), AL_LEFT);
		}
		if (it->progress > 0 && it->progress < 100) ui_progress(S(28), ry + row_h() - S(12), G.W - S(56), S(4), it->progress);
		ui_hline(S(28), ry + row_h() - 2, G.W - S(56), 1, 0xBB);
		ui_hit(0, ry, G.W, row_h(), A_LIB_OPEN, (int) vi);
	}

	/* footer */
	int fy = G.H - S(60);
	gfx_text(S(28), fy - S(26), G.W - S(56), "Hold an article for more: favourite, mark unread, pin, labels, remove", TX_ITALIC,
	         S(13), AL_CENTER);
	ui_hline(0, fy, G.W, S(2), 0x00);
	char pg[48];
	snprintf(pg, sizeof(pg), "%zu / %zu", A.lib_page + 1, pages);
	gfx_text(G.W / 4, fy + (S(60) - S(15)) / 2, G.W / 2, pg, 0, S(15), AL_CENTER);
	gfx_text(0, fy + (S(60) - S(24)) / 2, G.W / 4, "\xE2\x80\xB9", 0, S(24), AL_CENTER);
	gfx_text(G.W * 3 / 4, fy + (S(60) - S(24)) / 2, G.W / 4, "\xE2\x80\xBA", 0, S(24), AL_CENTER);
	ui_hit(0, fy, G.W / 3, S(60), A_LIB_PREV, 0);
	ui_hit(G.W * 2 / 3, fy, G.W / 3, S(60), A_LIB_NEXT, 0);

	if (A.ov == OV_SORT) draw_sort_menu();
	else if (A.ov == OV_ITEM) draw_item_sheet();
	else if (A.ov == OV_INPUT) ask_draw();
}

void lib_hold(int x, int y)
{
	const hit* h = ui_find(x, y);
	if (!h || h->action != A_LIB_OPEN || A.ov != OV_NONE) return;
	rk_item* it = &A.st.items[A.vis[h->arg]];
	snprintf(A.item_id, sizeof(A.item_id), "%s", it->id);
	A.status[0] = '\0';
	A.ov        = OV_ITEM;
	app_redraw(false);
}

static void item_action(int act)
{
	rk_item* it = store_find(&A.st, A.item_id);
	if (!it) { A.ov = OV_NONE; app_redraw(false); return; }
	switch (act) {
	case A_ITEM_OPEN: A.ov = OV_NONE; reader_open(it); return;
	case A_ITEM_NOTE: note_open(it); return;
	case A_ITEM_FAV:
		store_set_favourite(&A.st, it, !item_is_favourite(it));
		snprintf(A.status, sizeof(A.status), "%s. It goes to Readeck at the next sync.", item_is_favourite(it) ? "Added to favourites" : "Removed from favourites");
		break;
	case A_ITEM_READ:
		if (it->progress >= 100) { store_set_progress(&A.st, it, 0, 0); snprintf(A.status, sizeof(A.status), "Back to unread (0%%)."); }
		else { store_set_progress(&A.st, it, 0, 100); snprintf(A.status, sizeof(A.status), "Marked read (100%%)."); }
		break;
	case A_ITEM_PIN:
		it->pinned = !it->pinned;
		snprintf(A.status, sizeof(A.status), it->pinned ? "Pinned: kept whatever the sync rule says." : "Unpinned: the sync rule decides whether it stays.");
		break;
	case A_ITEM_LABELS:
		A.label_for  = LABEL_FOR_ITEM;
		A.label_page = 0;
		A.ov         = OV_LABEL_PICK;
		break;
	case A_ITEM_REFRESH: {
		if (busy_syncing()) return;
		app_status("Fetching the latest text\xE2\x80\xA6");
		bool on = false;
		if (!dev_wifi_ensure(30, &on, app_status)) {
			if (on && A.cfg.wifi_off_after_sync) dev_wifi_off();
			snprintf(A.status, sizeof(A.status), "Wi-Fi isn't connected. The copy on the Kindle is unchanged.");
			break;
		}
		char err[256] = "", id[64];
		snprintf(id, sizeof(id), "%s", it->id);
		bool was_pinned = it->pinned;
		/* the new text replaces the old when it's all here, so a failure loses nothing */
		int rc = sync_fetch_one(&A.cfg, &A.st, A.tmp, id, true, err, sizeof(err));
		it = store_find(&A.st, id);
		if (it) it->pinned = was_pinned;
		if (on && A.cfg.wifi_off_after_sync) dev_wifi_off();
		snprintf(A.status, sizeof(A.status), rc ? "Couldn't re-download, so the old copy stays: %s" : "Updated. Your place is kept by percentage.", err);
		break;
	}
	case A_ITEM_ARCHIVE:
		store_mark_archive(&A.st, it);
		A.ov = OV_NONE;
		break;
	case A_ITEM_REMOVE:
		it->excluded = true;
		it->pinned   = false;
		store_delete_files(&A.st, it);
		A.ov = OV_NONE;
		break;
	}
	app_save_soon();
	lib_build_visible();
	app_redraw(false);
}

void lib_action(const hit* h, const in_event* ev)
{
	(void) ev;
	if (A.ov == OV_SORT) {
		if (h && h->action == A_SORT_PICK) {
			A.cfg.sort = (lib_sort) h->arg;
			app_save_settings();
		}
		A.ov = OV_NONE;
		lib_build_visible();
		app_redraw(false);
		return;
	}
	if (A.ov == OV_ITEM) {
		if (!h || h->action == A_OV_CLOSE) { A.ov = OV_NONE; app_redraw(false); return; }
		item_action(h->action);
		return;
	}
	if (!h) return;
	if (A.ov == OV_INPUT) {
		int go = ask_action(h);
		if (go > 0 && A.input_for == INPUT_NOTE) {
			rk_item* it = store_find(&A.st, A.item_id);
			if (it) { store_set_note(&A.st, it, A.note); app_save_soon(); }
		} else if (go > 0) lib_find(A.input);
		if (go > 0) lib_build_visible();
		if (go) app_redraw(go > 0);
		return;
	}
	size_t pages = A.nvis ? (A.nvis + (size_t) lib_rows - 1) / (size_t) lib_rows : 1;
	switch (h->action) {
	case A_LIB_FIND: ask_open(INPUT_FIND, A.lib_filter == 5 ? A.lib_search : ""); break;
	case A_LIB_BROWSE: browse_open(); break;
	case A_LIB_SYNC: app_sync(true); break;
	case A_LIB_SETTINGS: app_set_screen(SCR_SETTINGS); break;
	case A_LIB_EXIT: A.running = false; break;
	case A_LIB_FILTER:
		A.lib_filter = h->arg;
		A.lib_page   = 0;
		lib_build_visible();
		app_redraw(false);
		break;
	case A_LIB_LABELS: A.label_page = 0; app_set_screen(SCR_LABELS); break;
	case A_LIB_CLEAR_LABEL: A.lib_filter = 0; lib_build_visible(); app_redraw(false); break;
	case A_LIB_SORT: A.ov = OV_SORT; app_redraw(false); break;
	case A_LIB_OPEN: reader_open(&A.st.items[A.vis[h->arg]]); break;
	case A_LIB_PREV: if (A.lib_page > 0) { A.lib_page--; app_redraw(false); } break;
	case A_LIB_NEXT: if (A.lib_page + 1 < pages) { A.lib_page++; app_redraw(false); } break;
	case A_ERR_RETRY: A.err[0] = '\0'; app_sync(true); break;
	case A_ERR_DETAILS: A.err_open = !A.err_open; app_redraw(false); break;
	case A_ERR_DISMISS: A.err[0] = '\0'; app_redraw(false); break;
	default: break;
	}
}

/* ------------------------------------------------------------ labels */

typedef struct {
	char name[128];
	int  on_kindle, on_server;
} label_count;

static int collect_labels(label_count* out, int max)
{
	int n = 0;
	for (size_t i = 0; i < A.st.count; i++) {
		rk_item* it = &A.st.items[i];
		for (int l = 0; l < it->nlabels; l++) {
			int k;
			for (k = 0; k < n; k++)
				if (!strcmp(out[k].name, it->labels[l])) break;
			if (k == n) {
				if (n >= max) continue;
				memset(&out[n], 0, sizeof(out[n]));
				snprintf(out[n].name, sizeof(out[n].name), "%s", it->labels[l]);
				n++;
			}
			out[k].on_server++;
			if (on_kindle(it)) out[k].on_kindle++;
		}
	}
	/* alphabetical */
	for (int a = 1; a < n; a++)
		for (int b = a; b > 0 && strcasecmp(out[b - 1].name, out[b].name) > 0; b--) {
			label_count t = out[b];
			out[b]        = out[b - 1];
			out[b - 1]    = t;
		}
	return n;
}

static label_count LC[200];

void labels_draw(void)
{
	int y = ui_header("Labels", "\xE2\x80\xB9 Library", A_LABELS_BACK, NULL, 0, NULL, NULL);
	gfx_text(S(24), y + S(12), G.W / 2, "Tap a label to filter the library", TX_ITALIC, S(14), AL_LEFT);
	gfx_text(G.W / 2, y + S(12), G.W / 2 - S(24), "on Kindle / on server", TX_ITALIC, S(14), AL_RIGHT);
	y += S(40);
	ui_hline(0, y, G.W, 1, 0xBB);
	int fav_k = 0, fav_s = 0;
	for (size_t i = 0; i < A.st.count; i++)
		if (item_is_favourite(&A.st.items[i])) { fav_s++; fav_k += on_kindle(&A.st.items[i]); }
	char c[32];
	snprintf(c, sizeof(c), "%d / %d", fav_k, fav_s);
	gfx_text(S(24), y + S(20), S(40), "\xE2\x98\x85", 0, S(20), AL_LEFT);
	gfx_text(S(60), y + S(20), G.W / 2, "Favourites", TX_BOLD, S(18), AL_LEFT);
	gfx_text(G.W / 2, y + S(22), G.W / 2 - S(24), c, 0, S(15), AL_RIGHT);
	ui_hit(0, y, G.W, S(64), A_LABELS_FAVS, 0);
	y += S(64);
	ui_hline(S(24), y, G.W - S(48), S(2), 0x00);
	int n    = collect_labels(LC, 200);
	int rh   = S(58);
	int rows = (G.H - y - S(60)) / rh;
	if (rows < 1) rows = 1;
	int pages = n ? (n + rows - 1) / rows : 1;
	if ((int) A.label_page >= pages) A.label_page = (size_t) pages - 1;
	if (!n) gfx_text(S(24), y + S(30), G.W - S(48), "No labels yet. Add them in Readeck or with Hold \xE2\x86\x92 Labels.", TX_ITALIC, S(15), AL_LEFT);
	for (int r = 0; r < rows; r++) {
		int i = (int) A.label_page * rows + r;
		if (i >= n) break;
		int ry = y + r * rh;
		gfx_text(S(60), ry + (rh - S(18)) / 2, G.W / 2, LC[i].name, 0, S(18), AL_LEFT);
		snprintf(c, sizeof(c), "%d / %d", LC[i].on_kindle, LC[i].on_server);
		gfx_text(G.W / 2, ry + (rh - S(15)) / 2, G.W / 2 - S(24), c, 0, S(15), AL_RIGHT);
		gfx_frame(S(28), ry + (rh - S(16)) / 2, S(16), S(16), 2, 0x00);
		ui_hline(S(24), ry + rh - 1, G.W - S(48), 1, 0xDD);
		ui_hit(0, ry, G.W, rh, A_LABELS_PICK, i);
	}
	int fy = G.H - S(60);
	ui_hline(0, fy, G.W, S(2), 0x00);
	char pg[32];
	snprintf(pg, sizeof(pg), "%zu / %d", A.label_page + 1, pages);
	gfx_text(0, fy + (S(60) - S(15)) / 2, G.W, pg, 0, S(15), AL_CENTER);
	ui_hit(0, fy, G.W / 3, S(60), A_LABEL_PREV, 0);
	ui_hit(G.W * 2 / 3, fy, G.W / 3, S(60), A_LABEL_NEXT, 0);
}

void labels_action(const hit* h)
{
	switch (h->action) {
	case A_LABELS_BACK: app_set_screen(SCR_LIBRARY); break;
	case A_LABELS_FAVS: A.lib_filter = 3; A.lib_page = 0; app_set_screen(SCR_LIBRARY); break;
	case A_LABELS_PICK: {
		collect_labels(LC, 200);
		snprintf(A.lib_label, sizeof(A.lib_label), "%s", LC[h->arg].name);
		A.lib_filter = 4;
		A.lib_page   = 0;
		app_set_screen(SCR_LIBRARY);
		break;
	}
	case A_LABEL_PREV: if (A.label_page) { A.label_page--; app_redraw(false); } break;
	case A_LABEL_NEXT: A.label_page++; app_redraw(false); break;
	}
}

/* ------------------------------------------------------------ label picker (overlay) */

void label_pick_draw(void)
{
	int n     = collect_labels(LC, 200);
	int top   = S(120);
	int rh    = S(56);
	int rows  = (G.H - top - S(180)) / rh;
	int pages = n ? (n + rows - 1) / rows : 1;
	if ((int) A.label_page >= pages) A.label_page = (size_t) pages - 1;
	ui_hit(0, 0, G.W, G.H, A_OV_CLOSE, 0);
	int x = S(40), w = G.W - S(80), h = G.H - top - S(60);
	gfx_fill(x + S(6), top + S(6), w, h, 0x00);
	gfx_fill(x, top, w, h, 0xFF);
	gfx_frame(x, top, w, h, S(2), 0x00);
	rk_item*    it    = A.label_for == LABEL_FOR_ITEM ? store_find(&A.st, A.item_id) : NULL;
	const char* title = A.label_for == LABEL_FOR_ITEM ? "Labels for this article" : "Choose a label";
	gfx_text(x + S(18), top + S(16), w - S(140), title, TX_BOLD, S(17), AL_LEFT);
	ui_button(x + w - S(110), top + S(8), S(96), S(44), "Done", BTN_THIN, S(15), A_OV_CLOSE, 0);
	int y = top + S(62);
	if (A.label_for != LABEL_FOR_ITEM) {
		ui_button(x + S(18), y, w - S(36), S(48), "Any label", BTN_THIN, S(15), A_LABEL_ANY, 0);
		y += S(58);
	}
	for (int r = 0; r < rows; r++) {
		int i = (int) A.label_page * rows + r;
		if (i >= n) break;
		int  ry  = y + r * rh;
		bool sel = it ? item_has_label(it, LC[i].name)
		              : A.label_for == LABEL_FOR_RULE ? !strcmp(A.cfg.rule_label, LC[i].name) : !strcmp(A.br_label, LC[i].name);
		gfx_frame(x + S(18), ry + (rh - S(24)) / 2, S(24), S(24), 2, 0x00);
		if (sel) gfx_fill(x + S(23), ry + (rh - S(24)) / 2 + S(5), S(14), S(14), 0x00);
		gfx_text(x + S(58), ry + (rh - S(17)) / 2, w - S(80), LC[i].name, sel ? TX_BOLD : 0, S(17), AL_LEFT);
		ui_hline(x + S(18), ry + rh - 1, w - S(36), 1, 0xDD);
		ui_hit(x, ry, w, rh, A_LABEL_PICK, i);
	}
	if (!n) gfx_text(x + S(18), y + S(10), w - S(36), "No labels in your library yet.", TX_ITALIC, S(15), AL_LEFT);
	int by = top + h - S(60);
	if (pages > 1) {
		ui_button(x + S(18), by, S(120), S(46), "\xE2\x80\xB9 Prev", BTN_THIN, S(15), A_LABEL_PREV, 0);
		ui_button(x + w - S(138), by, S(120), S(46), "Next \xE2\x80\xBA", BTN_THIN, S(15), A_LABEL_NEXT, 0);
	}
}

void label_pick_action(const hit* h)
{
	collect_labels(LC, 200);
	switch (h->action) {
	case A_LABEL_PREV: if (A.label_page) A.label_page--; break;
	case A_LABEL_NEXT: A.label_page++; break;
	case A_LABEL_ANY:
		if (A.label_for == LABEL_FOR_RULE) { A.cfg.rule_label[0] = 0; app_save_settings(); }
		else if (A.label_for == LABEL_FOR_BROWSE) { A.br_label[0] = 0; A.br_offset = 0; A.ov = OV_NONE; browse_open(); return; }
		A.ov = OV_NONE;
		break;
	case A_LABEL_PICK: {
		const char* name = LC[h->arg].name;
		if (A.label_for == LABEL_FOR_ITEM) {
			rk_item* it = store_find(&A.st, A.item_id);
			if (it) store_change_label(&A.st, it, name, !item_has_label(it, name));
			app_save_soon();
		} else if (A.label_for == LABEL_FOR_RULE) {
			snprintf(A.cfg.rule_label, sizeof(A.cfg.rule_label), "%s", name);
			app_save_settings();
			A.ov = OV_NONE;
		} else if (A.label_for == LABEL_FOR_BROWSE) {
			snprintf(A.br_label, sizeof(A.br_label), "%s", name);
			A.br_offset = 0;
			A.ov        = OV_NONE;
			browse_open();
			return;
		}
		break;
	}
	case A_OV_CLOSE:
		A.ov = A.label_for == LABEL_FOR_ITEM ? OV_ITEM : OV_NONE;
		break;
	}
	app_redraw(false);
}

/* ------------------------------------------------------------ browse */

static int br_rows(void) { return (G.H - S(64) - S(226) - S(130)) / S(92); }

void browse_open(void)
{
	if (A.screen != SCR_BROWSE) { A.prev_screen = A.screen; A.screen = SCR_BROWSE; A.ov = OV_NONE; }
	app_status("Asking Readeck\xE2\x80\xA6");
	A.br_msg[0] = '\0';
	json_free(A.br_items);
	A.br_items = NULL;
	if (!app_wifi()) {
		snprintf(A.br_msg, sizeof(A.br_msg), "Wi-Fi isn't connected. Browse needs a connection to your server.");
	} else {
		api_ctx a;
		api_init(&a, &A.cfg, A.tmp);
		api_query q = { .archived = A.br_tab == 0 ? 0 : A.br_tab == 1 ? 1 : -1, .marked = A.br_favs, .label = A.br_label,
			            .oldest = A.br_oldest, .limit = br_rows(), .offset = A.br_offset, .search = A.br_search };
		A.br_items = api_list(&a, &q, &A.br_total);
		if (!A.br_items)
			snprintf(A.br_msg, sizeof(A.br_msg), a.last.status ? "Readeck answered HTTP %d." : "Couldn't reach your Readeck server.",
			         a.last.status);
	}
	app_redraw(true);
}

static bool id_on_kindle(const char* id)
{
	rk_item* it = store_find(&A.st, id);
	return it && on_kindle(it);
}

void ask_open(int what, const char* text)
{
	if (what == INPUT_NOTE) snprintf(A.note, sizeof(A.note), "%s", text);
	else snprintf(A.input, sizeof(A.input), "%s", text);
	A.input_for = what;
	A.kb_shift = A.kb_sym = false;
	A.ov                  = OV_INPUT;
	app_redraw(false);
}

void note_open(const rk_item* it)
{
	if (strlen(it->note) >= sizeof(A.note)) { /* saving would cut it short */
		app_status("This note is too long to edit here. Change it in Readeck.");
		return;
	}
	ask_open(INPUT_NOTE, it->note);
}

static int ask_extra(void) { return A.input_for == INPUT_NOTE ? S(28) : 0; } /* room for two lines more */
static int ask_top(void) { return G.H - S(250) - S(170) - ask_extra(); }

/* What's been typed: all that a letter changes */
static void ask_field(void)
{
	int extra = ask_extra(), y = ask_top(), w = A.input_for;
	gfx_fill(S(20), y + S(60), G.W - S(40), S(56) + extra, 0xFF);
	gfx_frame(S(20), y + S(60), G.W - S(40), S(56) + extra, S(2), 0x00);
	char t[640];
	if (w == INPUT_NOTE) { /* the end of it, where the typing happens */
		size_t from = strlen(A.note) > 180 ? strlen(A.note) - 180 : 0;
		while ((A.note[from] & 0xC0) == 0x80) from++;
		snprintf(t, sizeof(t), "%s%s|", from ? "\xE2\x80\xA6" : "", A.note + from);
		gfx_text_box(S(32), y + S(68), G.W - S(64), S(72), t, 0, S(16), false, false);
	} else {
		snprintf(t, sizeof(t), "%s|", A.input);
		gfx_text(S(32), y + S(60) + (S(56) - S(17)) / 2, G.W - S(64), ui_tail(t, G.W - S(64), 0, S(17)), 0, S(17), AL_LEFT);
	}
}

void ask_draw(void)
{
	static const char* const TITLE[] = { "", "Search your Readeck", "Save a link to Readeck", "Search the Kindle", "Find in this article",
		                                 "Note on this article" };
	static const char* const HINT[]  = { "", "Searches titles, text, sites and labels on the server.",
		                                 "Readeck fetches the page; the Kindle downloads and pins it once it's ready.",
		                                 "Titles, text, sites, labels and notes of the articles here. No Wi-Fi needed.",
		                                 "Any of these words.", "It goes to Readeck with the next sync." };
	int extra = ask_extra(), kbh = S(250), ph = S(170) + extra, y = ask_top(), w = A.input_for;
	gfx_fill(0, y, G.W, ph, 0xFF);
	gfx_fill(0, y, G.W, S(2), 0x00);
	gfx_text(S(20), y + S(16), G.W / 2, TITLE[w], TX_BOLD, S(16), AL_LEFT);
	ui_button(G.W - S(220), y + S(8), S(100), S(42), "Cancel", BTN_THIN, S(14), A_IN_CANCEL, 0);
	ui_button(G.W - S(110), y + S(8), S(90), S(42), w == INPUT_LINK || w == INPUT_NOTE ? "Save" : w == INPUT_FIND_HERE ? "Find" : "Search", BTN_PRIMARY, S(14),
	          A_IN_GO, 0);
	ask_field();
	gfx_text(S(20), y + S(126) + extra, G.W - S(40), HINT[w], TX_ITALIC, S(13), AL_LEFT);
	keyboard_draw(G.H - kbh, kbh);
}

int ask_action(const hit* h)
{
	bool go = h->action == A_IN_GO || (h->action == A_SV_KEY && keyboard_is_enter(h->arg));
	if (h->action == A_SV_KEY && !go) {
		if (A.input_for == INPUT_NOTE) keyboard_type(A.note, sizeof(A.note), h->arg);
		else keyboard_type(A.input, sizeof(A.input), h->arg);
		/* what's above it stays as it is, and taps there do nothing */
		if (keyboard_changed()) {
			ui_reset_hits();
			ask_draw();
			app_refresh_part(ask_top(), G.H - ask_top());
		} else {
			ask_field();
			app_refresh_part(ask_top() + S(60), S(56) + ask_extra());
		}
		return 0;
	}
	if (!go && h->action != A_IN_CANCEL) return 0; /* what's underneath is covered */
	A.ov = OV_NONE;
	return go ? 1 : -1;
}

static bool looks_like_url(const char* u)
{
	return (!strncasecmp(u, "http://", 7) && u[7]) || (!strncasecmp(u, "https://", 8) && u[8]);
}

/* POST the link, give Readeck a moment to extract it, then download and pin it like "Get". If it's
 * still being extracted, pin it anyway: the next sync brings it down. */
static void save_link(const char* url)
{
	char u[600];
	snprintf(u, sizeof(u), "%s", url);
	if (!strstr(u, "://")) snprintf(u, sizeof(u), "https://%s", url); /* typed "example.com/x" */
	if (!looks_like_url(u)) { snprintf(A.status, sizeof(A.status), "That doesn't look like a web address."); return; }
	app_status("Saving to Readeck\xE2\x80\xA6");
	if (!app_wifi()) { snprintf(A.status, sizeof(A.status), "Wi-Fi isn't connected."); return; }
	api_ctx a;
	api_init(&a, &A.cfg, A.tmp);
	char id[64] = "";
	int  st     = api_save_link(&a, u, id, sizeof(id));
	if (st < 200 || st >= 300) {
		snprintf(A.status, sizeof(A.status), st ? "Readeck didn't take it (HTTP %d)." : "Couldn't reach your Readeck server.", st);
		return;
	}
	if (!id[0]) { snprintf(A.status, sizeof(A.status), "Saved to Readeck. It comes down with the next sync."); return; }
	if (app_syncing()) {
		rk_item* it = store_find(&A.st, id);
		if (!it) it = store_add(&A.st, id);
		if (it) { it->pinned = true; it->excluded = false; }
		snprintf(A.status, sizeof(A.status), "Saved and pinned. It comes down with the sync after this one.");
		return;
	}
	/* Readeck's bookmark state: 0 loaded, 1 error, 2 still loading */
	app_status("Readeck is fetching the page\xE2\x80\xA6");
	int state = 2;
	for (int i = 0; i < 20 && state == 2; i++) {
		jval* b = api_get(&a, id);
		if (b) state = (int) json_num(b, "state", 0);
		json_free(b);
		if (state == 2) sleep(1);
	}
	if (state == 2) {
		rk_item* it = store_find(&A.st, id);
		if (!it) it = store_add(&A.st, id);
		if (it) { it->pinned = true; it->excluded = false; }
		snprintf(A.status, sizeof(A.status), "Saved. Readeck is still fetching it; it comes down with the next sync.");
		return;
	}
	if (state == 1) {
		snprintf(A.status, sizeof(A.status), "Saved, but Readeck couldn't fetch that page.");
		return;
	}
	app_status("Downloading\xE2\x80\xA6");
	char err[256] = "";
	if (sync_fetch_one(&A.cfg, &A.st, A.tmp, id, false, err, sizeof(err)))
		snprintf(A.status, sizeof(A.status), "Saved to Readeck, but the download failed: %s", err);
	else snprintf(A.status, sizeof(A.status), "Saved, downloaded and pinned.");
}

void browse_draw(void)
{
	int y = ui_header("On the server", "\xE2\x80\xB9 Library", A_BR_BACK, NULL, 0, NULL, NULL);
	y += S(12);
	const char* tabs[3] = { "Reading list", "Archived", "All" };
	ui_segmented(S(24), y, G.W - S(48), S(46), tabs, 3, A.br_tab, S(15), A_BR_TAB);
	y += S(56);
	char lab[160];
	snprintf(lab, sizeof(lab), "Label: %s \xE2\x96\xBE", A.br_label[0] ? A.br_label : "any");
	int w1 = (G.W - S(48) - S(16)) / 3;
	ui_button(S(24), y, w1, S(46), A.br_oldest ? "Oldest first" : "Newest first", BTN_THIN, S(14), A_BR_SORT, 0);
	ui_button(S(24) + w1 + S(8), y, w1, S(46), lab, BTN_THIN, S(14), A_BR_LABEL, 0);
	ui_button(S(24) + 2 * (w1 + S(8)), y, w1, S(46), "\xE2\x98\x85 Favourites", A.br_favs ? BTN_SELECTED : BTN_THIN, S(14), A_BR_FAVS, 0);
	y += S(56);
	{
		int  ws = G.W - S(48) - S(8) - w1;
		char sl[260];
		if (A.br_search[0]) {
			snprintf(sl, sizeof(sl), "Search: %s", A.br_search);
			ui_button(S(24), y, ws - S(54), S(46), sl, BTN_SELECTED, S(14), A_BR_SEARCH, 0);
			ui_button(S(24) + ws - S(46), y, S(46), S(46), "\xC3\x97", BTN_THIN, S(18), A_BR_CLEAR_SEARCH, 0);
		} else {
			ui_button(S(24), y, ws, S(46), "Search\xE2\x80\xA6", BTN_THIN, S(14), A_BR_SEARCH, 0);
		}
		ui_button(S(24) + ws + S(8), y, w1, S(46), "+ Save a link", BTN_THIN, S(14), A_BR_SAVE_LINK, 0);
	}
	y += S(56);
	char cl[200];
	if (A.br_total >= 0 && A.br_items)
		snprintf(cl, sizeof(cl), "%ld bookmark%s \xC2\xB7 live from %s", A.br_total, A.br_total == 1 ? "" : "s", A.cfg.server);
	else snprintf(cl, sizeof(cl), "Live from %s", A.cfg.server);
	gfx_text(S(24), y, G.W - S(48), cl, TX_ITALIC, S(14), AL_LEFT);
	y += S(28);
	ui_hline(0, y, G.W, 1, 0xBB);

	if (A.br_msg[0]) {
		gfx_text_box(S(40), y + S(60), G.W - S(80), S(200), A.br_msg, 0, S(17), true, false);
		ui_button(G.W / 2 - S(80), y + S(170), S(160), S(50), "Retry", BTN_PRIMARY, S(16), A_BR_RETRY, 0);
	}
	int i = 0, rh = S(92), missing = 0;
	for (jval* b = A.br_items ? A.br_items->child : NULL; b; b = b->next, i++) {
		int         ry  = y + S(4) + i * rh;
		const char* id  = json_str(b, "id", "");
		bool        on  = id_on_kindle(id);
		missing += !on;
		const char* bt = json_str(b, "title", "(untitled)");
		int th = gfx_text_box(S(24), ry + S(10), G.W - S(180), ui_line_h(S(17)) * 2, bt, TX_BOLD, S(17), false, true);
		if (th <= 0 || th > ui_line_h(S(17)) * 2) th = ui_line_h(S(17)) * 2;
		gfx_text_box(S(24), ry + S(10), G.W - S(180), th + S(4), bt, TX_BOLD, S(17), false, false);
		char meta[300], d[24];
		date_short(json_str(b, "created", ""), d, sizeof(d));
		int  wc = (int) json_num(b, "word_count", 0);
		char len[24];
		if (!wc && !strcmp(json_str(b, "type", ""), "photo")) snprintf(len, sizeof(len), "picture");
		else snprintf(len, sizeof(len), "%d min", wc > 0 ? (wc + 199) / 200 : 0);
		snprintf(meta, sizeof(meta), "%s \xC2\xB7 %s \xC2\xB7 %s%s", json_str(b, "site_name", ""), len, d,
		         json_bool(b, "is_archived", false) ? " \xC2\xB7 archived" : "");
		gfx_text(S(24), ry + S(14) + th, G.W - S(180), meta, TX_ITALIC, S(13), AL_LEFT);
		ui_button(G.W - S(140), ry + (rh - S(46)) / 2, S(116), S(46), on ? "\xE2\x9C\x93 On Kindle" : "Get",
		          on ? BTN_SELECTED : BTN_OUTLINE, S(14), A_BR_GET, i);
		ui_hline(S(24), ry + rh - 1, G.W - S(48), 1, 0xBB);
	}
	int fy = G.H - S(60);
	bool more = A.br_items && missing, said = A.status[0] && A.screen == SCR_BROWSE;
	if (more) {
		char m[64];
		snprintf(m, sizeof(m), "%d not on the Kindle yet", missing);
		if (said) gfx_text_box(S(24), fy - S(62), G.W - S(48) - S(206), S(56), A.status, TX_ITALIC, S(13), false, false);
		else gfx_text(S(24), fy - S(54), G.W / 2, m, 0, S(14), AL_LEFT);
		ui_button(G.W - S(24) - S(190), fy - S(62), S(190), S(48), "Get whole page", BTN_OUTLINE, S(15), A_BR_GET_PAGE, 0);
	}
	ui_hline(0, fy, G.W, S(2), 0x00);
	int  per   = br_rows();
	long pages = A.br_total > 0 ? (A.br_total + per - 1) / per : 1;
	char pg[48];
	snprintf(pg, sizeof(pg), "%d / %ld", A.br_offset / (per ? per : 1) + 1, pages);
	gfx_text(0, fy + (S(60) - S(15)) / 2, G.W, pg, 0, S(15), AL_CENTER);
	gfx_text(0, fy + (S(60) - S(24)) / 2, G.W / 4, "\xE2\x80\xB9", 0, S(24), AL_CENTER);
	gfx_text(G.W * 3 / 4, fy + (S(60) - S(24)) / 2, G.W / 4, "\xE2\x80\xBA", 0, S(24), AL_CENTER);
	ui_hit(0, fy, G.W / 3, S(60), A_BR_PREV, 0);
	ui_hit(G.W * 2 / 3, fy, G.W / 3, S(60), A_BR_NEXT, 0);
	if (said && !more) gfx_text(S(24), fy - S(24), G.W - S(48), A.status, TX_ITALIC, S(13), AL_LEFT);
	if (A.ov == OV_INPUT) ask_draw();
}

/* Get an article, or take it off again. false: it didn't come, and err says why */
static bool br_get(jval* b, char* err, size_t errn)
{
	const char* id = json_str(b, "id", "");
	rk_item*    it = store_find(&A.st, id);
	if (it && on_kindle(it)) {
		/* toggle off: take it off the Kindle */
		it->pinned   = false;
		it->excluded = true;
		store_delete_files(&A.st, it);
		snprintf(A.status, sizeof(A.status), "Removed from the Kindle. It stays in Readeck.");
		return true;
	}
	char line[200];
	snprintf(line, sizeof(line), "Downloading \xE2\x80\x9C%.60s\xE2\x80\x9D\xE2\x80\xA6", json_str(b, "title", ""));
	app_status(line);
	err[0] = '\0';
	if (!app_wifi()) snprintf(err, errn, "Wi-Fi isn't connected.");
	else if (!sync_fetch_one(&A.cfg, &A.st, A.tmp, id, false, err, errn)) {
		snprintf(A.status, sizeof(A.status), "On the Kindle and pinned.");
		return true;
	}
	snprintf(A.status, sizeof(A.status), "Couldn't get it: %s", err);
	return false;
}

void browse_action(const hit* h)
{
	int per = br_rows();
	if (A.ov == OV_INPUT) {
		int go = ask_action(h);
		if (go < 0) app_redraw(false);
		if (go <= 0) return;
		if (A.input_for == INPUT_SEARCH) {
			snprintf(A.br_search, sizeof(A.br_search), "%s", A.input);
			A.br_offset = 0;
			browse_open();
			return;
		}
		save_link(A.input);
		store_save(&A.st);
		app_redraw(false);
		return;
	}
	switch (h->action) {
	case A_BR_SEARCH: ask_open(INPUT_SEARCH, A.br_search); return;
	case A_BR_CLEAR_SEARCH: A.br_search[0] = '\0'; A.br_offset = 0; browse_open(); return;
	case A_BR_SAVE_LINK: ask_open(INPUT_LINK, "https://"); return;
	case A_BR_BACK:
		json_free(A.br_items);
		A.br_items  = NULL;
		A.status[0] = 0;
		app_set_screen(SCR_LIBRARY);
		app_wifi_done();
		return;
	case A_BR_TAB: A.br_tab = h->arg; A.br_offset = 0; browse_open(); return;
	case A_BR_SORT: A.br_oldest = !A.br_oldest; A.br_offset = 0; browse_open(); return;
	case A_BR_FAVS: A.br_favs = !A.br_favs; A.br_offset = 0; browse_open(); return;
	case A_BR_LABEL: A.label_for = LABEL_FOR_BROWSE; A.label_page = 0; A.ov = OV_LABEL_PICK; app_redraw(false); return;
	case A_BR_RETRY: browse_open(); return;
	case A_BR_PREV: if (A.br_offset >= per) { A.br_offset -= per; browse_open(); } return;
	case A_BR_NEXT: if (A.br_total < 0 || A.br_offset + per < A.br_total) { A.br_offset += per; browse_open(); } return;
	case A_BR_GET: {
		if (busy_syncing()) return;
		int  i = 0;
		char err[256];
		for (jval* b = A.br_items ? A.br_items->child : NULL; b; b = b->next, i++)
			if (i == h->arg) br_get(b, err, sizeof(err));
		store_save(&A.st);
		app_redraw(false);
		return;
	}
	case A_BR_GET_PAGE: {
		if (busy_syncing()) return;
		int  ok = 0, bad = 0, row = 0;
		char err[256] = "", why[256] = "";
		for (jval* b = A.br_items ? A.br_items->child : NULL; b; b = b->next) {
			if (id_on_kindle(json_str(b, "id", ""))) continue;
			if (row >= 3) { bad++; continue; } /* three in a row: the connection's gone, don't wait for each */
			if (br_get(b, err, sizeof(err))) { ok++; row = 0; }
			else {
				if (!bad++) snprintf(why, sizeof(why), "%s", err);
				row++;
			}
		}
		if (!bad) snprintf(A.status, sizeof(A.status), "%d article%s downloaded and pinned.", ok, ok == 1 ? "" : "s");
		else snprintf(A.status, sizeof(A.status), "%d downloaded and pinned, %d didn't come: %s", ok, bad, why);
		store_save(&A.st);
		app_redraw(false);
		return;
	}
	}
}

/* ------------------------------------------------------------ log */

void log_draw(void)
{
	int y = ui_header("Log", "\xE2\x80\xB9 Back", A_LOG_BACK, NULL, 0, NULL, NULL);
	char* txt = read_file("/tmp/readeck-kindle.log", NULL);
	sbuf  b;
	sb_init(&b);
	if (A.err_detail[0]) { sb_puts(&b, A.err_detail); sb_puts(&b, "\n"); }
	if (txt) {
		size_t n = strlen(txt);
		sb_puts(&b, n > 3000 ? txt + n - 3000 : txt);
		free(txt);
	}
	gfx_text_box(S(20), y + S(16), G.W - S(40), G.H - y - S(32), b.s ? b.s : "Nothing logged yet.", TX_MONO, S(12), false, false);
	sb_free(&b);
	ui_hit(0, 0, G.W, G.H, A_LOG_BACK, 0);
}
