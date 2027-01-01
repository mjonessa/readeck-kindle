/* Reader: pages, menu, reading settings, light, highlights, contents, end of article, sleep screen. */
#include "app.h"
#include "device.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------ highlights <-> text */

typedef struct {
	uint32_t b0, o0, b1, o1;
	int      kind;
	size_t   idx;
} hl_range;

static hl_range* HR;
static size_t    nHR;

static int color_kind(const char* c)
{
	if (!strcmp(c, "red")) return 1;
	if (!strcmp(c, "blue")) return 2;
	if (!strcmp(c, "green")) return 3;
	if (!strcmp(c, "none")) return 4; /* Readeck's "transparent": underline only */
	return 0;
}

static bool path_eq(const char* a, const char* b)
{
	/* "p" == "p[1]" */
	for (;;) {
		if (*a == *b) {
			if (!*a) return true;
			a++, b++;
			continue;
		}
		if (!strncmp(a, "[1]", 3) && (b[0] == '/' || !b[0])) { a += 3; continue; }
		if (!strncmp(b, "[1]", 3) && (a[0] == '/' || !a[0])) { b += 3; continue; }
		return false;
	}
}

static bool resolve(const char* sel, int off, uint32_t* bo, uint32_t* oo)
{
	bool found = false;
	for (size_t i = 0; i < A.d.n; i++) {
		block* b = &A.d.v[i];
		if (!b->raw || !b->path[0] || !path_eq(b->path, sel)) continue;
		/* an element may be split over several blocks (an image or a list in the middle of it): pick
		 * the one containing off, or failing that the end of the last one */
		if ((int) b->raw[b->len] < off) {
			*bo   = (uint32_t) i;
			*oo   = (uint32_t) b->len;
			found = true;
			continue;
		}
		for (uint32_t k = 0; k <= b->len; k++) {
			if ((int) b->raw[k] >= off) {
				*bo = (uint32_t) i;
				*oo = k;
				return true;
			}
		}
	}
	return found;
}

static void resolve_all(void)
{
	free(HR);
	HR  = calloc(A.hl.n ? A.hl.n : 1, sizeof(hl_range));
	nHR = 0;
	for (size_t i = 0; i < A.hl.n; i++) {
		rk_highlight* h = &A.hl.v[i];
		if (h->deleted) continue;
		hl_range r;
		if (!resolve(h->start_sel, h->start_off, &r.b0, &r.o0)) continue;
		if (!resolve(h->end_sel, h->end_off, &r.b1, &r.o1)) continue;
		if (pos_cmp(r.b0, r.o0, r.b1, r.o1) >= 0) continue;
		r.kind = color_kind(h->color);
		r.idx  = i;
		HR[nHR++] = r;
	}
}

static long hl_at(uint32_t b, uint32_t o)
{
	for (size_t i = 0; i < nHR; i++)
		if (pos_cmp(b, o, HR[i].b0, HR[i].o0) >= 0 && pos_cmp(b, o, HR[i].b1, HR[i].o1) < 0) return (long) i;
	return -1;
}

static int hl_cb(void* u, uint32_t b, uint32_t o)
{
	(void) u;
	long i = hl_at(b, o);
	return i < 0 ? -1 : HR[i].kind;
}

#define FIND_MAX 200
static search_hit FH[FIND_MAX]; /* where the article has A.find; nFH < 0: not looked for yet */
static int        nFH = -1;

/* ------------------------------------------------------------ layout */

static int margin_px(void)
{
	int m = A.cfg.margins == MARGIN_NARROW ? 36 : A.cfg.margins == MARGIN_WIDE ? 130 : 70;
	return m * G.dpi / 300;
}

static int footer_h(void) { return S(40); }

static ts_params page_params(void)
{
	int       m = margin_px();
	ts_params p = { 0 };
	p.x         = m;
	p.y         = S(30);
	p.w         = G.W - 2 * m;
	p.h         = G.H - p.y - footer_h() - S(8);
	p.cols      = G.rotation ? A.cfg.landscape_cols : 1;
	p.gap       = S(44);
	p.body_px   = app_body_px();
	p.spacing   = A.cfg.spacing == SPACING_TIGHT ? 1.3f : A.cfg.spacing == SPACING_LOOSE ? 1.8f : 1.5f;
	p.justify   = A.cfg.justify;
	p.images    = A.cfg.show_images;
	p.img_dir   = A.img_dir;
	return p;
}

void reader_relayout(void)
{
	if (!A.d.n) return;
	double frac = A.L.npages ? ts_page_fraction(&A.d, &A.L, A.page) : (A.item ? A.item->pos : 0);
	ts_free(&A.L);
	ts_params p = page_params();
	ts_layout_doc(&A.d, &p, &A.L);
	A.page = ts_page_for_fraction(&A.d, &A.L, frac);
	resolve_all();
}

/* After a change of settings: dark pages or other page buttons don't move a word */
void reader_refit(bool fonts)
{
	ts_params p = page_params(), was = A.L.p;
	if (fonts || !A.L.npages || p.x != was.x || p.y != was.y || p.w != was.w || p.h != was.h || p.cols != was.cols || p.gap != was.gap ||
	    p.body_px != was.body_px || p.spacing != was.spacing || p.justify != was.justify || p.images != was.images)
		reader_relayout();
}

/* Take over highlights fresh from disk. The one being edited is found again by its key. */
static void use_highlights(rk_highlights* now)
{
	char key[64] = "";
	if (A.sel_hl >= 0 && (size_t) A.sel_hl < nHR) snprintf(key, sizeof(key), "%s", A.hl.v[HR[A.sel_hl].idx].key);
	hl_free(&A.hl);
	A.hl = *now;
	resolve_all();
	A.sel_hl = -1;
	for (size_t i = 0; key[0] && i < nHR; i++)
		if (!strcmp(A.hl.v[HR[i].idx].key, key)) A.sel_hl = (long) i;
}

void reader_reload_highlights(void)
{
	if (A.screen != SCR_READER && A.screen != SCR_CONTENTS && A.screen != SCR_END) return;
	rk_highlights now;
	hl_load(&A.st, A.rid, &now);
	use_highlights(&now);
}

/* "Jane Doe · example.org · 31 March 2026": what's known of it */
static void byline(const rk_item* it, sbuf* out)
{
	static const char* M[] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };
	int                y = 0, m = 0, d = 0;
	if (strcasecmp(it->authors, it->site) && strlen(it->authors) < 250) sb_puts(out, it->authors); /* longer is no byline */
	if (it->site[0]) sb_printf(out, "%s%s", out->len ? " \xC2\xB7 " : "", it->site);
	if (sscanf(it->published, "%d-%d-%d", &y, &m, &d) == 3 && m >= 1 && m <= 12 && y > 1)
		sb_printf(out, "%s%d %s %d", out->len ? " \xC2\xB7 " : "", d, M[m - 1], y);
}

void reader_open(rk_item* it)
{
	char path[1200];
	store_article_path(&A.st, it->id, path, sizeof(path));
	char* html = read_file(path, NULL);
	if (!html) {
		snprintf(A.err, sizeof(A.err), "That article's file is missing. Sync again to download it.");
		it->downloaded = false;
		store_save(&A.st);
		A.screen = SCR_LIBRARY;
		A.ov     = OV_NONE;
		lib_build_visible();
		app_redraw(false);
		return;
	}
	app_status("Opening\xE2\x80\xA6");
	doc_free(&A.d);
	ts_free(&A.L);
	hl_free(&A.hl);
	doc_add(&A.d, B_TITLE, 0, it->title, strlen(it->title));
	sbuf by;
	sb_init(&by);
	byline(it, &by);
	if (by.len) doc_add(&A.d, B_META, 0, by.s, by.len);
	sb_free(&by);
	html_to_doc(html, &A.d);
	free(html);
	store_image_dir(&A.st, it->id, A.img_dir, sizeof(A.img_dir));
	hl_load(&A.st, it->id, &A.hl);
	A.item = it;
	store_set_open(&A.st, it->id);
	snprintf(A.rid, sizeof(A.rid), "%s", it->id);
	A.page       = 0;
	A.selecting  = false;
	A.ov         = OV_NONE;
	snprintf(A.find, sizeof(A.find), "%s", A.lib_filter == 5 ? A.lib_search : ""); /* came here from a search */
	nFH = -1;
	A.prev_screen = SCR_LIBRARY;
	A.screen     = SCR_READER;
	ts_params dummy;
	(void) dummy;
	/* first layout from the saved position */
	A.L.npages = 0;
	reader_relayout();
	A.page = it->progress >= 100 ? 0 : ts_page_for_fraction(&A.d, &A.L, it->pos);
	app_redraw(true);
}

