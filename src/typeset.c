#include "typeset.h"

#include "gfx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	float   scale;
	uint8_t flags;
	int     indent;       /* in body_px/2 units */
	float   space_before; /* in body_px */
	bool    centered;
	bool    can_justify;
	bool    right;        /* numbers in a table */
} bstyle;

/* Formulas and superscripts are drawn in the interface font: the reading font may lack them */
static uint8_t tx_flags(uint8_t run, uint8_t style)
{
	uint8_t f = run | style;
	return f & S_MATH ? (uint8_t) (f & ~(S_MATH | TX_BODY)) : f;
}

static bstyle style_for(const block* b)
{
	bstyle s = { 1.0f, 0, 0, 0.55f, false, true, false };
	int    lv = b->level > 0 ? b->level : 1;
	switch (b->type) {
	case B_TITLE: s.scale = 1.55f; s.flags = TX_BOLD; s.space_before = 0; s.can_justify = false; break;
	case B_META: s.scale = 0.85f; s.flags = TX_ITALIC; s.space_before = 0.35f; s.can_justify = false; break;
	case B_H1: s.scale = 1.4f; s.flags = TX_BOLD; s.space_before = 1.3f; s.can_justify = false; break;
	case B_H2: s.scale = 1.25f; s.flags = TX_BOLD; s.space_before = 1.2f; s.can_justify = false; break;
	case B_H3: s.scale = 1.1f; s.flags = TX_BOLD; s.space_before = 1.0f; s.can_justify = false; break;
	case B_LI: s.indent = 3 * lv; s.space_before = 0.25f; break;
	case B_QUOTE: s.flags = TX_ITALIC; s.indent = 3 * lv; break;
	case B_PRE: s.scale = 0.8f; s.flags = TX_MONO; s.indent = 1; s.can_justify = false; break;
	case B_CAPTION: s.scale = 0.85f; s.flags = TX_ITALIC; s.centered = true; s.space_before = 0.3f; s.can_justify = false; break;
	case B_MATH: s.centered = true; s.space_before = 0.7f; s.can_justify = false; break;
	case B_IMG: s.space_before = 0.8f; break;
	case B_HR: s.space_before = 0.8f; break;
	default: break;
	}
	if (!(s.flags & TX_MONO)) s.flags |= TX_BODY; /* the reading font; code stays mono */
	return s;
}

/* ---------------------------------------------------------------- building */

typedef struct {
	const doc*       d;
	const ts_params* p;
	ts_layout*       L;
	int              col, colx, colw;
	int              y;          /* within the page, absolute screen y */
	bool             page_fresh; /* nothing placed in this column yet */
	uint32_t         line;
	float            shrink;     /* text size within a table */
	bool             in_cell;    /* measuring a table's row: no page breaks */
} ctx;

static box* push_box(ts_layout* L)
{
	if (L->nboxes == L->cap) {
		L->cap = L->cap ? L->cap * 2 : 1024;
		box* n = realloc(L->boxes, L->cap * sizeof(box));
		if (!n) abort();
		L->boxes = n;
	}
	box* b = &L->boxes[L->nboxes++];
	memset(b, 0, sizeof(*b));
	return b;
}

static void new_page(ctx* c, uint32_t block, uint32_t off)
{
	ts_layout* L = c->L;
	if (L->npages == L->pcap) {
		L->pcap         = L->pcap ? L->pcap * 2 : 64;
		L->page_start   = realloc(L->page_start, L->pcap * sizeof(size_t));
		L->page_block   = realloc(L->page_block, L->pcap * sizeof(uint32_t));
		L->page_off     = realloc(L->page_off, L->pcap * sizeof(uint32_t));
		if (!L->page_start || !L->page_block || !L->page_off) abort();
	}
	L->page_start[L->npages] = L->nboxes;
	L->page_block[L->npages] = block;
	L->page_off[L->npages]   = off;
	L->npages++;
	c->col        = 0;
	c->colx       = c->p->x;
	c->y          = c->p->y;
	c->page_fresh = true;
}

/* Make room for h px: next column or next page if needed */
static void need(ctx* c, int h, uint32_t block, uint32_t off)
{
	if (c->in_cell || c->y + h <= c->p->y + c->p->h || c->page_fresh) return;
	if (c->col + 1 < c->p->cols) {
		c->col++;
		c->colx       = c->p->x + c->col * (c->colw + c->p->gap);
		c->y          = c->p->y;
		c->page_fresh = true;
		return;
	}
	new_page(c, block, off);
}

