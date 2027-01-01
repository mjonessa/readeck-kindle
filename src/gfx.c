#define _GNU_SOURCE /* RTLD_DEFAULT; older glibc (Kindle toolchain) only exposes it with this */
#include "gfx.h"

#include "glyph.h"

#include <fbink.h>

#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

gfx_info G;

static int           fbfd = -1;
static FBInkConfig   base;
static FBInkState    state;
static FBInkOTConfig mono_ot; /* holds the mono font set (fbink_add_ot_font_v2) */
static bool          have_mono;
static FBInkOTConfig body_ot; /* the reading font (TX_BODY), when it isn't the interface font */
static bool          have_body;
static uint32_t      portrait_rota;
static gl_target     screen; /* where glyph.c draws; px NULL: FBInk draws all the text */

/* ---- width cache ---- */
typedef struct {
	char*   s;
	uint8_t flags;
	uint16_t px;
	int     w;
} wc_entry;
static wc_entry* wc;
static size_t    wc_cap, wc_n;

static uint64_t wc_hash(const char* s, uint8_t f, int px)
{
	uint64_t h = 1469598103934665603ULL ^ ((uint64_t) f << 16) ^ (uint64_t) px;
	for (; *s; s++) h = (h ^ (unsigned char) *s) * 1099511628211ULL;
	return h;
}

static void wc_clear(void)
{
	for (size_t i = 0; i < wc_cap; i++) free(wc[i].s);
	free(wc);
	wc     = NULL;
	wc_cap = wc_n = 0;
}

static wc_entry* wc_find(const char* s, uint8_t f, int px, bool insert)
{
	if (!wc_cap || (insert && wc_n * 2 >= wc_cap)) {
		size_t    ncap = wc_cap ? wc_cap * 2 : 4096;
		wc_entry* n    = calloc(ncap, sizeof(*n));
		if (!n) return NULL;
		for (size_t i = 0; i < wc_cap; i++) {
			if (!wc[i].s) continue;
			size_t j = wc_hash(wc[i].s, wc[i].flags, wc[i].px) & (ncap - 1);
			while (n[j].s) j = (j + 1) & (ncap - 1);
			n[j] = wc[i];
		}
		free(wc);
		wc     = n;
		wc_cap = ncap;
	}
	size_t j = wc_hash(s, f, px) & (wc_cap - 1);
	while (wc[j].s) {
		if (wc[j].flags == f && wc[j].px == px && !strcmp(wc[j].s, s)) return &wc[j];
		j = (j + 1) & (wc_cap - 1);
	}
	if (!insert) return NULL;
	wc[j].s     = strdup(s);
	wc[j].flags = f;
	wc[j].px    = (uint16_t) px;
	wc[j].w     = -1;
	wc_n++;
	return &wc[j];
}

/* ---- setup ---- */

/* glyph.c draws straight into the framebuffer, if it's the plain 8-bit one every Kindle that runs
 * this has. RK_FBINK_TEXT=1 leaves all text to FBInk (to compare). */
static void find_screen(void)
{
	memset(&screen, 0, sizeof(screen));
	if (state.pixel_format != FBINK_PXFMT_Y8 || state.is_kindle_legacy || getenv("RK_FBINK_TEXT")) return;
	if ((int) state.screen_width != G.W || (int) state.screen_height != G.H || state.view_vert_origin || state.view_hori_origin) return;
	size_t         size = 0;
	unsigned char* px   = fbink_get_fb_pointer(fbfd, &size);
	if (!px) return;
	screen = (gl_target){ px, size, G.W, G.H, (int) state.scanline_stride };
}