static rk_item* cur(void)
{
	A.item = store_find(&A.st, A.rid);
	return A.item;
}

static int progress_pct(void)
{
	if (A.page + 1 >= A.L.npages) return 100;
	int p = (int) (ts_page_fraction(&A.d, &A.L, A.page + 1) * 100.0 + 0.5);
	return p >= 100 ? 99 : p;
}

void reader_save(void)
{
	rk_item* it = cur();
	if (!it || !A.L.npages) return;
	store_set_progress(&A.st, it, ts_page_fraction(&A.d, &A.L, A.page), progress_pct());
	app_save_soon();
}

/* Nothing's happening: get the pictures on the next page ready */
void reader_idle(void)
{
	if (A.ov == OV_NONE && !A.selecting) ts_preload_page(&A.d, &A.L, A.page + 1);
}

void reader_close(void)
{
	reader_save();
	doc_free(&A.d);
	ts_free(&A.L);
	hl_free(&A.hl);
	A.item = NULL;
	store_set_open(&A.st, NULL);
	app_set_screen(SCR_LIBRARY);
}

/* Reading time from the top of this page, at the library's 200 words a minute */
static int minutes_left(void)
{
	rk_item* it    = cur();
	double   words = it && it->word_count > 0 ? it->word_count : (double) A.d.total_len / 6;
	int      m     = (int) (words * (1 - ts_page_fraction(&A.d, &A.L, A.page)) / 200 + 0.5);
	return m ? m : 1;
}

/* ------------------------------------------------------------ drawing */

static void footer(void)
{
	char clk[16], bat[16], mid[96], left[32] = "";
	app_clock(clk, sizeof(clk));
	app_battery(bat, sizeof(bat));
	if (A.page + 1 < A.L.npages) snprintf(left, sizeof(left), " \xC2\xB7 %d min left", minutes_left());
	snprintf(mid, sizeof(mid), "%zu / %zu \xC2\xB7 %d%%%s", A.page + 1, A.L.npages, progress_pct(), left);
	int y = G.H - footer_h() + (footer_h() - S(14)) / 2, m = margin_px();
	gfx_text(m, y, G.W / 5, clk, 0, S(14), AL_LEFT);
	gfx_text(G.W / 5, y, G.W * 3 / 5, mid, 0, S(14), AL_CENTER);
	gfx_text(G.W * 4 / 5, y, G.W / 5 - m, bat, 0, S(14), AL_RIGHT);
}

static void draw_menu(void)
{
	rk_item* it = cur();
	int      top = S(100);
	gfx_fill(0, 0, G.W, top, 0xFF);
	char clk[16], bat[16], right[40];
	app_clock(clk, sizeof(clk));
	app_battery(bat, sizeof(bat));
	snprintf(right, sizeof(right), "%s%s%s", clk, bat[0] ? " \xC2\xB7 " : "", bat);
	char t[400];
	snprintf(t, sizeof(t), "%s%s%s", it ? it->title : "", it && it->site[0] ? " \xC2\xB7 " : "", it ? it->site : "");
	gfx_text(S(24), S(10), G.W - S(200), t, TX_ITALIC, S(14), AL_LEFT);
	gfx_text(G.W - S(170), S(10), S(146), right, 0, S(14), AL_RIGHT);
	static const char* L[6] = { "\xE2\x80\xB9 Library", "Contents", "Aa Text", "Light", "\xE2\x9C\x93 Finish", "Archive" };
	static const int   AC[6] = { A_RD_LIBRARY, A_RD_CONTENTS, A_RD_TEXT, A_RD_LIGHT, A_RD_FINISH, A_RD_ARCHIVE };
	int                bw    = G.W / 6;
	for (int i = 0; i < 6; i++) {
		if (i) gfx_fill(i * bw, S(36), 1, top - S(40), 0xBB);
		gfx_text(i * bw + S(4), S(36) + (top - S(36) - S(14)) / 2, bw - S(8), L[i], 0, S(14), AL_CENTER);
		ui_hit(i * bw, S(30), bw, top - S(30), AC[i], 0);
	}
	gfx_fill(0, top - S(2), G.W, S(2), 0x00);

	/* bottom: slider */
	int bh = S(92), y = G.H - bh;
	gfx_fill(0, y, G.W, bh, 0xFF);
	gfx_fill(0, y, G.W, S(2), 0x00);
	ui_button(S(24), y + (bh - S(48)) / 2, S(76), S(48), "Start", BTN_THIN, S(14), A_RD_START, 0);
	int sx = S(116), sw = G.W - S(116) - S(130), sy = y + bh / 2;
	gfx_fill(sx, sy - S(2), sw, S(4), 0xCC);
	int pos = A.L.npages > 1 ? (int) ((long) sw * (long) A.page / (long) (A.L.npages - 1)) : 0;
	gfx_fill(sx, sy - S(2), pos, S(4), 0x00);
	gfx_fill(sx + pos - S(10), sy - S(10), S(20), S(20), 0x00);
	ui_hit(sx - S(10), y, sw + S(20), bh, A_RD_SLIDER, sw);
	char pg[32];
	snprintf(pg, sizeof(pg), "%zu / %zu", A.page + 1, A.L.npages);
	gfx_text(G.W - S(120), sy - S(8), S(100), pg, 0, S(14), AL_RIGHT);
}

const char* const READING_LABELS[10] = { "Font", "Text size", "Line spacing", "Margins", "Alignment", "Theme", "Orientation",
	                                     "Landscape", "Page buttons", "Images" };

/* A row's choices; returns how many. sel: which one is on, -1 for the size (its value is the one in the middle) */
int reading_row(int r, const char* out[3], int* picked)
{
	static char size[16], more[96];
	snprintf(size, sizeof(size), "%d pt", A.cfg.font_size_pt);
	if (A.cfg.font == FONT_KINDLE) snprintf(more, sizeof(more), "%s \xE2\x96\xBE", A.cfg.kindle_font);
	else if (A.cfg.font == FONT_OWN) snprintf(more, sizeof(more), "My fonts \xE2\x96\xBE");
	else snprintf(more, sizeof(more), "More \xE2\x96\xBE");
	const char* opts[10][3] = {
		{ "Serif", "Sans", more },          { "A\xE2\x88\x92", size, "A+" },     { "Tight", "Normal", "Loose" },
		{ "Narrow", "Normal", "Wide" },           { "Left", "Justified", NULL },        { "Light", "Dark", NULL },
		{ "Portrait", "Landscape", "Auto" },      { "1 column", "2 columns", NULL },   { "Top = back", "Top = forward", NULL },
		{ "Show", "Hide", NULL },
	};
	const int sel[10] = { A.cfg.font == FONT_SERIF ? 0 : A.cfg.font == FONT_SANS ? 1 : 2, -1, (int) A.cfg.spacing, (int) A.cfg.margins, A.cfg.justify, A.cfg.dark,
		            (int) A.cfg.orient, A.cfg.landscape_cols == 2, A.cfg.swap_page_keys, !A.cfg.show_images };
	for (int i = 0; i < 3; i++) out[i] = opts[r][i];
	*picked = sel[r];
	return out[2] ? 3 : 2;
}

static void draw_text_sheet(void)
{
	int rows = 10, rh = S(52), h = S(64) + rows * rh + S(10), y = G.H - h;
	if (y < S(60)) { rh = (G.H - S(140)) / rows; h = S(64) + rows * rh + S(10); y = G.H - h; }
	gfx_fill(0, y, G.W, h, 0xFF);
	gfx_fill(0, y, G.W, S(2), 0x00);
	gfx_text(S(20), y + S(18), G.W / 2, "Reading settings", TX_BOLD, S(17), AL_LEFT);
	ui_button(G.W - S(100), y + S(10), S(80), S(44), "Done", BTN_THIN, S(15), A_TX_DONE, 0);
	int lw = S(130);
	for (int r = 0; r < rows; r++) {
		int ry = y + S(64) + r * rh;
		gfx_text(S(20), ry + (rh - S(6) - S(14)) / 2, lw - S(10), READING_LABELS[r], 0, S(14), AL_LEFT);
		const char* o[3];
		int sel, n = reading_row(r, o, &sel), x = S(20) + lw, w = G.W - x - S(20), bw = w / n;
		for (int i = 0; i < n; i++) {
			btn_style st = i == sel ? BTN_SELECTED : BTN_THIN;
			if (r == 1 && i == 1) st = BTN_PLAIN;
			ui_button(x + i * bw, ry, bw - S(2), rh - S(6), o[i], st, S(14), A_TX_ROW, r * 10 + i);
		}
	}
}