typedef struct {
	uint32_t off, len;
	uint8_t  flags;
	int      w;
	bool     word_end;
	bool     space_before;
} seg;

typedef struct {
	seg*   v;
	size_t n, cap;
} segs;

static void seg_push(segs* s, seg x)
{
	if (s->n == s->cap) {
		s->cap = s->cap ? s->cap * 2 : 64;
		s->v   = realloc(s->v, s->cap * sizeof(seg));
		if (!s->v) abort();
	}
	s->v[s->n++] = x;
}

static int measure_slice(const block* b, uint32_t off, uint32_t len, uint8_t flags, int px)
{
	char  stackbuf[256];
	char* t = len < sizeof(stackbuf) ? stackbuf : malloc(len + 1);
	memcpy(t, b->text + off, len);
	t[len] = '\0';
	int w  = gfx_text_width(t, flags, px);
	if (t != stackbuf) free(t);
	return w;
}

/* An unjustified line is drawn a run (same-style words) at a time, each run as one string, so FBInk
 * spaces the words inside it at the font's exact, sub-pixel advances. The layout added up whole-pixel
 * word widths instead, so a run drawn in one go ends a few pixels away from where its boxes say, and
 * the next run (an italic word, a link) would start too close or too far. On lines with more than one
 * run, measure each run as drawn and move what follows it to match; the boxes inside a run are
 * spread to suit, so highlights and taps stay under their words. One-style lines are left alone. */
static void align_runs(const block* b, box* bx, size_t n)
{
	float shift = 0;
	for (size_t i = 0; i < n;) {
		size_t j = i + 1;
		while (j < n && bx[j].flags == bx[i].flags) j++;
		float run_shift = shift;
		if (j < n || shift != 0) {
			for (size_t k = i; k < j; k++) {
				bx[k].x = (int16_t) ((float) bx[k].x + shift);
			}
		}
		if (j < n) { /* another run follows: where does this one really end? */
			uint32_t off = bx[i].off, end = bx[j - 1].off + bx[j - 1].len;
			int      lw  = (bx[j - 1].x + bx[j - 1].w) - bx[i].x;
			char     t[512];
			if (end > off && end - off < sizeof(t) && lw > 0) {
				memcpy(t, b->text + off, end - off);
				t[end - off] = '\0';
				float drift = (float) (gfx_text_width(t, bx[i].flags, bx[i].px) - lw);
				for (size_t k = i + 1; k < j; k++) /* spread it over the run's own words */
					bx[k].x = (int16_t) ((float) bx[k].x + drift * (float) (bx[k].x - bx[i].x) / (float) lw);
				shift = run_shift + drift;
			}
		}
		i = j;
	}
}

static void emit_line(ctx* c, const block* b, size_t bi, const bstyle* st, int px, int lh, seg* v, size_t n, bool last,
                      int indent_px)
{
	if (!n) return;
	need(c, lh, (uint32_t) bi, v[0].off);
	int line_w = c->colw - indent_px;
	int total = 0, gaps = 0, sp = gfx_space_width(st->flags, px);
	for (size_t i = 0; i < n; i++) {
		if (i && v[i].space_before) { total += sp; gaps++; }
		total += v[i].w;
	}
	bool  justify = c->p->justify && st->can_justify && !last && gaps > 0 && total > line_w * 3 / 4;
	float extra   = justify ? (float) (line_w - total) / (float) gaps : 0;
	int   x0      = c->colx + indent_px;
	if (st->centered && total < line_w) x0 += (line_w - total) / 2;
	if (st->right && total < line_w) x0 += line_w - total;
	float  x  = (float) x0;
	int    ty = (lh - px) / 2;
	size_t b0 = c->L->nboxes;
	for (size_t i = 0; i < n; i++) {
		if (i && v[i].space_before) x += (float) sp + extra;
		box* bx      = push_box(c->L);
		bx->kind     = BX_TEXT;
		bx->x        = (int16_t) x;
		bx->y        = (int16_t) c->y;
		bx->w        = (int16_t) v[i].w;
		bx->h        = (int16_t) lh;
		bx->ty       = (int16_t) ty;
		bx->flags    = tx_flags(v[i].flags, st->flags);
		bx->px       = (uint8_t) (px > 255 ? 255 : px);
		bx->block    = (uint32_t) bi;
		bx->off      = v[i].off;
		bx->len      = v[i].len;
		bx->word_end = v[i].word_end;
		bx->justified = justify;
		bx->line     = c->line;
		x += (float) v[i].w;
	}
	if (!justify) align_runs(b, c->L->boxes + b0, n);
	if (b->type == B_QUOTE) {
		box* bar   = push_box(c->L);
		bar->kind  = BX_BAR;
		bar->x     = (int16_t) (c->colx + indent_px - c->p->body_px * 2 / 3);
		bar->y     = (int16_t) c->y;
		bar->w     = 3;
		bar->h     = (int16_t) lh;
		bar->block = (uint32_t) bi;
		bar->line  = c->line;
	}
	c->line++;
	c->y += lh;
	c->page_fresh = false;
}