int gfx_open(int dpi_override)
{
	fbfd = fbink_open();
	if (fbfd < 0) return -1;
	memset(&base, 0, sizeof(base));
	base.is_quiet = true;
	if (fbink_init(fbfd, &base) < 0) return -1;
	fbink_get_state(&base, &state);
	G.W = G.native_w = (int) state.screen_width;
	G.H = G.native_h = (int) state.screen_height;
	G.dpi            = dpi_override > 0 ? dpi_override : 300; /* Oasis: 300 ppi */
	if (dpi_override <= 0 && state.screen_dpi >= 200) G.dpi = (int) state.screen_dpi;
	G.hw_invert      = state.can_hw_invert;
	portrait_rota    = state.current_rota;
	find_screen();
	return 0;
}

static void pics_clear(void);

void gfx_close(void)
{
	if (fbfd < 0) return;
	fbink_free_ot_fonts();
	if (have_mono) fbink_free_ot_fonts_v2(&mono_ot);
	if (have_body) fbink_free_ot_fonts_v2(&body_ot);
	have_body = false;
	gl_free();
	pics_clear();
	memset(&screen, 0, sizeof(screen));
	fbink_close(fbfd);
	fbfd = -1;
	wc_clear();
}

int gfx_load_fonts(const char* const reg[4], const char* mono)
{
	static const FONT_STYLE_T st[4] = { FNT_REGULAR, FNT_ITALIC, FNT_BOLD, FNT_BOLD_ITALIC };
	fbink_free_ot_fonts();
	gl_set_fonts(GL_UI, NULL);
	gl_set_fonts(GL_MONO, NULL);
	if (fbink_add_ot_font(reg[0], FNT_REGULAR)) return -1;
	const char* got[4] = { reg[0] }; /* the faces FBInk took, for glyph.c */
	for (int i = 1; i < 4; i++) {
		got[i] = reg[i];
		if (reg[i] && !fbink_add_ot_font(reg[i], st[i])) continue;
		got[i] = i == 3 && reg[2] ? reg[2] : reg[0];
		if (fbink_add_ot_font(got[i], st[i])) got[i] = NULL;
	}
	gl_set_fonts(GL_UI, got);
	if (have_mono) fbink_free_ot_fonts_v2(&mono_ot);
	memset(&mono_ot, 0, sizeof(mono_ot));
	have_mono = mono && !fbink_add_ot_font_v2(mono, FNT_REGULAR, &mono_ot);
	if (have_mono) {
		fbink_add_ot_font_v2(mono, FNT_BOLD, &mono_ot);
		fbink_add_ot_font_v2(mono, FNT_ITALIC, &mono_ot);
		gl_set_fonts(GL_MONO, (const char* const[4]){ mono, NULL, mono, NULL });
	}
	wc_clear();
	return 0;
}

int gfx_load_body_font(const char* const reg[4])
{
	static const FONT_STYLE_T st[4] = { FNT_REGULAR, FNT_ITALIC, FNT_BOLD, FNT_BOLD_ITALIC };
	if (have_body) fbink_free_ot_fonts_v2(&body_ot);
	memset(&body_ot, 0, sizeof(body_ot));
	have_body = false;
	wc_clear();
	gl_set_fonts(GL_BODY, NULL);
	if (!reg || !reg[0]) return -1;
	if (fbink_add_ot_font_v2(reg[0], FNT_REGULAR, &body_ot)) {
		fbink_free_ot_fonts_v2(&body_ot);
		memset(&body_ot, 0, sizeof(body_ot));
		return -1;
	}
	const char* got[4] = { reg[0] };
	for (int i = 1; i < 4; i++) {
		got[i] = reg[i];
		if (reg[i] && !fbink_add_ot_font_v2(reg[i], st[i], &body_ot)) continue;
		got[i] = i == 3 && reg[2] ? reg[2] : reg[0];
		if (fbink_add_ot_font_v2(got[i], st[i], &body_ot)) got[i] = NULL;
	}
	gl_set_fonts(GL_BODY, got);
	have_body = true;
	return 0;
}