/* Font list: DejaVu, the Kindle's own families (loaded from the device, never shipped), My fonts */
void font_sheet_draw(void)
{
	const char* kf[16];
	int         nk  = app_kindle_fonts(kf, 16);
	bool        own = app_has_own_font();
	int         n   = 2 + nk + (own ? 1 : 0);
	int         rh = S(60), rows = (n + 1) / 2, h = S(64) + rows * rh + S(70), y = G.H - h;
	gfx_fill(0, y, G.W, h, 0xFF);
	gfx_fill(0, y, G.W, S(2), 0x00);
	gfx_text(S(20), y + S(18), G.W / 2, "Font", TX_BOLD, S(17), AL_LEFT);
	ui_button(G.W - S(120), y + S(10), S(100), S(44), "\xE2\x80\xB9 Back", BTN_THIN, S(15), A_FONT_BACK, 0);
	int bw = (G.W - S(40)) / 2;
	for (int i = 0; i < n; i++) {
		const char* name;
		int         arg;
		bool        on;
		if (i == 0) { name = "DejaVu Serif"; arg = 0; on = A.cfg.font == FONT_SERIF; }
		else if (i == 1) { name = "DejaVu Sans"; arg = 1; on = A.cfg.font == FONT_SANS; }
		else if (i < 2 + nk) { name = kf[i - 2]; arg = 10 + (i - 2); on = A.cfg.font == FONT_KINDLE && !strcmp(A.cfg.kindle_font, name); }
		else { name = "My fonts"; arg = 2; on = A.cfg.font == FONT_OWN; }
		int bx = S(20) + (i % 2) * bw, by = y + S(64) + (i / 2) * rh;
		ui_button(bx, by, bw - S(6), rh - S(8), name, on ? BTN_SELECTED : BTN_THIN, S(15), A_FONT_PICK, arg);
	}
	gfx_text(S(20), y + h - S(50), G.W - S(40),
	         nk ? "For article text. The Kindle's fonts are used from the device, not copied."
	            : "For article text. Add .ttf/.otf files to fonts/own/ for My fonts.",
	         TX_ITALIC, S(13), AL_LEFT);
}

static void draw_cells(int x, int y, int w, int h, int level, int act)
{
	gfx_frame(x, y, w, h, S(2), 0x00);
	int cw = (w - S(4)) / 24;
	for (int i = 0; i < 24; i++) {
		if (i < level) gfx_fill(x + S(2) + i * cw + 1, y + S(4), cw - 2, h - S(8), 0x00);
		ui_hit(x + S(2) + i * cw, y - S(10), cw, h + S(20), act, 100 + i + 1);
	}
}

static void draw_light_sheet(void)
{
	int warm = dev_warmth_get();
	int h = warm >= 0 ? S(330) : S(240), y = G.H - h;
	gfx_fill(0, y, G.W, h, 0xFF);
	gfx_fill(0, y, G.W, S(2), 0x00);
	gfx_text(S(20), y + S(18), G.W / 2, "Light", TX_BOLD, S(17), AL_LEFT);
	ui_button(G.W - S(100), y + S(10), S(80), S(44), "Done", BTN_THIN, S(15), A_LT_DONE, 0);
	int yy = y + S(70);
	const char* names[2] = { "Brightness", "Warmth" };
	int         vals[2]  = { dev_light_get(), warm };
	int         acts[2]  = { A_LT_BRIGHT, A_LT_WARM };
	for (int k = 0; k < (warm >= 0 ? 2 : 1); k++) {
		char v[32];
		if (vals[k] < 0) snprintf(v, sizeof(v), "not available");
		else if (vals[k] == 0) snprintf(v, sizeof(v), k ? "cool" : "off");
		else snprintf(v, sizeof(v), "%d / 24", vals[k]);
		gfx_text(S(20), yy, G.W / 2, names[k], 0, S(14), AL_LEFT);
		gfx_text(G.W / 2, yy, G.W / 2 - S(20), v, 0, S(14), AL_RIGHT);
		yy += S(24);
		ui_button(S(20), yy, S(52), S(48), "\xE2\x88\x92", BTN_OUTLINE, S(20), acts[k], -1);
		draw_cells(S(84), yy + S(12), G.W - S(168), S(24), vals[k] < 0 ? 0 : vals[k], acts[k]);
		ui_button(G.W - S(72), yy, S(52), S(48), "+", BTN_OUTLINE, S(20), acts[k], 1);
		yy += S(64);
	}
	const char* pre[3] = { "Off", "Daytime", "Bedtime" };
	int         bw     = (G.W - S(40) - S(12)) / 3;
	for (int i = 0; i < 3; i++) ui_button(S(20) + i * (bw + S(6)), yy, bw, S(48), pre[i], BTN_THIN, S(15), A_LT_PRESET, i);
	yy += S(58);
	if (warm < 0) gfx_text(S(20), yy, G.W - S(40), "Warmth shows only on an Oasis with an amber light.", TX_ITALIC, S(13), AL_LEFT);
}

static void draw_select_bar(void)
{
	int h = S(150), y;
	/* place the bar away from the selection */
	int sel_y = G.H / 2;
	for (size_t i = A.L.page_start[A.page]; i < A.L.nboxes && i < (A.page + 1 < A.L.npages ? A.L.page_start[A.page + 1] : A.L.nboxes); i++)
		if (A.L.boxes[i].kind == BX_TEXT && A.L.boxes[i].block == A.sel_b1 && A.L.boxes[i].off <= A.sel_o1) sel_y = A.L.boxes[i].y + A.L.boxes[i].h;
	/* bottom of the screen, unless the selection ends in the lower half */
	y = sel_y > G.H / 2 ? S(40) : G.H - footer_h() - h - S(20);
	int x = S(30), w = G.W - S(60);
	gfx_fill(x + S(5), y + S(5), w, h, 0x00);
	gfx_fill(x, y, w, h, 0xFF);
	gfx_frame(x, y, w, h, S(2), 0x00);
	gfx_text(x + S(14), y + S(24), S(64), "Colour", 0, S(14), AL_LEFT);
	const char* cols[5] = { "yellow", "red", "blue", "green", "none" };
	const char* names[5] = { "Yellow", "Red", "Blue", "Green", "Line" };
	int cw = (w - S(88) - S(14) - S(24)) / 5;
	for (int i = 0; i < 5; i++) {
		int bx = x + S(88) + i * (cw + S(6)), by = y + S(10);
		bool on = !strcmp(A.sel_color, cols[i]);
		gfx_frame(bx, by, cw, S(44), on ? S(3) : 1, 0x00);
		if (i < 4) {
			gfx_hatch(bx + S(8), by + S(14), S(16), S(16), i);
			gfx_frame(bx + S(8), by + S(14), S(16), S(16), 1, 0x00);
		} else {
			gfx_fill(bx + S(8), by + S(28), S(16), S(2), 0x00);
		}
		gfx_text(bx + S(30), by + S(15), cw - S(34), names[i], 0, S(13), AL_LEFT);
		ui_hit(bx, by, cw, S(44), A_SEL_COLOR, i);
	}
	int bw = (w - S(28) - S(18)) / 4, by = y + S(70);
	ui_button(x + S(14) + 3 * (bw + S(6)), by, bw, S(50), "Look up", BTN_THIN, S(15), A_SEL_DICT, 0);
	if (A.sel_hl >= 0) {
		ui_button(x + S(14), by, bw, S(50), "Save", BTN_PRIMARY, S(15), A_SEL_SAVE, 0);
		ui_button(x + S(14) + bw + S(6), by, bw, S(50), "Note\xE2\x80\xA6", BTN_THIN, S(15), A_SEL_NOTE, 0);
		ui_button(x + S(14) + 2 * (bw + S(6)), by, bw, S(50), "Remove", BTN_THIN, S(15), A_SEL_REMOVE, 0);
	} else {
		ui_button(x + S(14), by, bw, S(50), "Highlight", BTN_PRIMARY, S(15), A_SEL_SAVE, 0);
		ui_button(x + S(14) + bw + S(6), by, bw, S(50), "Add note\xE2\x80\xA6", BTN_THIN, S(15), A_SEL_NOTE, 0);
		ui_button(x + S(14) + 2 * (bw + S(6)), by, bw, S(50), "Cancel", BTN_THIN, S(15), A_SEL_CANCEL, 0);
	}
}