/* Split text into segments by spaces and style changes. Hard line breaks become a NUL-length marker. */
static void segment_block(const block* b, const bstyle* st, int px, segs* out)
{
	out->n           = 0;
	bool pending_sp  = false;
	size_t i         = 0;
	while (i < b->len) {
		char ch = b->text[i];
		if (ch == ' ') { pending_sp = true; i++; continue; }
		if (ch == '\n') {
			seg brk = { (uint32_t) i, 0, 0, 0, true, false };
			seg_push(out, brk);
			pending_sp = false;
			i++;
			continue;
		}
		size_t j = i;
		while (j < b->len && b->text[j] != ' ' && b->text[j] != '\n') j++;
		/* split [i, j) on style changes */
		size_t k = i;
		bool   first = true;
		while (k < j) {
			uint8_t f = block_flags_at(b, k);
			size_t  e = k + 1;
			while (e < j && block_flags_at(b, e) == f) e++;
			while (e < j && (b->text[e] & 0xC0) == 0x80) e++;
			seg s = { (uint32_t) k, (uint32_t) (e - k), f, 0, e == j, first && pending_sp };
			s.w   = measure_slice(b, s.off, s.len, tx_flags(f, st->flags), px);
			seg_push(out, s);
			first = false;
			k     = e;
		}
		pending_sp = false;
		i          = j;
	}
}

/* Where the character after the one at i starts */
static uint32_t next_char(const block* b, uint32_t i, uint32_t end)
{
	do i++;
	while (i < end && (b->text[i] & 0xC0) == 0x80);
	return i < end ? i : end;
}

/* Break an over-long segment into chunks that fit `w` */
static void split_long(const block* b, const seg* s, uint8_t flags, int px, int w, segs* out)
{
	uint32_t off = s->off, end = s->off + s->len;
	bool     sp  = s->space_before;
	while (off < end) {
		/* It fits up to best (or that's one character, which has to go somewhere), but not up to past.
		 * Both are where a character starts, or the end, and so is every place tried in between. */
		uint32_t best = next_char(b, off, end), past = end + 1;
		for (uint32_t step = 32; best < end; step *= 2) { /* most of a long word is far beyond the line */
			uint32_t at = end - best > step ? next_char(b, best + step - 1, end) : end;
			if (measure_slice(b, off, at - off, flags, px) > w) { past = at; break; }
			best = at;
		}
		while (past <= end) {
			uint32_t mid = best + (past - best) / 2, at = mid > best ? next_char(b, mid - 1, end) : past;
			if (at >= past) at = next_char(b, best, end);
			if (at >= past) break; /* next to each other */
			if (measure_slice(b, off, at - off, flags, px) <= w) best = at;
			else past = at;
		}
		seg c = { off, best - off, s->flags, measure_slice(b, off, best - off, flags, px), best == end && s->word_end, sp };
		seg_push(out, c);
		sp  = false;
		off = best;
	}
}