/* q: quarter turns from portrait in the driver's numbering */
static int set_quarter(int q)
{
	uint32_t rota = (portrait_rota + (uint32_t) q) % 4;
	int      rc   = fbink_set_fb_info(fbfd, rota, KEEP_CURRENT_BITDEPTH, KEEP_CURRENT_GRAYSCALE, &base);
	if (rc < 0) return -1;
	fbink_get_state(&base, &state);
	G.quarter  = q;
	G.rotation = q & 1;
	/* Linux numbering (0 up, 1 CW, 2 upside down, 3 CCW): the turn is the difference from portrait.
	 * The Oasis 3 reports 0 in portrait and 3 for driver + 3, i.e. a quarter counter-clockwise; other
	 * Kindles start elsewhere, so don't assume. Touch mapping follows this. */
	G.turn = (int) ((state.current_rota + 4 - portrait_rota) % 4);
	G.W    = (int) state.screen_width;
	G.H    = (int) state.screen_height;
	if (G.rotation && G.W < G.H) { int t = G.W; G.W = G.H; G.H = t; } /* fake fb / odd drivers */
	if (!G.rotation && G.W > G.H) { int t = G.W; G.W = G.H; G.H = t; }
	find_screen();
	return 0;
}

int gfx_set_rotation(int rotation)
{
	/* landscape = portrait + 3 in the driver's numbering; which physical way that turns is read back */
	int q = rotation ? 3 : 0;
	if (q == G.quarter) return 0;
	return set_quarter(q);
}

int gfx_set_turn(int turn)
{
	turn &= 3;
	if (G.turn == turn && G.quarter >= 0) return 0;
	/* drivers disagree on numbering: take the quarter that reads back as the wanted turn */
	for (int i = 0; i < 4; i++) {
		int q = (turn + i) % 4;
		if (set_quarter(q)) return -1;
		if (G.turn == turn) return 0;
	}
	return set_quarter(turn);
}

void gfx_set_dark(bool dark)
{
	G.dark            = dark;
	base.is_nightmode = dark && G.hw_invert;
	base.is_inverted  = dark && !G.hw_invert;
}

/* ---- text ---- */

static FONT_STYLE_T style_of(uint8_t f)
{
	bool b = f & TX_BOLD, i = f & TX_ITALIC;
	return b && i ? FNT_BOLD_ITALIC : b ? FNT_BOLD : i ? FNT_ITALIC : FNT_REGULAR;
}

static void ot_setup(FBInkOTConfig* ot, uint8_t flags, int px)
{
	memset(ot, 0, sizeof(*ot));
	ot->size_px = (unsigned short) px;
	if ((flags & TX_MONO) && have_mono) {
		ot->font  = mono_ot.font;
		ot->style = (flags & TX_BOLD) ? FNT_BOLD : FNT_REGULAR;
	} else if ((flags & TX_BODY) && have_body) {
		ot->font  = body_ot.font;
		ot->style = style_of(flags);
	} else {
		ot->style = style_of(flags);
	}
}

/* The same choice of font as ot_setup, for glyph.c */
static int gl_font(uint8_t flags, int* face)
{
	static const int FACE[4] = { 0, 2, 1, 3 }; /* by bold, italic bits */
	*face = FACE[flags & (TX_BOLD | TX_ITALIC)];
	if ((flags & TX_MONO) && have_mono) { *face = flags & TX_BOLD ? 2 : 0; return GL_MONO; }
	return (flags & TX_BODY) && have_body ? GL_BODY : GL_UI;
}

static int measure_raw(const char* s, uint8_t flags, int px)
{
	if (screen.px) {
		int face, set = gl_font(flags, &face), w = gl_width(set, face, px, s, G.W);
		if (w >= 0) return w;
	}
	FBInkOTConfig ot;
	ot_setup(&ot, flags, px);
	ot.compute_only   = true;
	ot.margins.top    = 0;
	ot.margins.left   = 0;
	ot.margins.right  = 0;
	FBInkOTFit  fit;
	FBInkConfig c = base;
	c.no_refresh  = true;
	memset(&fit, 0, sizeof(fit));
	int rv = fbink_print_ot(fbfd, s, &ot, &c, &fit);
	if (rv < 0 && rv != -ENOSPC) return 0;
	if (fit.computed_lines > 1) return G.W; /* wider than the screen */
	return fit.bbox.width;
}