static doc       DD; /* what the dictionaries say, laid out like an article */
static ts_layout DL;
static size_t    dict_page;

static void dict_close(void)
{
	doc_free(&DD);
	ts_free(&DL);
}

static int dict_h(void) { return G.H * 11 / 20; }

static bool dict_open(const char* word)
{
	char own[1100], msg[160];
	snprintf(own, sizeof(own), "%s/dict", A.st.dir);
	const char* dirs[3] = { own, A.cfg.dict_dir, "/mnt/us/koreader/data/dict" };
	int         found   = 0;
	app_status("Looking it up\xE2\x80\xA6");
	char* html = strlen(word) < 80 ? dict_define(dirs, 3, word, &found) : dict_define(dirs, 3, "", &found);
	if (!html) {
		if (!found) snprintf(msg, sizeof(msg), "No dictionary here yet. Put StarDict files in readeck/data/dict.");
		else snprintf(msg, sizeof(msg), strlen(word) < 80 ? "Not in the dictionary: %s" : "That's too much to look up. Hold one word.", word);
		A.ov = OV_NONE;
		app_redraw(false);
		app_status(msg);
		return false;
	}
	dict_close();
	html_to_doc(html, &DD);
	free(html);
	ts_params p = { 0 };
	p.x         = S(24);
	p.y         = G.H - dict_h() + S(60);
	p.w         = G.W - S(48);
	p.h         = dict_h() - S(64);
	p.cols      = 1;
	p.body_px   = app_body_px() * 9 / 10;
	p.spacing   = 1.35f;
	ts_layout_doc(&DD, &p, &DL);
	dict_page = 0;
	A.ov      = OV_DICT;
	app_redraw(false);
	return true;
}

static void draw_dict(void)
{
	int  h = dict_h(), y = G.H - h;
	char pg[32];
	gfx_fill(0, y, G.W, h, 0xFF);
	gfx_fill(0, y, G.W, S(2), 0x00);
	ui_hit(0, y, G.W / 3, h, A_DICT_PREV, 0);
	ui_hit(G.W / 3, y, G.W - G.W / 3, h, A_DICT_NEXT, 0);
	snprintf(pg, sizeof(pg), "%zu / %zu", dict_page + 1, DL.npages);
	if (DL.npages > 1) gfx_text(S(24), y + S(22), S(200), pg, 0, S(14), AL_LEFT);
	ui_button(G.W - S(110), y + S(8), S(90), S(44), "Close", BTN_THIN, S(15), A_DICT_CLOSE, 0);
	ts_draw_page(&DD, &DL, dict_page, NULL, NULL, 0, 0, 0, 0);
}

static void dict_turn(int dir)
{
	if (dir > 0 ? dict_page + 1 >= DL.npages : !dict_page) return;
	dict_page += (size_t) dir;
	app_redraw(false);
}

/* The article a link goes to, if it's on the Kindle. "#part" at the end doesn't make it another. */
static rk_item* linked_item(const char* url)
{
	size_t n = strcspn(url, "#");
	while (n && url[n - 1] == '/') n--;
	for (size_t i = 0; i < A.st.count; i++) {
		const char* u = A.st.items[i].url;
		size_t      m = strcspn(u, "#");
		while (m && u[m - 1] == '/') m--;
		if (m == n && !strncmp(u, url, n)) return &A.st.items[i];
	}
	return NULL;
}

static void draw_link_bar(void)
{
	const char* url = A.d.links[A.link - 1];
	rk_item*    it  = linked_item(url);
	bool        here = it && it->downloaded;
	int         h = S(160), y = G.H - footer_h() - h - S(20), x = S(30), w = G.W - S(60);
	gfx_fill(x + S(5), y + S(5), w, h, 0x00);
	gfx_fill(x, y, w, h, 0xFF);
	gfx_frame(x, y, w, h, S(2), 0x00);
	gfx_text(x + S(14), y + S(12), w - S(28), here ? it->title : it ? "Already in Readeck" : "Link", TX_BOLD, S(16), AL_LEFT);
	gfx_text_box(x + S(14), y + S(38), w - S(28), ui_line_h(S(14)) * 2, url, 0, S(14), false, false);
	int bw = (w - S(28) - S(6)) / 2, by = y + h - S(62);
	if (here) ui_button(x + S(14), by, bw, S(50), "Open it", BTN_PRIMARY, S(15), A_LINK_OPEN, 0);
	else if (!it) ui_button(x + S(14), by, bw, S(50), "Save to Readeck", BTN_PRIMARY, S(15), A_LINK_SAVE, 0);
	ui_button(x + S(14) + bw + S(6), by, bw, S(50), "Cancel", BTN_THIN, S(15), A_LINK_CANCEL, 0);
}

static int note_top(void) { return G.H - S(250) - S(150); }

static void draw_note_keyboard(void)
{
	int kbh = S(250), y = note_top();
	gfx_fill(0, y, G.W, S(150), 0xFF);
	gfx_fill(0, y, G.W, S(2), 0x00);
	gfx_text(S(20), y + S(12), G.W / 2, "Note", TX_BOLD, S(16), AL_LEFT);
	ui_button(G.W - S(100), y + S(6), S(80), S(42), "Done", BTN_PRIMARY, S(14), A_SEL_SAVE, 1);
	gfx_frame(S(20), y + S(54), G.W - S(40), S(84), S(2), 0x00);
	/* the end of a long note, where the typing happens */
	size_t from = strlen(A.note) > 180 ? strlen(A.note) - 180 : 0;
	while ((A.note[from] & 0xC0) == 0x80) from++;
	char t[640];
	snprintf(t, sizeof(t), "%s%s|", from ? "\xE2\x80\xA6" : "", A.note + from);
	gfx_text_box(S(32), y + S(62), G.W - S(64), S(72), t, 0, S(16), false, false);
	keyboard_draw(G.H - kbh, kbh);
}

void reader_draw(void)
{
	bool sel = A.selecting || A.ov == OV_SELECT || A.ov == OV_DICT;
	ts_draw_page(&A.d, &A.L, A.page, hl_cb, NULL, sel ? A.sel_b0 : 0, sel ? A.sel_o0 : 0, sel ? A.sel_b1 : 0, sel ? A.sel_o1 : 0);
	footer();
	if (A.L.npages && A.page + 1 == A.L.npages && A.ov == OV_NONE) {
		gfx_text(0, G.H - footer_h() - S(30), G.W, "\xE2\x80\x94 end \xE2\x80\x94  page forward to finish", TX_ITALIC, S(13), AL_CENTER);
	}
	switch (A.ov) {
	case OV_MENU: draw_menu(); break;
	case OV_TEXT: draw_text_sheet(); break;
	case OV_FONT: font_sheet_draw(); break;
	case OV_LIGHT: draw_light_sheet(); break;
	case OV_SELECT: draw_select_bar(); break;
	case OV_LINK: draw_link_bar(); break;
	case OV_DICT: draw_dict(); break;
	case OV_KEYBOARD: draw_note_keyboard(); break;
	default: break;
	}
}

/* ------------------------------------------------------------ page turns + finishing */

static void turn(int dir)
{
	if (dir > 0) {
		if (A.page + 1 < A.L.npages) {
			A.page++;
			reader_save();
			app_redraw(false);
		} else {
			reader_save();
			if (A.cfg.show_end_screen) { A.screen = SCR_END; A.ov = OV_NONE; app_redraw(true); }
			else finish_article(A.cfg.finish, false);
		}
	} else if (A.page > 0) {
		A.page--;
		reader_save();
		app_redraw(false);
	}
}