static void layout_text_block(ctx* c, const block* b, size_t bi, const bstyle* st)
{
	int px        = (int) ((float) c->p->body_px * st->scale * c->shrink + 0.5f);
	int lh        = (int) ((float) px * c->p->spacing + 0.5f);
	int indent_px = st->indent * c->p->body_px / 2;
	if (indent_px > c->colw / 3) indent_px = c->colw / 3;
	int line_w    = c->colw - indent_px;
	if (b->type == B_PRE) lh = (int) ((float) px * 1.3f + 0.5f);

	segs all = { 0 }, fixed = { 0 };
	segment_block(b, st, px, &all);
	/* chop anything wider than a line */
	for (size_t i = 0; i < all.n; i++) {
		if (all.v[i].w > line_w) split_long(b, &all.v[i], tx_flags(all.v[i].flags, st->flags), px, line_w, &fixed);
		else seg_push(&fixed, all.v[i]);
	}

	/* headings: keep with at least two lines of what follows */
	if (b->type >= B_H1 && b->type <= B_H3) {
		int total = 0;
		for (size_t i = 0; i < fixed.n; i++) total += fixed.v[i].w;
		int lines = total / (line_w > 0 ? line_w : 1) + 1;
		need(c, lines * lh + 2 * (int) ((float) c->p->body_px * c->p->spacing), (uint32_t) bi, 0);
	}

	int    sp    = gfx_space_width(st->flags, px);
	size_t start = 0;
	int    w     = 0;
	for (size_t i = 0; i < fixed.n; i++) {
		seg* s = &fixed.v[i];
		if (s->len == 0) { /* hard break */
			emit_line(c, b, bi, st, px, lh, fixed.v + start, i - start, true, indent_px);
			start = i + 1;
			w     = 0;
			continue;
		}
		int add = s->w + ((i > start && s->space_before) ? sp : 0);
		if (i > start && w + add > line_w) {
			/* never break inside a word: back up to the word start */
			size_t brk = i;
			while (brk > start && !fixed.v[brk].space_before) brk--;
			if (brk == start) brk = i;
			emit_line(c, b, bi, st, px, lh, fixed.v + start, brk - start, false, indent_px);
			start = brk;
			fixed.v[start].space_before = false;
			w = 0;
			for (size_t k = start; k <= i; k++) w += fixed.v[k].w + ((k > start && fixed.v[k].space_before) ? sp : 0);
			continue;
		}
		w += add;
	}
	emit_line(c, b, bi, st, px, lh, fixed.v + start, fixed.n - start, true, indent_px);
	free(all.v);
	free(fixed.v);
}

static void layout_image(ctx* c, const block* b, size_t bi)
{
	char path[1200] = "";
	int  iw = 0, ih = 0;
	if (c->p->images && c->p->img_dir && b->src) {
		char name[64];
		html_image_name(b->src, name, sizeof(name));
		snprintf(path, sizeof(path), "%s/%s", c->p->img_dir, name);
		if (gfx_image_size(path, &iw, &ih)) iw = ih = 0;
		if (strstr(name, ".webp")) iw = ih = 0; /* FBInk can't decode WebP */
	}
	if (iw <= 0 || ih <= 0) {
		if (b->len) {
			bstyle st = style_for(b);
			st.flags  = TX_ITALIC | TX_BODY;
			st.scale  = 0.85f;
			st.centered = true;
			layout_text_block(c, b, bi, &st);
		}
		return;
	}
	int maxw = c->colw, maxh = c->p->h * 6 / 10;
	int w = iw, h = ih;
	if (w > maxw) { h = h * maxw / w; w = maxw; }
	if (h > maxh) { w = w * maxh / h; h = maxh; }
	if (w < 8 || h < 8) return;
	need(c, h, (uint32_t) bi, 0);
	box* bx  = push_box(c->L);
	bx->kind = BX_IMAGE;
	bx->x    = (int16_t) (c->colx + (c->colw - w) / 2);
	bx->y    = (int16_t) c->y;
	bx->w    = (int16_t) w;
	bx->h    = (int16_t) h;
	bx->block = (uint32_t) bi;
	bx->line = c->line++;
	c->y += h;
	c->page_fresh = false;
}

static void push_rule(ctx* c, int x, int y, int w, int h, uint32_t bi)
{
	box* bx   = push_box(c->L);
	bx->kind  = BX_HR;
	bx->x     = (int16_t) x;
	bx->y     = (int16_t) y;
	bx->w     = (int16_t) w;
	bx->h     = (int16_t) h;
	bx->block = bi;
	bx->line  = c->line++;
}

static void layout_block(ctx* c, const block* b, size_t bi, const bstyle* st)
{
	if (!c->page_fresh) c->y += (int) ((float) c->p->body_px * st->space_before * c->shrink);
	if (b->type == B_HR) {
		need(c, c->p->body_px, (uint32_t) bi, 0);
		push_rule(c, c->colx + c->colw / 3, c->y + c->p->body_px / 2, c->colw / 3, 2, (uint32_t) bi);
		c->y += c->p->body_px;
		c->page_fresh = false;
	} else if (b->type == B_IMG) layout_image(c, b, bi);
	else layout_text_block(c, b, bi, st);
}

/* ---------------------------------------------------------------- tables */