int gfx_text_width(const char* s, uint8_t flags, int px)
{
	if (!*s) return 0;
	flags &= (uint8_t) ~TX_LINK;
	wc_entry* e = wc_find(s, flags, px, true);
	if (!e) return measure_raw(s, flags, px);
	if (e->w < 0) e->w = measure_raw(s, flags, px);
	return e->w;
}

int gfx_space_width(uint8_t flags, int px)
{
	int a = gfx_text_width("n n", flags, px), b = gfx_text_width("nn", flags, px);
	int w = a - b;
	return w > 0 ? w : px / 4;
}

static bool white_text;

static void link_line(int x, int y, int w, int px) { gfx_fill(x, y + px + px / 10, w, px / 16 > 1 ? px / 16 : 1, 0x55); }

static int print_at(int x, int y, int box_w, int box_h, const char* s, uint8_t flags, int px, bool centered, bool measure)
{
	if (box_w <= 4 || box_h <= 0) return -1;
	if (screen.px && !centered && !measure) {
		int     face, set = gl_font(flags, &face), w = 0;
		int     bw = x + box_w > G.W ? G.W - x : box_w, bh = y + box_h > G.H ? G.H - y : box_h;
		uint8_t fg = (uint8_t) ((white_text ? 0xFF : 0x00) ^ (base.is_inverted ? 0xFF : 0x00));
		int     h  = gl_draw(&screen, set, face, px, s, x, y, bw, bh, fg, &w);
		if (h >= 0) {
			if ((flags & TX_LINK) && w) link_line(x, y, w, px);
			return h;
		}
	}
	FBInkOTConfig ot;
	ot_setup(&ot, flags, px);
	ot.margins.top    = (short) y;
	ot.margins.left   = (short) x;
	ot.margins.right  = (short) (G.W - (x + box_w) > 0 ? G.W - (x + box_w) : 0);
	ot.margins.bottom = (short) (G.H - (y + box_h) > 0 ? G.H - (y + box_h) : 0);
	ot.is_centered    = centered;
	ot.compute_only   = measure;
	FBInkOTFit  fit;
	FBInkConfig c = base;
	c.no_refresh  = true;
	c.is_bgless   = true; /* keep highlight backgrounds under the text */
	memset(&fit, 0, sizeof(fit));
	int rv = fbink_print_ot(fbfd, s, &ot, &c, &fit);
	if (rv < 0 && rv != -ENOSPC) return -1;
	if ((flags & TX_LINK) && !measure && fit.bbox.width) {
		int uw = (int) fit.bbox.width;
		int ux = centered ? x + (box_w - uw) / 2 : x;
		link_line(ux, y, uw, px);
	}
	return (int) fit.bbox.height;
}

/* DejaVu Serif lacks a few symbols the UI uses; draw those with the Sans Mono face */
static bool is_symbol(const unsigned char* p, int* len)
{
	static const char* const SYM[] = { "\xE2\x98\x85", "\xE2\x98\x86", "\xE2\x9C\x93", "\xE2\x8C\xAB", "\xE2\x87\x85", NULL };
	for (int i = 0; SYM[i]; i++)
		if (!strncmp((const char*) p, SYM[i], 3)) { *len = 3; return true; }
	return false;
}

static int text_plain(int x, int y, int max_w, const char* s, uint8_t flags, int px, int align);