void finish_article(finish_action how, bool go_next)
{
	rk_item* it = cur();
	if (it) {
		if (how == FINISH_NONE) { /* not finished with it: this page is the place to come back to */
			int pct = progress_pct();
			store_set_progress(&A.st, it, ts_page_fraction(&A.d, &A.L, A.page), pct < 100 ? pct : 99);
		} else {
			store_set_progress(&A.st, it, 0, 100);
			if (how == FINISH_ARCHIVE) store_mark_archive(&A.st, it);
			else it->pinned = true; /* or the Unread rule takes it off at the next sync */
		}
		app_save_soon();
	}
	rk_item* n = go_next ? lib_next_unread(A.rid) : NULL;
	char     nid[64] = "";
	if (n) snprintf(nid, sizeof(nid), "%s", n->id);
	doc_free(&A.d);
	ts_free(&A.L);
	hl_free(&A.hl);
	store_set_open(&A.st, NULL);
	if (nid[0] && (n = store_find(&A.st, nid))) { reader_open(n); return; }
	A.item = NULL;
	app_set_screen(SCR_LIBRARY);
}

/* ------------------------------------------------------------ selection */

static void sel_set(uint32_t b0, uint32_t o0, uint32_t b1, uint32_t o1)
{
	if (pos_cmp(b0, o0, b1, o1) > 0) {
		uint32_t tb = b0, to = o0;
		b0 = b1; o0 = o1; b1 = tb; o1 = to;
	}
	A.sel_b0 = b0; A.sel_o0 = o0; A.sel_b1 = b1; A.sel_o1 = o1;
}

static void sel_text(sbuf* out)
{
	for (uint32_t b = A.sel_b0; b <= A.sel_b1 && b < A.d.n; b++) {
		block*   bl = &A.d.v[b];
		uint32_t a  = b == A.sel_b0 ? A.sel_o0 : 0, z = b == A.sel_b1 ? A.sel_o1 : (uint32_t) bl->len;
		if (z > a) {
			if (out->len) sb_putc(out, ' ');
			sb_putn(out, bl->text + a, z - a);
		}
	}
}

/* Save one highlight. A background sync may have sent or fetched others since we loaded them, so
 * the change goes into the file on disk and we take the result. */
static void put_highlight(const rk_highlight* h)
{
	rk_highlights now;
	if (hl_put(&A.st, A.rid, h, &now)) fprintf(stderr, "readeck: couldn't save a highlight\n");
	use_highlights(&now);
}

static void save_selection(bool with_note)
{
	if (A.sel_hl >= 0 && (size_t) A.sel_hl < nHR) {
		rk_highlight* h = &A.hl.v[HR[A.sel_hl].idx];
		snprintf(h->color, sizeof(h->color), "%s", A.sel_color);
		if (with_note) { free(h->note); h->note = A.note[0] ? strdup(A.note) : NULL; }
		put_highlight(h);
	} else {
		block* a = &A.d.v[A.sel_b0];
		block* z = &A.d.v[A.sel_b1];
		if (!a->path[0] || !z->path[0] || !a->raw || !z->raw) return;
		rk_highlight* h = hl_new(&A.hl);
		snprintf(h->start_sel, sizeof(h->start_sel), "%s", a->path);
		snprintf(h->end_sel, sizeof(h->end_sel), "%s", z->path);
		h->start_off = (int) a->raw[A.sel_o0];
		h->end_off   = (int) z->raw[A.sel_o1];
		snprintf(h->color, sizeof(h->color), "%s", A.sel_color);
		sbuf t;
		sb_init(&t);
		sel_text(&t);
		h->text  = t.s ? t.s : strdup("");
		h->note  = with_note && A.note[0] ? strdup(A.note) : NULL;
		put_highlight(h);
	}
}

static bool word_at(int x, int y, bool start)
{
	long bi = ts_hit(&A.L, A.page, x, y);
	if (bi < 0) return false;
	uint32_t b, s, e;
	ts_word_range(&A.d, &A.L, bi, &b, &s, &e);
	if (start) {
		A.anchor_b = b;
		A.anchor_o = s;
		A.anchor_e = e;
		sel_set(b, s, b, e);
	} else if (pos_cmp(b, s, A.anchor_b, A.anchor_o) < 0) { /* backwards: up to the end of the first word */
		sel_set(b, s, A.anchor_b, A.anchor_e);
	} else {
		sel_set(A.anchor_b, A.anchor_o, b, e);
	}
	return true;
}

/* ------------------------------------------------------------ events */

void reader_event(const in_event* ev)
{
	if (A.ov == OV_DICT && (ev->kind == IN_KEY_FWD || ev->kind == IN_KEY_BACK || ev->kind == IN_SWIPE)) {
		dict_turn(ev->kind == IN_KEY_FWD || (ev->kind == IN_SWIPE && ev->dx < 0) ? 1 : -1);
		return;
	}
	switch (ev->kind) {
	case IN_KEY_FWD: if (A.ov == OV_KEYBOARD) break; /* a brush of the page button mustn't lose the note */
		if (A.ov == OV_NONE) turn(1); else { A.ov = OV_NONE; app_redraw(false); } break;
	case IN_KEY_BACK: if (A.ov == OV_KEYBOARD) break;
		if (A.ov == OV_NONE) turn(-1); else { A.ov = OV_NONE; app_redraw(false); } break;
	case IN_SWIPE:
		if (A.ov != OV_NONE) break;
		if (abs(ev->dx) > abs(ev->dy)) turn(ev->dx < 0 ? 1 : -1);
		else if (ev->dy > 0 && ev->y < G.H / 5) { A.ov = OV_MENU; app_redraw(false); }
		break;
	case IN_HOLD:
		if (A.ov != OV_NONE) break;
		A.selecting = true;
		A.sel_hl    = -1;
		A.note[0]   = '\0';
		snprintf(A.sel_color, sizeof(A.sel_color), "yellow");
		if (!word_at(ev->x, ev->y, true)) { A.selecting = false; break; }
		ui_reset_hits();
		gfx_clear();
		reader_draw();
		gfx_refresh(RF_FAST);
		break;
	case IN_DRAG: {
		if (!A.selecting) break;
		uint32_t b0 = A.sel_b0, o0 = A.sel_o0, b1 = A.sel_b1, o1 = A.sel_o1;
		word_at(ev->x, ev->y, false);
		if (b0 == A.sel_b0 && o0 == A.sel_o0 && b1 == A.sel_b1 && o1 == A.sel_o1) break; /* still the same word */
		ui_reset_hits();
		gfx_clear();
		reader_draw();
		gfx_refresh(RF_FAST);
		break;
	}
	case IN_HOLD_END:
		if (!A.selecting) break;
		A.selecting = false;
		if (cur() && A.item->picture[0]) {
			app_status("Readeck keeps no text for a picture, so there's nothing to highlight.");
			break;
		}
		if (!A.d.v[A.sel_b0].path[0] && A.d.v[A.sel_b0].type != B_IMG) {
			app_status("The title and site line can't be highlighted.");
			break;
		}
		if (!A.d.v[A.sel_b0].raw || !A.d.v[A.sel_b1].raw || !A.d.v[A.sel_b1].path[0]) {
			app_status("The text that stands in for an image can't be highlighted.");
			break;
		}
		A.ov = OV_SELECT;
		app_redraw(false);
		break;
	default: break;
	}
}

void reading_set(int r, int i)
{
	switch (r) {
	case 0:
		if (i == 2) { A.ov = OV_FONT; return; } /* the list of fonts */
		A.cfg.font = (font_family) i;
		break;
	case 1:
		if (i == 0 && A.cfg.font_size_pt > 7) A.cfg.font_size_pt--;
		if (i == 2 && A.cfg.font_size_pt < 24) A.cfg.font_size_pt++;
		break;
	case 2: A.cfg.spacing = (line_spacing) i; break;
	case 3: A.cfg.margins = (margin_size) i; break;
	case 4: A.cfg.justify = i == 1; break;
	case 5: A.cfg.dark = i == 1; break;
	case 6: A.cfg.orient = i == 2 ? ORIENT_AUTO : i ? ORIENT_LANDSCAPE : ORIENT_PORTRAIT; break;
	case 7: A.cfg.landscape_cols = i ? 2 : 1; break;
	case 8: A.cfg.swap_page_keys = i == 1; break;
	case 9: A.cfg.show_images = i == 0; break;
	}
	app_save_settings();
	if (r != 5 && r != 8 && A.screen == SCR_READER) app_status("Laying out pages\xE2\x80\xA6");
	app_apply_reading_settings();
}

bool font_pick(const hit* h)
{
	if (!h || h->action != A_FONT_PICK) return false;
	if (h->arg >= 10) {
		const char* kf[16];
		int         nk = app_kindle_fonts(kf, 16);
		if (h->arg - 10 < nk) {
			A.cfg.font = FONT_KINDLE;
			snprintf(A.cfg.kindle_font, sizeof(A.cfg.kindle_font), "%s", kf[h->arg - 10]);
		}
	} else A.cfg.font = (font_family) h->arg;
	app_save_settings();
	if (A.screen == SCR_READER) app_status("Laying out pages\xE2\x80\xA6");
	app_fonts_changed(); /* "My fonts" may have other files by now */
	app_apply_reading_settings();
	return true;
}