static bstyle cell_style(const block* b, bool right)
{
	bstyle s      = style_for(b);
	s.can_justify = false;
	s.right       = right && b->type == B_PARA;
	if (b->cell.head) s.flags |= TX_BOLD;
	return s;
}

/* How narrow a block can get (its longest word) and how wide it would like to be */
static void block_widths(const ctx* c, const block* b, int* mn, int* mx)
{
	*mn = *mx = 0;
	if (b->type == B_HR) return;
	if (b->type == B_IMG) { *mn = c->p->body_px * 2; *mx = c->colw / 3; return; }
	bstyle st   = cell_style(b, false);
	int    px   = (int) ((float) c->p->body_px * st.scale * c->shrink + 0.5f), sp = gfx_space_width(st.flags, px);
	int    line = 0, word = 0, indent = st.indent * c->p->body_px / 2;
	segs   v    = { 0 };
	segment_block(b, &st, px, &v);
	for (size_t i = 0; i < v.n; i++) {
		if (!v.v[i].len) { line = word = 0; continue; }
		word = v.v[i].space_before ? v.v[i].w : word + v.v[i].w;
		line += v.v[i].w + (line && v.v[i].space_before ? sp : 0);
		if (word > *mn) *mn = word;
		if (line > *mx) *mx = line;
	}
	free(v.v);
	if (*mn > c->colw / 3) *mn = c->colw / 3; /* an address or the like: broken anywhere */
	*mn += indent;
	*mx += indent + 2; /* the widths are rounded */
}

static bool is_number(const block* b)
{
	bool digit = false;
	if (b->type != B_PARA || !b->len || b->len > 24) return false;
	for (size_t i = 0; i < b->len; i++) {
		if (b->text[i] >= '0' && b->text[i] <= '9') digit = true;
		else if (!strchr("+-.,%$ ()/:", b->text[i]) && !((unsigned char) b->text[i] & 0x80)) return false;
	}
	return digit;
}

/* Lay out blocks [a, z), one table, in columns. False (and nothing done) when they don't fit: then
 * its cells are set one below the other. */