int gfx_text(int x, int y, int max_w, const char* s, uint8_t flags, int px, int align)
{
	if (!s || !*s || max_w <= 0) return 0;
	bool any = false;
	int  l;
	for (const unsigned char* p = (const unsigned char*) s; *p; p++)
		if (*p == 0xE2 && is_symbol(p, &l)) { any = true; break; }
	if (!any || (flags & TX_MONO) || !have_mono) return text_plain(x, y, max_w, s, flags, px, align);
	/* split into runs */
	char   pieces[16][256];
	bool   sym[16];
	int    n = 0, total = 0, widths[16];
	const unsigned char* p = (const unsigned char*) s;
	while (*p && n < 16) {
		size_t k = 0;
		bool   is = *p == 0xE2 && is_symbol(p, &l);
		if (is) { memcpy(pieces[n], p, 3); k = 3; p += 3; }
		else {
			while (*p && !(*p == 0xE2 && is_symbol(p, &l)) && k < 250) pieces[n][k++] = (char) *p++;
		}
		pieces[n][k] = 0;
		sym[n]       = is;
		widths[n]    = gfx_text_width(pieces[n], is ? TX_MONO : flags, px);
		total += widths[n];
		n++;
	}
	int cx = x + (align == AL_CENTER ? (max_w - total) / 2 : align == AL_RIGHT ? max_w - total : 0);
	if (cx < x) cx = x;
	for (int i = 0; i < n; i++) {
		int room = x + max_w - cx;
		if (room <= 0) break;
		cx += text_plain(cx, y, room, pieces[i], sym[i] ? TX_MONO : flags, px, AL_LEFT);
	}
	return total;
}

static int text_plain(int x, int y, int max_w, const char* s, uint8_t flags, int px, int align)
{
	if (!s || !*s || max_w <= 0) return 0;
	int w = gfx_text_width(s, flags, px);
	char buf[1024];
	const char* t = s;
	if (w > max_w) {
		/* truncate with an ellipsis */
		size_t n = strlen(s);
		if (n > sizeof(buf) - 4) n = sizeof(buf) - 4;
		size_t lo = 0, hi = n;
		/* binary search for the longest prefix (cut on a character boundary) that fits with "…".
		 * Every step must move lo up or hi down: backing mid off a UTF-8 continuation byte used to
		 * land it back on lo, which looped forever (and froze the app) on long lines with "·". */
		while (lo < hi) {
			size_t mid = (lo + hi + 1) / 2;
			while (mid > lo && (s[mid] & 0xC0) == 0x80) mid--;
			if (mid == lo) { /* no boundary at or below mid: try the next one above lo */
				mid = lo + 1;
				while (mid <= hi && (s[mid] & 0xC0) == 0x80) mid++;
				if (mid > hi) break;
			}
			memcpy(buf, s, mid);
			memcpy(buf + mid, "\xE2\x80\xA6", 4);
			if (gfx_text_width(buf, flags, px) <= max_w) lo = mid;
			else {
				hi = mid - 1;
				while (hi > lo && (s[hi] & 0xC0) == 0x80) hi--;
			}
		}
		memcpy(buf, s, lo);
		memcpy(buf + lo, "\xE2\x80\xA6", 4);
		t = buf;
		w = gfx_text_width(buf, flags, px);
	}
	int dx = align == AL_CENTER ? (max_w - w) / 2 : align == AL_RIGHT ? max_w - w : 0;
	print_at(x + dx, y, w + px * 2, px * 2, t, flags, px, false, false);
	return w;
}

int gfx_text_inverse(int x, int y, int max_w, const char* s, uint8_t flags, int px, int align)
{
	FBInkConfig c = base;
	c.fg_color    = FG_WHITE;
	c.bg_color    = BG_BLACK;
	fbink_update_pen_colors(&c);
	white_text = true;
	int w      = gfx_text(x, y, max_w, s, flags, px, align);
	white_text = false;
	fbink_update_pen_colors(&base);
	return w;
}