void reader_action(const hit* h, const in_event* ev)
{
	/* overlays first */
	if (A.ov == OV_MENU) {
		if (!h) { A.ov = OV_NONE; app_redraw(false); return; }
		switch (h->action) {
		case A_RD_LIBRARY: reader_close(); return;
		case A_RD_CONTENTS: A.contents_tab = A.find[0] ? 2 : 0; A.contents_page = 0; A.ov = OV_NONE; A.screen = SCR_CONTENTS; app_redraw(true); return;
		case A_RD_TEXT: A.ov = OV_TEXT; app_redraw(false); return;
		case A_RD_LIGHT: A.ov = OV_LIGHT; app_redraw(false); return;
		case A_RD_FINISH: reader_save(); A.ov = OV_NONE; A.screen = SCR_END; app_redraw(true); return;
		case A_RD_ARCHIVE: finish_article(FINISH_ARCHIVE, false); return;
		case A_RD_START: A.page = 0; A.ov = OV_NONE; reader_save(); app_redraw(false); return;
		case A_RD_SLIDER: {
			int sx = S(116), sw = h->arg;
			int rel = ev->x - sx;
			if (rel < 0) rel = 0;
			if (rel > sw) rel = sw;
			A.page = A.L.npages > 1 ? (size_t) ((long) rel * (long) (A.L.npages - 1) / sw) : 0;
			reader_save();
			app_redraw(false);
			return;
		}
		}
		A.ov = OV_NONE;
		app_redraw(false);
		return;
	}
	if (A.ov == OV_FONT) {
		if (font_pick(h)) { A.ov = OV_TEXT; app_redraw(true); return; }
		A.ov = h && h->action == A_FONT_BACK ? OV_TEXT : OV_NONE;
		app_redraw(true);
		return;
	}
	if (A.ov == OV_TEXT) {
		if (h && h->action == A_TX_ROW) { reading_set(h->arg / 10, h->arg % 10); app_redraw(true); return; }
		if (!h || h->action == A_TX_DONE) { A.ov = OV_NONE; app_redraw(true); }
		return;
	}
	if (A.ov == OV_LIGHT) {
		if (h && (h->action == A_LT_BRIGHT || h->action == A_LT_WARM)) {
			bool br = h->action == A_LT_BRIGHT;
			int  v  = br ? dev_light_get() : dev_warmth_get();
			v       = h->arg > 100 ? h->arg - 100 : v + h->arg;
			if (br) dev_light_set(v); else dev_warmth_set(v);
			app_redraw(false);
			return;
		}
		if (h && h->action == A_LT_PRESET) {
			if (h->arg == 0) dev_light_set(0);
			else if (h->arg == 1) { dev_light_set(10); dev_warmth_set(0); }
			else { dev_light_set(4); dev_warmth_set(18); }
			app_redraw(false);
			return;
		}
		if (!h || h->action == A_LT_DONE) { A.ov = OV_NONE; app_redraw(false); }
		return;
	}
	if (A.ov == OV_SELECT) {
		if (!h) { A.ov = OV_NONE; app_redraw(false); return; }
		static const char* cols[5] = { "yellow", "red", "blue", "green", "none" };
		switch (h->action) {
		case A_SEL_COLOR: snprintf(A.sel_color, sizeof(A.sel_color), "%s", cols[h->arg >= 0 && h->arg < 5 ? h->arg : 0]); app_redraw(false); return;
		case A_SEL_SAVE: save_selection(false); break;
		case A_SEL_NOTE:
			if (A.sel_hl >= 0 && (size_t) A.sel_hl < nHR) {
				rk_highlight* x = &A.hl.v[HR[A.sel_hl].idx];
				if (x->note && strlen(x->note) >= sizeof(A.note)) { /* saving would cut it short */
					app_status("This note is too long to edit here. Change it in Readeck.");
					return;
				}
				snprintf(A.note, sizeof(A.note), "%s", x->note ? x->note : "");
			}
			A.ov = OV_KEYBOARD;
			app_redraw(false);
			return;
		case A_SEL_REMOVE:
			if (A.sel_hl >= 0 && (size_t) A.sel_hl < nHR) {
				rk_highlight* x = &A.hl.v[HR[A.sel_hl].idx];
				x->deleted      = true;
				put_highlight(x);
			}
			break;
		case A_SEL_DICT: {
			sbuf t;
			sb_init(&t);
			sel_text(&t);
			bool ok = dict_open(t.s ? t.s : "");
			sb_free(&t);
			if (!ok) A.sel_b0 = A.sel_b1 = A.sel_o0 = A.sel_o1 = 0;
			return;
		}
		case A_SEL_CANCEL: break;
		}
		A.ov     = OV_NONE;
		A.sel_b0 = A.sel_b1 = A.sel_o0 = A.sel_o1 = 0;
		app_redraw(false);
		return;
	}
	if (A.ov == OV_DICT) {
		if (h && (h->action == A_DICT_PREV || h->action == A_DICT_NEXT)) { dict_turn(h->action == A_DICT_NEXT ? 1 : -1); return; }
		dict_close();
		A.ov     = OV_NONE;
		A.sel_b0 = A.sel_b1 = A.sel_o0 = A.sel_o1 = 0;
		app_redraw(false);
		return;
	}
	if (A.ov == OV_LINK) {
		const char* url = A.d.links[A.link - 1];
		rk_item*    it  = linked_item(url);
		A.ov            = OV_NONE;
		if (h && h->action == A_LINK_OPEN && it) { reader_save(); reader_open(it); return; }
		app_redraw(false);
		if (h && h->action == A_LINK_SAVE) {
			int rc = links_add(&A.st, url);
			app_status(rc < 0 ? "Couldn't save the link: is the Kindle full?"
			           : rc   ? "Saved. It goes to Readeck with the next sync."
			                  : "That one is waiting for the next sync already.");
		}
		return;
	}
	if (A.ov == OV_KEYBOARD) {
		if (h && h->action == A_SV_KEY) {
			keyboard_type(A.note, sizeof(A.note), h->arg);
			ui_reset_hits();
			draw_note_keyboard();
			gfx_refresh_rect(0, note_top(), G.W, G.H - note_top(), RF_FAST);
			return;
		}
		if (h && h->action == A_SEL_SAVE) {
			save_selection(true);
			A.ov     = OV_NONE;
			A.sel_b0 = A.sel_b1 = A.sel_o0 = A.sel_o1 = 0;
			app_redraw(false);
		}
		return;
	}

	/* plain page taps */
	if (ev->y < G.H / 8) { A.ov = OV_MENU; app_redraw(false); return; }
	long bi = ts_hit(&A.L, A.page, ev->x, ev->y);
	if (bi >= 0) {
		long hi = hl_at(A.L.boxes[bi].block, A.L.boxes[bi].off);
		if (hi >= 0) {
			A.sel_hl = hi;
			A.sel_b0 = HR[hi].b0; A.sel_o0 = HR[hi].o0; A.sel_b1 = HR[hi].b1; A.sel_o1 = HR[hi].o1;
			snprintf(A.sel_color, sizeof(A.sel_color), "%s", A.hl.v[HR[hi].idx].color);
			A.ov = OV_SELECT;
			app_redraw(false);
			return;
		}
		const box* bx   = &A.L.boxes[bi]; /* the nearest word: for a link, the tap has to be on it, or it turns the page */
		bool       on   = ev->x >= bx->x - S(4) && ev->x <= bx->x + bx->w + S(4) && ev->y >= bx->y - S(4) && ev->y <= bx->y + bx->h + S(4);
		uint32_t   link = on ? block_link_at(&A.d.v[bx->block], bx->off) : 0;
		if (link && linked_item(A.d.links[link - 1]) != cur()) { /* a link to a place in this very article isn't one to save */
			A.link = link;
			A.ov   = OV_LINK;
			app_redraw(false);
			return;
		}
	}
	turn(ev->x < G.W / 3 ? -1 : 1);
}

/* ------------------------------------------------------------ contents */