static bool layout_table(ctx* c, size_t a, size_t z)
{
	const doc* d    = c->d;
	int        rows = 0, cols = 0;
	for (size_t i = a; i < z; i++) {
		const cell_info* e = &d->v[i].cell;
		if (e->row + 1 > rows) rows = e->row + 1;
		if (e->col + e->span > cols) cols = e->col + e->span;
	}
	if (rows < 2 || cols < 2 || cols > TABLE_COLS) return false;

	int  mn[TABLE_COLS], mx[TABLE_COLS], w[TABLE_COLS], x[TABLE_COLS + 1];
	int  gap = c->p->body_px * 2 / 3, avail = c->colw - gap * (cols - 1), smn = 0, smx = 0;
	bool num[TABLE_COLS], any[TABLE_COLS] = { false }, fits = false;
	for (int k = 0; k < cols; k++) num[k] = true;
	for (size_t i = a; i < z; i++) {
		const block* b = &d->v[i];
		if (b->cell.head || b->cell.span > 1) continue;
		any[b->cell.col] = true;
		if (!is_number(b)) num[b->cell.col] = false;
	}
	static const float SIZES[] = { 0.85f, 0.72f };
	for (int t = 0; t < 2 && !fits; t++) {
		c->shrink = SIZES[t];
		memset(mn, 0, sizeof(mn));
		memset(mx, 0, sizeof(mx));
		for (int wide = 0; wide < 2; wide++) /* cells over several columns last: they widen those if need be */
			for (size_t i = a; i < z; i++) {
				const cell_info* e = &d->v[i].cell;
				if ((e->span > 1) != wide) continue;
				int lo, hi, hlo = gap * (e->span - 1), hhi = hlo;
				block_widths(c, &d->v[i], &lo, &hi);
				for (int k = 0; k < e->span; k++) { hlo += mn[e->col + k]; hhi += mx[e->col + k]; }
				for (int k = 0; k < e->span; k++) {
					if (lo > hlo) mn[e->col + k] += (lo - hlo + e->span - 1) / e->span;
					if (hi > hhi) mx[e->col + k] += (hi - hhi + e->span - 1) / e->span;
				}
			}
		smn = smx = 0;
		for (int k = 0; k < cols; k++) {
			if (mx[k] < mn[k]) mx[k] = mn[k];
			smn += mn[k];
			smx += mx[k];
		}
		fits = smn <= avail;
	}
	if (!fits) { c->shrink = 1; return false; }
	x[0] = 0;
	for (int k = 0; k < cols; k++) {
		w[k]     = smx <= avail ? mx[k] : mn[k] + (int) ((long) (mx[k] - mn[k]) * (avail - smn) / (smx - smn));
		x[k + 1] = x[k] + w[k] + gap;
	}
	int width = x[cols] - gap;

	/* every row by itself, from y = 0 */
	ctx       was   = *c;
	size_t    first = c->L->nboxes;
	int       pad   = c->p->body_px / 5;
	struct {
		size_t   box, end, block;
		int      h;
		uint32_t line, lines;
	}* r = calloc((size_t) rows, sizeof(*r));
	if (!r) abort();
	c->in_cell = true;
	bool ok    = true;
	for (size_t i = a; i < z && ok; i++) {
		const block*     b = &d->v[i];
		const cell_info* e = &b->cell;
		bool             row = i == a || d->v[i - 1].cell.row != e->row;
		if (row || d->v[i - 1].cell.col != e->col) {
			c->colx       = was.colx + x[e->col];
			c->colw       = x[e->col + e->span] - gap - x[e->col];
			c->y          = 0;
			c->page_fresh = true;
		}
		if (row) { r[e->row].box = c->L->nboxes; r[e->row].line = c->line; r[e->row].block = i; }
		bstyle st = cell_style(b, e->span == 1 && any[e->col] && num[e->col]);
		layout_block(c, b, i, &st);
		r[e->row].end   = c->L->nboxes;
		r[e->row].lines = c->line - r[e->row].line;
		if (c->y > r[e->row].h) r[e->row].h = c->y;
		ok = c->y + 2 * pad < c->p->h * 9 / 10; /* a row has to fit on a page */
	}
	uint32_t line = c->line;
	*c            = was;
	c->shrink     = 1;
	size_t n      = c->L->nboxes - first;
	box*   b      = malloc((n ? n : 1) * sizeof(box));
	if (!b) abort();
	memcpy(b, c->L->boxes + first, n * sizeof(box));
	c->L->nboxes = first;
	if (ok) {
		c->line   = line;
		bool head = d->v[a].cell.head && r[0].h < c->p->h / 4;
		for (int k = 0; k < rows; k++) {
			if (r[k].end == r[k].box) continue;
			size_t page = c->L->npages;
			int    col  = c->col;
			need(c, r[k].h + 2 * pad + (k == 0 && rows > 1 ? r[1].h + 2 * pad : 0), (uint32_t) r[k].block, 0);
			bool again = head && k > 0 && (page != c->L->npages || col != c->col);
			for (int h = again ? 0 : k; h <= k; h = h == k ? k + 1 : k) { /* the header again, then the row */
				for (size_t i = r[h].box; i < r[h].end; i++) {
					box* bx = push_box(c->L);
					*bx     = b[i - first];
					bx->x   = (int16_t) (bx->x + c->colx - was.colx);
					bx->y   = (int16_t) (bx->y + c->y + pad);
					bx->line = bx->line - r[h].line + c->line;
				}
				c->line += r[h].lines;
				c->y += r[h].h + 2 * pad;
				bool strong = h == 0 && head;
				push_rule(c, c->colx, c->y, width, strong ? 2 : 1, (uint32_t) r[h].block);
				c->y += strong ? 2 : 1;
				c->page_fresh = false;
			}
		}
	}
	free(b);
	free(r);
	return ok;
}

int ts_layout_doc(const doc* d, const ts_params* p, ts_layout* L)
{
	memset(L, 0, sizeof(*L));
	L->p = *p;
	ctx c = { .d = d, .p = &L->p, .L = L, .shrink = 1 };
	c.colw = (p->w - (p->cols - 1) * p->gap) / (p->cols > 0 ? p->cols : 1);
	new_page(&c, 0, 0);
	uint32_t table = 0;
	for (size_t bi = 0; bi < d->n; bi++) {
		const block* b  = &d->v[bi];
		bstyle       st = style_for(b);
		if (b->cell.table && b->cell.table != table) {
			size_t z = bi;
			table    = b->cell.table;
			while (z < d->n && d->v[z].cell.table == table) z++;
			int y = c.y;
			if (!c.page_fresh) c.y += p->body_px * 7 / 10;
			if (layout_table(&c, bi, z)) { bi = z - 1; continue; }
			c.y = y;
		} else if (b->cell.table && b->cell.row != d->v[bi - 1].cell.row && !c.page_fresh) {
			c.y += p->body_px / 2; /* cells one below the other: at least show where a row ends */
			if (c.y < p->y + p->h) push_rule(&c, c.colx, c.y, c.colw / 6, 1, (uint32_t) bi);
		}
		layout_block(&c, b, bi, &st);
	}
	/* drop a trailing empty page */
	if (L->npages > 1 && L->page_start[L->npages - 1] == L->nboxes) L->npages--;
	return 0;
}