/* drop trailing spaces, , ; : - and en/em dashes before an ellipsis */
static size_t trim_end(const char* p, size_t n)
{
	for (;;) {
		if (n > 0 && strchr(" ,;:-", p[n - 1])) n--;
		else if (n >= 3 && (!memcmp(p + n - 3, "\xE2\x80\x93", 3) || !memcmp(p + n - 3, "\xE2\x80\x94", 3))) n -= 3;
		else return n;
	}
}

int gfx_text_lines(int x, int y, int w, int line_h, int max_lines, const char* s, uint8_t flags, int px, bool measure_only)
{
	if (!s || !*s || w <= 0 || max_lines < 1) return 0;
	char        buf[1024];
	const char* p = s;
	int         n = 0;
	while (*p && n < max_lines) {
		while (*p == ' ') p++;
		if (!*p) break;
		bool   last = n == max_lines - 1;
		size_t len  = strlen(p);
		if (len > sizeof(buf) - 4) len = sizeof(buf) - 4;
		size_t fit = 0; /* bytes of p that go on this line, ending at a word boundary */
		bool   all = false;
		for (size_t e = 0; e < len;) {
			while (e < len && p[e] != ' ') e++; /* end of the next word */
			bool rest_fits = e >= len;
			size_t k       = rest_fits ? e : trim_end(p, e);
			memcpy(buf, p, k);
			buf[k] = 0;
			if (last && !rest_fits) memcpy(buf + k, "\xE2\x80\xA6", 4);
			if (gfx_text_width(buf, flags, px) > w) break;
			fit = e;
			all = rest_fits;
			while (e < len && p[e] == ' ') e++;
		}
		const char* draw;
		size_t      adv;
		if (!fit) { /* a single word wider than the line: let gfx_text cut it with "…" */
			size_t e = 0;
			while (e < len && p[e] != ' ') e++;
			memcpy(buf, p, e);
			buf[e] = 0;
			draw   = buf;
			adv    = e;
		} else {
			size_t k = all ? fit : (last ? trim_end(p, fit) : fit);
			memcpy(buf, p, k);
			buf[k] = 0;
			if (last && !all) memcpy(buf + k, "\xE2\x80\xA6", 4);
			draw = buf;
			adv  = fit;
		}
		if (!measure_only) gfx_text(x, y + n * line_h, w, draw, flags, px, AL_LEFT);
		n++;
		p += adv;
	}
	return n;
}

int gfx_text_box(int x, int y, int w, int h, const char* s, uint8_t flags, int px, bool centered, bool measure_only)
{
	if (!s || !*s) return 0;
	return print_at(x, y, w, h, s, flags, px, centered, measure_only);
}

/* ---- shapes ---- */

void gfx_fill(int x, int y, int w, int h, uint8_t gray)
{
	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	if (x + w > G.W) w = G.W - x;
	if (y + h > G.H) h = G.H - y;
	if (w <= 0 || h <= 0) return;
	FBInkRect   r = { (unsigned short) x, (unsigned short) y, (unsigned short) w, (unsigned short) h };
	FBInkConfig c = base;
	c.no_refresh  = true;
	fbink_fill_rect_gray(fbfd, &c, &r, false, gray);
}

void gfx_frame(int x, int y, int w, int h, int t, uint8_t gray)
{
	gfx_fill(x, y, w, t, gray);
	gfx_fill(x, y + h - t, w, t, gray);
	gfx_fill(x, y, t, h, gray);
	gfx_fill(x + w - t, y, t, h, gray);
}

void gfx_hatch(int x, int y, int w, int h, int kind)
{
	switch (kind) {
	case 0: gfx_fill(x, y, w, h, 0xDD); break;                /* yellow: flat light grey */
	case 1:                                                   /* red: diagonal-ish stripes */
		for (int i = 0; i < w; i += 6) gfx_fill(x + i, y, 3, h, 0xC8);
		break;
	case 2:                                                   /* blue: horizontal lines */
		for (int j = 0; j < h; j += 5) gfx_fill(x, y + j, w, 2, 0xC0);
		break;
	default:                                                  /* green: dots */
		for (int j = 1; j < h; j += 5)
			for (int i = 1; i < w; i += 5) gfx_fill(x + i, y + j, 2, 2, 0xA8);
	}
}