void contents_draw(void)
{
	char back[32];
	snprintf(back, sizeof(back), "\xE2\x80\xB9 Page %zu", A.page + 1);
	int y = ui_header(NULL, back, A_CT_BACK, NULL, 0, NULL, NULL);
	char hlt[32];
	int  nh = 0;
	for (size_t i = 0; i < A.hl.n; i++) nh += !A.hl.v[i].deleted;
	int lost = nh - (int) nHR; /* the article's text has changed, and these no longer have a place in it */
	snprintf(hlt, sizeof(hlt), "Highlights %zu", nHR);
	char fnd[32] = "Find";
	if (A.find[0] && nFH < 0) {
		search_query q;
		nFH = search_parse(A.find, &q) ? (int) search_doc(&A.d, &q, FH, FIND_MAX) : 0;
	}
	if (A.find[0]) snprintf(fnd, sizeof(fnd), "Found %d%s", nFH, nFH == FIND_MAX ? "+" : "");
	const char* tabs[3] = { "Contents", hlt, fnd };
	ui_segmented(S(150), S(8), G.W - S(160), S(48), tabs, 3, A.contents_tab, S(15), A_CT_TAB);
	rk_item* it = cur();
	char     sub[400];
	snprintf(sub, sizeof(sub), "%s \xC2\xB7 %zu pages", it ? it->title : "", A.L.npages);
	gfx_text(S(24), y + S(14), G.W - S(48), sub, TX_ITALIC, S(15), AL_LEFT);
	y += S(44);
	if (A.contents_tab == 1 && A.st.server_notes && it) {
		char* l = malloc(strlen(it->note) + 40);
		if (!l) abort();
		sprintf(l, it->note[0] ? "Note: %s" : "Add a note on the whole article\xE2\x80\xA6", it->note);
		ui_button(S(24), y, G.W - S(48), S(46), l, BTN_THIN, S(15), A_CT_NOTE, 0);
		free(l);
		y += S(54);
	}
	if (A.contents_tab == 2) {
		char l[260];
		snprintf(l, sizeof(l), A.find[0] ? "Find: %s" : "Find in this article\xE2\x80\xA6", A.find);
		ui_button(S(24), y, G.W - S(48), S(46), l, BTN_THIN, S(15), A_CT_FIND, 0);
		y += S(54);
	}
	int rh = A.contents_tab ? S(96) : S(56), rows = (G.H - y - S(110)) / rh;
	if (rows < 1) rows = 1;
	int    n = 0;
	size_t entries = A.contents_tab == 1 ? nHR : A.contents_tab == 2 && A.find[0] ? (size_t) nFH : 0;
	for (size_t i = 0; !A.contents_tab && i < A.d.n; i++)
		entries += A.d.v[i].type == B_H1 || A.d.v[i].type == B_H2 || A.d.v[i].type == B_H3;
	size_t pages = entries ? (entries + (size_t) rows - 1) / (size_t) rows : 1;
	if (A.contents_page >= pages) A.contents_page = pages - 1;
	size_t skip = A.contents_page * (size_t) rows;
	if (A.contents_tab == 0) {
		size_t curp = A.page;
		for (size_t i = 0; i < A.d.n; i++) {
			block* b = &A.d.v[i];
			if (b->type != B_H1 && b->type != B_H2 && b->type != B_H3) continue;
			if (skip) { skip--; continue; }
			if (n >= rows) break;
			int    ry = y + n * rh;
			size_t pg = ts_page_for_pos(&A.L, (uint32_t) i, 0);
			bool   here = pg <= curp && (i + 1 >= A.d.n || 1);
			(void) here;
			int ind = b->type == B_H3 ? S(22) : 0;
			char p[16];
			snprintf(p, sizeof(p), "%zu", pg + 1);
			gfx_text(S(24) + ind, ry + (rh - S(17)) / 2, G.W - S(120) - ind, b->text, b->type == B_H1 ? TX_BOLD : 0, S(17), AL_LEFT);
			gfx_text(G.W - S(90), ry + (rh - S(15)) / 2, S(66), p, 0, S(15), AL_RIGHT);
			ui_hline(S(24), ry + rh - 1, G.W - S(48), 1, 0xDD);
			ui_hit(0, ry, G.W, rh, A_CT_GOTO, (int) pg);
			n++;
		}
		if (!n && !A.contents_page) gfx_text(S(24), y + S(20), G.W - S(48), "This article has no headings.", TX_ITALIC, S(15), AL_LEFT);
	} else if (A.contents_tab == 2) {
		for (size_t i = skip; i < entries && n < rows; i++, n++) {
			int    ry = y + n * rh;
			size_t pg = ts_page_for_pos(&A.L, FH[i].block, FH[i].off);
			char   m[32];
			gfx_text_box(S(24), ry + S(8), G.W - S(48), ui_line_h(S(16)) * 2, FH[i].snippet, 0, S(16), false, false);
			snprintf(m, sizeof(m), "Page %zu", pg + 1);
			gfx_text(S(24), ry + rh - S(26), G.W - S(48), m, TX_ITALIC, S(13), AL_LEFT);
			ui_hline(S(24), ry + rh - 1, G.W - S(48), 1, 0xDD);
			ui_hit(0, ry, G.W, rh, A_CT_GOTO, (int) pg);
		}
		if (A.find[0] && !entries) gfx_text(S(24), y + S(20), G.W - S(48), "Not in the text of this article.", TX_ITALIC, S(15), AL_LEFT);
	} else {
		for (size_t i = 0; i < nHR; i++) {
			if (skip) { skip--; continue; }
			if (n >= rows) break;
			rk_highlight* h  = &A.hl.v[HR[i].idx];
			int           ry = y + n * rh;
			size_t        pg = ts_page_for_pos(&A.L, HR[i].b0, HR[i].o0);
			gfx_fill(S(24), ry + S(10), S(4), rh - S(36), 0x00);
			gfx_text_box(S(40), ry + S(8), G.W - S(64), ui_line_h(S(16)) * 2, h->text ? h->text : "", 0, S(16), false, false);
			char m[400];
			snprintf(m, sizeof(m), "Page %zu \xC2\xB7 %s%s%s%s", pg + 1, h->color, h->dirty ? " \xC2\xB7 waiting to sync" : "",
			         h->note ? " \xC2\xB7 note: " : "", h->note ? h->note : "");
			size_t ml = strlen(m); /* cut on a character, not inside one */
			if (ml + 1 == sizeof(m)) {
				while (ml && (m[ml - 1] & 0xC0) == 0x80) ml--;
				if (ml) m[ml - 1] = '\0';
			}
			gfx_text(S(40), ry + rh - S(26), G.W - S(64), m, TX_ITALIC, S(13), AL_LEFT);
			ui_hline(S(24), ry + rh - 1, G.W - S(48), 1, 0xDD);
			ui_hit(0, ry, G.W, rh, A_CT_GOTO, (int) pg);
			n++;
		}
		if (!nHR) gfx_text(S(24), y + S(20), G.W - S(48), "No highlights yet. Hold a word, then drag, to make one.", TX_ITALIC, S(15), AL_LEFT);
	}
	int fy = G.H - S(96);
	ui_hline(0, fy, G.W, S(2), 0x00);
	gfx_text(S(24), fy + S(10), G.W / 4, "Go to", 0, S(14), AL_LEFT);
	if (A.contents_tab == 1 && lost > 0) {
		char l[80];
		snprintf(l, sizeof(l), "%d more no longer fit%s this text", lost, lost == 1 ? "s" : "");
		gfx_text(S(24), fy - S(24), G.W - S(48), l, TX_ITALIC, S(13), AL_LEFT);
	}
	if (pages > 1) {
		char pg[48];
		int  px = G.W - S(24) - S(210);
		snprintf(pg, sizeof(pg), "%zu / %zu", A.contents_page + 1, pages);
		gfx_text(px, fy + S(10), S(70), "\xE2\x80\xB9", 0, S(18), AL_CENTER);
		gfx_text(px + S(70), fy + S(10), S(70), pg, 0, S(14), AL_CENTER);
		gfx_text(px + S(140), fy + S(10), S(70), "\xE2\x80\xBA", 0, S(18), AL_CENTER);
		ui_hit(px, fy - S(8), S(90), S(42), A_CT_PREV, 0);
		ui_hit(px + S(120), fy - S(8), S(90), S(42), A_CT_NEXT, 0);
	}
	const char* go[5] = { "Start", "25%", "50%", "75%", "End" };
	int         bw    = (G.W - S(48) - S(24)) / 5;
	for (int i = 0; i < 5; i++) ui_button(S(24) + i * (bw + S(6)), fy + S(36), bw, S(48), go[i], BTN_THIN, S(15), A_CT_GO, i);
	if (A.ov == OV_INPUT) ask_draw();
}