void ts_free(ts_layout* l)
{
	free(l->boxes);
	free(l->page_start);
	free(l->page_block);
	free(l->page_off);
	memset(l, 0, sizeof(*l));
}

static double frac_at(const doc* d, uint32_t block, uint32_t off)
{
	if (!d->total_len) return 0;
	size_t acc = 0;
	for (size_t i = 0; i < block && i < d->n; i++) acc += d->v[i].len;
	acc += off;
	return (double) acc / (double) d->total_len;
}

double ts_page_fraction(const doc* d, const ts_layout* l, size_t page)
{
	if (page >= l->npages) return 1.0;
	return frac_at(d, l->page_block[page], l->page_off[page]);
}

size_t ts_page_for_fraction(const doc* d, const ts_layout* l, double frac)
{
	size_t page = 0;
	for (size_t i = 0; i < l->npages; i++) {
		/* a saved place has been through a file with 6 decimals: rounded down, it's still this page */
		if (frac_at(d, l->page_block[i], l->page_off[i]) <= frac + 1e-6) page = i;
		else break;
	}
	return page;
}

size_t ts_page_for_pos(const ts_layout* l, uint32_t block, uint32_t off)
{
	size_t page = 0;
	for (size_t i = 0; i < l->npages; i++) {
		if (pos_cmp(l->page_block[i], l->page_off[i], block, off) <= 0) page = i;
		else break;
	}
	return page;
}

int pos_cmp(uint32_t b0, uint32_t o0, uint32_t b1, uint32_t o1)
{
	if (b0 != b1) return b0 < b1 ? -1 : 1;
	return o0 < o1 ? -1 : o0 > o1;
}

/* ---------------------------------------------------------------- drawing */

static void draw_slice(const doc* d, const box* first, const box* last)
{
	const block* b   = &d->v[first->block];
	uint32_t     off = first->off, end = last->off + last->len;
	size_t       len = end - off;
	char         stackbuf[512];
	char*        t   = len < sizeof(stackbuf) ? stackbuf : malloc(len + 1);
	memcpy(t, b->text + off, len);
	t[len] = '\0';
	int w  = (last->x + last->w) - first->x;
	gfx_text_box(first->x, first->y + first->ty, w + first->px * 3, first->px * 2, t, first->flags, first->px, false, false);
	if (t != stackbuf) free(t);
}

static void image_path(const doc* d, const ts_layout* l, const box* bx, char* path, size_t n)
{
	char name[64];
	html_image_name(d->v[bx->block].src, name, sizeof(name));
	snprintf(path, n, "%s/%s", l->p.img_dir, name);
}

void ts_preload_page(const doc* d, const ts_layout* l, size_t page)
{
	if (page >= l->npages) return;
	size_t z = page + 1 < l->npages ? l->page_start[page + 1] : l->nboxes;
	for (size_t i = l->page_start[page]; i < z; i++) {
		const box* bx = &l->boxes[i];
		char       path[1300];
		if (bx->kind != BX_IMAGE) continue;
		image_path(d, l, bx, path, sizeof(path));
		gfx_image_preload(path, bx->w, bx->h);
	}
}