void gfx_clear(void) { gfx_fill(0, 0, G.W, G.H, 0xFF); }

/* ---- images ---- */

static unsigned be16(const unsigned char* p) { return (unsigned) (p[0] << 8 | p[1]); }
static unsigned be32(const unsigned char* p) { return (unsigned) p[0] << 24 | (unsigned) p[1] << 16 | (unsigned) p[2] << 8 | p[3]; }

int gfx_image_size(const char* path, int* w, int* h)
{
	FILE* f = fopen(path, "rb");
	if (!f) return -1;
	unsigned char b[64 * 1024];
	size_t        n = fread(b, 1, sizeof(b), f);
	fclose(f);
	*w = *h = 0;
	if (n > 24 && !memcmp(b, "\x89PNG", 4)) {
		*w = (int) be32(b + 16);
		*h = (int) be32(b + 20);
	} else if (n > 10 && (!memcmp(b, "GIF87a", 6) || !memcmp(b, "GIF89a", 6))) {
		*w = b[6] | b[7] << 8;
		*h = b[8] | b[9] << 8;
	} else if (n > 26 && b[0] == 'B' && b[1] == 'M') {
		*w = (int) (b[18] | b[19] << 8 | b[20] << 16 | (unsigned) b[21] << 24);
		int hh = (int) (b[22] | b[23] << 8 | b[24] << 16 | (unsigned) b[25] << 24);
		*h = hh < 0 ? -hh : hh;
	} else if (n > 4 && b[0] == 0xFF && b[1] == 0xD8) {
		size_t i = 2;
		while (i + 9 < n) {
			if (b[i] != 0xFF) { i++; continue; }
			unsigned char m = b[i + 1];
			if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) { i += 2; continue; }
			unsigned len = be16(b + i + 2);
			if ((m >= 0xC0 && m <= 0xC3) || (m >= 0xC5 && m <= 0xC7) || (m >= 0xC9 && m <= 0xCB) || (m >= 0xCD && m <= 0xCF)) {
				*h = (int) be16(b + i + 5);
				*w = (int) be16(b + i + 7);
				break;
			}
			i += 2 + len;
		}
	}
	return (*w > 0 && *h > 0) ? 0 : -1;
}

/* Pictures as they were drawn. Decoding and scaling a photo takes longer than anything else on a
 * page, and the page is drawn again for every menu, highlight and page back. */
#define PICS 6
#define PICS_MAX (6u << 20)
static struct {
	char     path[1300];
	int      w, h;
	off_t    size;
	time_t   at;
	uint8_t* px;
	unsigned used;
} pics[PICS];
static unsigned pic_clock;

static void copy_rect(uint8_t* mem, int x, int y, int w, int h, bool to_screen)
{
	for (int j = 0; j < h; j++) {
		uint8_t* row = screen.px + (size_t) (y + j) * (size_t) screen.stride + x;
		if (to_screen) memcpy(row, mem + (size_t) j * (size_t) w, (size_t) w);
		else memcpy(mem + (size_t) j * (size_t) w, row, (size_t) w);
	}
}

static void pics_clear(void)
{
	for (int i = 0; i < PICS; i++) { free(pics[i].px); pics[i].px = NULL; }
}

static bool on_screen(int x, int y, int w, int h)
{
	return screen.px && x >= 0 && y >= 0 && w > 0 && h > 0 && x + w <= screen.w && y + h <= screen.h;
}

static uint8_t* pic_find(const char* path, int w, int h, const struct stat* st)
{
	for (int i = 0; i < PICS; i++)
		if (pics[i].px && pics[i].w == w && pics[i].h == h && pics[i].size == st->st_size && pics[i].at == st->st_mtime &&
		    !strcmp(pics[i].path, path)) {
			pics[i].used = ++pic_clock;
			return pics[i].px;
		}
	return NULL;
}