void contents_action(const hit* h)
{
	if (A.ov == OV_INPUT) {
		int go = ask_action(h);
		if (go > 0 && A.input_for == INPUT_NOTE) {
			rk_item* it = cur();
			if (it) { store_set_note(&A.st, it, A.note); app_save_soon(); }
		} else if (go > 0) {
			snprintf(A.find, sizeof(A.find), "%.199s", A.input);
			nFH             = -1;
			A.contents_page = 0;
		}
		if (go) app_redraw(go > 0);
		return;
	}
	switch (h->action) {
	case A_CT_BACK: A.screen = SCR_READER; app_redraw(true); return;
	case A_CT_TAB:
		A.contents_tab  = h->arg;
		A.contents_page = 0;
		if (h->arg == 2 && !A.find[0]) { ask_open(INPUT_FIND_HERE, ""); return; }
		break;
	case A_CT_NOTE: if (cur()) note_open(cur()); return;
	case A_CT_FIND: ask_open(INPUT_FIND_HERE, A.find); return;
	case A_CT_GOTO: A.page = (size_t) h->arg; reader_save(); A.screen = SCR_READER; app_redraw(true); return;
	case A_CT_GO:
		if (h->arg == 4) { A.page = A.L.npages ? A.L.npages - 1 : 0; reader_save(); A.screen = SCR_END; app_redraw(true); return; }
		A.page = ts_page_for_fraction(&A.d, &A.L, h->arg * 0.25);
		reader_save();
		A.screen = SCR_READER;
		app_redraw(true);
		return;
	case A_CT_PREV: if (A.contents_page) A.contents_page--; break;
	case A_CT_NEXT: A.contents_page++; break;
	}
	app_redraw(false);
}

/* ------------------------------------------------------------ end of article */

void end_draw(void)
{
	rk_item* it = cur();
	int      x = S(36), w = G.W - S(72), y = S(40);
	gfx_text(x, y, w, "END OF ARTICLE", TX_ITALIC, S(14), AL_LEFT);
	y += S(28);
	int th = gfx_text_box(x, y, w, S(140), it ? it->title : "", TX_BOLD, S(26), false, true);
	gfx_text_box(x, y, w, S(140), it ? it->title : "", TX_BOLD, S(26), false, false);
	y += th + S(8);
	char m[300], len[24] = "";
	if (it) item_length(it, len, sizeof(len));
	snprintf(m, sizeof(m), "%s \xC2\xB7 %s \xC2\xB7 finished %zu / %zu", it ? it->site : "", len,
	         A.L.npages, A.L.npages);
	gfx_text(x, y, w, m, TX_ITALIC, S(15), AL_LEFT);
	y += S(48);
	const char* L[3] = { "Mark read + archive", "Mark read, keep in list", "Leave as is" };
	const char* sub[3] = { "Leaves your reading list", "Pinned, so it stays here", "Keeps your place, in progress" };
	for (int i = 0; i < 3; i++) {
		bool def = (int) A.cfg.finish == i;
		int  bh  = def ? S(76) : S(60);
		if (def) {
			gfx_fill(x, y, w, bh, 0x00);
			gfx_text_inverse(x + S(56), y + S(14), w - S(70), L[i], TX_BOLD, S(19), AL_LEFT);
			char s2[80];
			snprintf(s2, sizeof(s2), "Default%s%s \xC2\xB7 page-forward takes it", sub[i][0] ? " \xC2\xB7 " : "", sub[i]);
			gfx_text_inverse(x + S(56), y + S(44), w - S(70), s2, 0, S(13), AL_LEFT);
			gfx_text_inverse(x + S(18), y + (bh - S(24)) / 2, S(30), "\xE2\x9C\x93", 0, S(24), AL_LEFT);
		} else {
			gfx_frame(x, y, w, bh, S(2), 0x00);
			gfx_text(x + S(56), y + S(9), w - S(70), L[i], 0, S(17), AL_LEFT);
			gfx_text(x + S(56), y + S(34), w - S(70), sub[i], TX_ITALIC, S(13), AL_LEFT);
		}
		ui_hit(x, y, w, bh, A_END_ARCHIVE + i, 0);
		y += bh + S(10);
	}
	y += S(6);
	bool fav = it && item_is_favourite(it);
	ui_button(x, y, w / 2 - S(5), S(52), fav ? "\xE2\x98\x85 Favourite" : "\xE2\x98\x86 Add to favourites", fav ? BTN_SELECTED : BTN_THIN, S(15), A_END_FAV, 0);
	ui_button(x + w / 2 + S(5), y, w / 2 - S(5), S(52), "\xE2\x80\xB9 Back to last page", BTN_THIN, S(15), A_END_BACK, 0);

	rk_item* n = lib_next_unread(A.rid);
	int      fy = G.H - S(150);
	ui_hline(x, fy, w, S(2), 0x00);
	if (n) {
		gfx_text(x, fy + S(16), w, "Up next on this Kindle", TX_ITALIC, S(14), AL_LEFT);
		gfx_text_box(x, fy + S(42), w - S(190), ui_line_h(S(18)) * 2, n->title, TX_BOLD, S(18), false, false);
		ui_button(x + w - S(170), fy + S(48), S(170), S(60), "Archive & read next \xE2\x80\xBA", BTN_OUTLINE, S(14), A_END_NEXT, 0);
	} else {
		gfx_text(x, fy + S(16), w, "Nothing else unread on the Kindle.", TX_ITALIC, S(14), AL_LEFT);
	}
}

void end_action(const hit* h)
{
	rk_item* it = cur();
	switch (h->action) {
	case A_END_ARCHIVE: finish_article(FINISH_ARCHIVE, false); return;
	case A_END_READ: finish_article(FINISH_READ, false); return;
	case A_END_LEAVE: finish_article(FINISH_NONE, false); return;
	case A_END_FAV:
		if (it) { store_set_favourite(&A.st, it, !item_is_favourite(it)); app_save_soon(); }
		app_redraw(false);
		return;
	case A_END_BACK: A.screen = SCR_READER; app_redraw(true); return;
	case A_END_NEXT: finish_article(FINISH_ARCHIVE, true); return;
	}
}

/* ------------------------------------------------------------ sleep */

void sleep_draw(void)
{
	int x = S(56), w = G.W - S(112), y = S(70);
	gfx_text(x, y, w, "R E A D E C K", 0, S(15), AL_LEFT);
	gfx_fill(x, y + S(36), S(64), S(3), 0x00);
	y += S(90);
	rk_item* it = (A.screen == SCR_READER || A.screen == SCR_END || A.screen == SCR_CONTENTS) ? cur() : NULL;
	if (it) {
		gfx_text(x, y, w, "Now reading", TX_ITALIC, S(15), AL_LEFT);
		y += S(30);
		int th = gfx_text_box(x, y, w, S(260), it->title, TX_BOLD, S(38), false, true);
		gfx_text_box(x, y, w, S(260), it->title, TX_BOLD, S(38), false, false);
		y += th + S(14);
		char m[200];
		char len[24];
		item_length(it, len, sizeof(len));
		snprintf(m, sizeof(m), "%s \xC2\xB7 %s", it->site, len);
		gfx_text(x, y, w, m, TX_ITALIC, S(17), AL_LEFT);
		y += S(50);
		gfx_frame(x, y, w - S(70), S(12), S(2), 0x00);
		gfx_fill(x, y, (w - S(70)) * progress_pct() / 100, S(12), 0x00);
		char p[16];
		snprintf(p, sizeof(p), "%d%%", progress_pct());
		gfx_text(x + w - S(60), y - S(4), S(60), p, 0, S(16), AL_RIGHT);
	} else {
		int n = 0;
		for (size_t i = 0; i < A.st.count; i++) n += A.st.items[i].downloaded && !A.st.items[i].want_archive && !A.st.items[i].excluded;
		char m[64];
		snprintf(m, sizeof(m), "%d article%s on this Kindle", n, n == 1 ? "" : "s");
		gfx_text(x, y, w, m, TX_BOLD, S(30), AL_LEFT);
	}
	gfx_text(x, G.H - S(70), w, "Open the cover or press power to wake", TX_ITALIC, S(14), AL_RIGHT);
}