void ts_draw_page(const doc* d, const ts_layout* l, size_t page, ts_hl_cb hl, void* u, uint32_t sb0, uint32_t so0,
                  uint32_t sb1, uint32_t so1)
{
	if (page >= l->npages) return;
	size_t a = l->page_start[page];
	size_t z = page + 1 < l->npages ? l->page_start[page + 1] : l->nboxes;
	bool   have_sel = pos_cmp(sb0, so0, sb1, so1) < 0;

	/* backgrounds first: highlights and the live selection */
	for (size_t i = a; i < z; i++) {
		const box* bx = &l->boxes[i];
		if (bx->kind != BX_TEXT) continue;
		int ext = 0; /* extend over the following space so highlights read as one band */
		if (i + 1 < z && l->boxes[i + 1].line == bx->line && l->boxes[i + 1].kind == BX_TEXT)
			ext = l->boxes[i + 1].x - (bx->x + bx->w);
		if (have_sel && pos_cmp(bx->block, bx->off, sb1, so1) < 0 && pos_cmp(bx->block, bx->off + bx->len, sb0, so0) > 0) {
			bool next_in = i + 1 < z && pos_cmp(l->boxes[i + 1].block, l->boxes[i + 1].off, sb1, so1) < 0;
			gfx_fill(bx->x, bx->y + 2, bx->w + (next_in ? ext : 0), bx->h - 4, 0xB0);
			continue;
		}
		int k = hl ? hl(u, bx->block, bx->off) : -1;
		if (k >= 0) {
			bool next_hl = i + 1 < z && hl(u, l->boxes[i + 1].block, l->boxes[i + 1].off) >= 0;
			if (k < 4) gfx_hatch(bx->x, bx->y + 2, bx->w + (next_hl ? ext : 0), bx->h - 4, k);
			gfx_fill(bx->x, bx->y + bx->h - 3, bx->w + (next_hl ? ext : 0), k < 4 ? 2 : 3, 0x40);
		}
	}

	/* a thin line under links */
	for (size_t i = a; i < z; i++) {
		const box* bx = &l->boxes[i];
		uint32_t   id = bx->kind == BX_TEXT ? block_link_at(&d->v[bx->block], bx->off) : 0;
		if (!id) continue;
		const box* nx  = i + 1 < z ? &l->boxes[i + 1] : NULL;
		bool       on  = nx && nx->kind == BX_TEXT && nx->line == bx->line && nx->block == bx->block && nx->x > bx->x &&
		          block_link_at(&d->v[nx->block], nx->off) == id;
		int        y   = bx->y + bx->ty + bx->px + bx->px / 8;
		gfx_fill(bx->x, y < bx->y + bx->h - 2 ? y : bx->y + bx->h - 2, on ? nx->x - bx->x : bx->w, G.dpi >= 300 ? 2 : 1, 0x77);
	}

	for (size_t i = a; i < z;) {
		const box* bx = &l->boxes[i];
		if (bx->kind == BX_HR) { gfx_fill(bx->x, bx->y, bx->w, bx->h, 0x77); i++; continue; }
		if (bx->kind == BX_BAR) { gfx_fill(bx->x, bx->y, bx->w, bx->h, 0x88); i++; continue; }
		if (bx->kind == BX_IMAGE) {
			char path[1300];
			image_path(d, l, bx, path, sizeof(path));
			gfx_image(path, bx->x, bx->y, bx->w, bx->h);
			i++;
			continue;
		}
		/* group a run of same-style boxes on one unstretched line */
		size_t j = i + 1;
		if (!bx->justified) {
			while (j < z && l->boxes[j].kind == BX_TEXT && l->boxes[j].line == bx->line &&
			       l->boxes[j].flags == bx->flags && l->boxes[j].block == bx->block)
				j++;
		}
		draw_slice(d, bx, &l->boxes[j - 1]);
		i = j;
	}
}

long ts_hit(const ts_layout* l, size_t page, int x, int y)
{
	if (page >= l->npages) return -1;
	size_t a = l->page_start[page];
	size_t z = page + 1 < l->npages ? l->page_start[page + 1] : l->nboxes;
	long   best  = -1;
	int    bestd = 1 << 30;
	for (size_t i = a; i < z; i++) {
		const box* b = &l->boxes[i];
		if (b->kind != BX_TEXT) continue;
		int dy = y < b->y ? b->y - y : y >= b->y + b->h ? y - (b->y + b->h) + 1 : 0;
		int dx = x < b->x ? b->x - x : x > b->x + b->w ? x - (b->x + b->w) : 0;
		if (dy > b->h) continue; /* too far from any line */
		int d = dy * 4 + dx;
		if (d < bestd) { bestd = d; best = (long) i; }
	}
	return bestd < 400 ? best : -1;
}

void ts_word_range(const doc* d, const ts_layout* l, long bi, uint32_t* block, uint32_t* start, uint32_t* end)
{
	(void) d;
	const box* b = &l->boxes[bi];
	long       s = bi, e = bi;
	while (s > 0 && l->boxes[s - 1].kind == BX_TEXT && l->boxes[s - 1].block == b->block && !l->boxes[s - 1].word_end) s--;
	while ((size_t) e + 1 < l->nboxes && !l->boxes[e].word_end && l->boxes[e + 1].block == b->block) e++;
	*block = b->block;
	*start = l->boxes[s].off;
	*end   = l->boxes[e].off + l->boxes[e].len;
}