/* Keep what's now on the screen at x, y; the ones not used for longest make room */
static void pic_keep(const char* path, int x, int y, int w, int h, const struct stat* st)
{
	size_t need = (size_t) w * (size_t) h;
	if (need > PICS_MAX || strlen(path) >= sizeof(pics[0].path)) return;
	int slot;
	for (;;) {
		size_t total = 0;
		int    old   = -1;
		slot         = -1;
		for (int i = 0; i < PICS; i++) {
			if (!pics[i].px) { slot = i; continue; }
			total += (size_t) pics[i].w * (size_t) pics[i].h;
			if (old < 0 || pics[i].used < pics[old].used) old = i;
		}
		if (slot >= 0 && total + need <= PICS_MAX) break;
		free(pics[old].px);
		pics[old].px = NULL;
	}
	pics[slot].px = malloc(need);
	if (!pics[slot].px) return;
	copy_rect(pics[slot].px, x, y, w, h, false);
	snprintf(pics[slot].path, sizeof(pics[slot].path), "%s", path);
	pics[slot].w    = w;
	pics[slot].h    = h;
	pics[slot].size = st->st_size;
	pics[slot].at   = st->st_mtime;
	pics[slot].used = ++pic_clock;
}

static int print_image(const char* path, int x, int y, int w, int h)
{
	FBInkConfig c   = base;
	c.no_refresh    = true;
	c.scaled_width  = (short) w;
	c.scaled_height = (short) h;
	c.ignore_alpha  = true;
	c.is_nightmode  = false;
	c.is_inverted   = false; /* keep photos positive in dark mode */
	return fbink_print_image(fbfd, path, (short) x, (short) y, &c);
}

int gfx_image(const char* path, int x, int y, int w, int h)
{
	struct stat st;
	bool        keep = on_screen(x, y, w, h) && !stat(path, &st);
	uint8_t*    px   = keep ? pic_find(path, w, h, &st) : NULL;
	if (px) { copy_rect(px, x, y, w, h, true); return 0; }
	int rc = print_image(path, x, y, w, h);
	if (rc >= 0 && keep) pic_keep(path, x, y, w, h, &st);
	return rc;
}

/* FBInk can only draw on the screen, so that's where it's done, and what was there is put back. The
 * panel shows nothing of it: it only looks at this memory when it's asked to refresh, and the last
 * refresh has to be over. */
void gfx_image_preload(const char* path, int w, int h)
{
	struct stat st;
	if (!on_screen(0, 0, w, h) || stat(path, &st) || pic_find(path, w, h, &st)) return;
	uint8_t* under = malloc((size_t) w * (size_t) h);
	if (!under) return;
	fbink_wait_for_complete(fbfd, LAST_MARKER);
	copy_rect(under, 0, 0, w, h, false);
	int rc = print_image(path, 0, 0, w, h);
	if (rc >= 0) pic_keep(path, 0, 0, w, h, &st);
	copy_rect(under, 0, 0, w, h, true);
	free(under);
}

/* ---- refresh ---- */

void gfx_refresh_rect(int x, int y, int w, int h, refresh_kind k)
{
	FBInkConfig c = base;
	c.no_refresh  = false;
	c.wfm_mode    = k == RF_FULL ? WFM_GC16 : k == RF_FAST ? WFM_DU : WFM_GL16;
	c.is_flashing = k == RF_FULL;
	fbink_refresh(fbfd, (uint32_t) y, (uint32_t) x, (uint32_t) w, (uint32_t) h, &c);
}

void gfx_refresh(refresh_kind k) { gfx_refresh_rect(0, 0, 0, 0, k); }

void gfx_screenshot(const char* path)
{
	int (*dump)(const char*) = (int (*)(const char*)) dlsym(RTLD_DEFAULT, "fakefb_dump");
	if (dump) dump(path);
}
