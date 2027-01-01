/* FBInk works out the outline of every letter again each time it draws it, which takes most of the
 * time of a page turn. This keeps the shapes. It measures and places letters exactly as
 * fbink_print_ot does (whole-pixel advances and kerning), so the two can be mixed on a page;
 * tools/text_test.c compares them. Anything out of the ordinary is left to FBInk. */
#include "glyph.h"

#include "json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#include <stb/stb_truetype.h>
#pragma GCC diagnostic pop

#define CACHE_MAX (4u << 20) /* bytes of letter shapes: a page needs about 0.2 MB */
#define GLYPHS 8192          /* table size, a power of 2 */
#define KERNS 4096

typedef struct {
	char*          path;
	bool           tried;
	stbtt_fontinfo info;
	unsigned char* data;
} face;

static face faces[GL_SETS][4];

typedef struct {
	const face* f;
	uint32_t    cp;
	int         gi;
	int16_t     px, x0, y0, w, h;
	int16_t     adv;  /* whole pixels */
	uint8_t*    bits; /* coverage, w * h; NULL until it's drawn */
} glyph;

static glyph  cache[GLYPHS];
static size_t cached, cache_bytes;

static struct {
	const face* f;
	int         a, b, k;
} kerns[KERNS];

static void cache_clear(void)
{
	for (size_t i = 0; i < GLYPHS; i++) free(cache[i].bits);
	memset(cache, 0, sizeof(cache));
	cached = cache_bytes = 0;
}

void gl_set_fonts(int set, const char* const paths[4])
{
	cache_clear();
	memset(kerns, 0, sizeof(kerns));
	for (int i = 0; i < 4; i++) {
		face* f = &faces[set][i];
		free(f->path);
		free(f->data);
		memset(f, 0, sizeof(*f));
		if (paths && paths[i]) f->path = strdup(paths[i]);
	}
}

void gl_free(void)
{
	for (int i = 0; i < GL_SETS; i++) gl_set_fonts(i, NULL);
}

static bool face_ready(face* f)
{
	if (f->tried || !f->path) return f->data != NULL;
	f->tried = true;
	f->data  = (unsigned char*) read_file(f->path, NULL);
	if (!f->data) return false;
	int off = stbtt_GetNumberOfFonts(f->data) > 0 ? stbtt_GetFontOffsetForIndex(f->data, 0) : -1;
	if (off >= 0 && stbtt_InitFont(&f->info, f->data, off)) return true;
	free(f->data);
	f->data = NULL;
	return false;
}

static int round_px(float v) { return (int) __builtin_lroundf(v); }
static int ceil_px(float v) { return (int) __builtin_ceilf(v); }

typedef struct {
	int baseline, desc, gap;
} metrics;

/* FBInk makes room for the tallest face of the set, whichever one is drawn */
static bool set_metrics(int set, int px, metrics* m)
{
	memset(m, 0, sizeof(*m));
	for (int i = 0; i < 4; i++) {
		face* f = &faces[set][i];
		if (!f->path) continue;
		if (!face_ready(f)) return false;
		int   a, d, g;
		float sf = stbtt_ScaleForPixelHeight(&f->info, (float) px);
		stbtt_GetFontVMetrics(&f->info, &a, &d, &g);
		a = ceil_px(sf * (float) a);
		d = ceil_px(sf * (float) d);
		g = ceil_px(sf * (float) g);
		if (a > m->baseline) m->baseline = a;
		if (d < m->desc) m->desc = d;
		if (g > m->gap) m->gap = g;
	}
	return m->baseline > 0;
}

static glyph* find_glyph(const face* f, int px, float sf, uint32_t cp)
{
	uint32_t h = (cp * 2654435761u) ^ ((uint32_t) px * 40503u) ^ (uint32_t) ((uintptr_t) f >> 4) * 97u;
	size_t   j = (h ^ h >> 15) & (GLYPHS - 1);
	for (; cache[j].f; j = (j + 1) & (GLYPHS - 1))
		if (cache[j].cp == cp && cache[j].px == px && cache[j].f == f) return &cache[j];
	glyph* g = &cache[j];
	int    adv, lsb, x0, y0, x1, y1;
	g->f  = f;
	g->cp = cp;
	g->px = (int16_t) px;
	g->gi = stbtt_FindGlyphIndex(&f->info, (int) cp);
	stbtt_GetGlyphHMetrics(&f->info, g->gi, &adv, &lsb);
	stbtt_GetGlyphBitmapBox(&f->info, g->gi, sf, sf, &x0, &y0, &x1, &y1);
	g->x0  = (int16_t) x0;
	g->y0  = (int16_t) y0;
	g->w   = (int16_t) (x1 - x0);
	g->h   = (int16_t) (y1 - y0);
	g->adv = (int16_t) round_px(sf * (float) adv);
	cached++;
	return g;
}

static int kern(const face* f, float sf, int a, int b)
{
	size_t j = ((uint32_t) a * 31421u + (uint32_t) b * 6927u + (uint32_t) ((uintptr_t) f >> 4)) & (KERNS - 1);
	if (kerns[j].f != f || kerns[j].a != a || kerns[j].b != b) {
		kerns[j].k = stbtt_GetGlyphKernAdvance(&f->info, a, b);
		kerns[j].f = f;
		kerns[j].a = a;
		kerns[j].b = b;
	}
	return round_px(sf * (float) kerns[j].k);
}

/* Next character, or 0 at the end, a line break or anything that isn't clean UTF-8 */
static uint32_t next_char(const unsigned char** p)
{
	const unsigned char* s = *p;
	uint32_t             c = *s;
	int                  n = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : -1;
	if (n < 0 || c < 0x20) return 0;
	if (n) c &= 0x3Fu >> n;
	for (int i = 1; i <= n; i++) {
		if ((s[i] & 0xC0) != 0x80) return 0;
		c = c << 6 | (s[i] & 0x3Fu);
	}
	if (c == 0x85 || c == 0x2028 || c == 0x2029) return 0;
	*p = s + n + 1;
	return c;
}

typedef struct {
	int width, height, baseline;
	int right; /* where the ink ends: an accent or a space may come after a letter that reaches further */
	int shown; /* how much of that FBInk puts on the screen */
} line_size;

/* Walk along s as FBInk does. buf: where to put the coverage (stride wide), NULL to measure only. */
static bool walk(const face* f, int px, const metrics* m, const char* s, int max_w, line_size* z, uint8_t* buf, int stride)
{
	const unsigned char* p  = (const unsigned char*) s;
	float                sf = stbtt_ScaleForPixelHeight(&f->info, (float) px);
	int                  x  = 0, lw = 0, right = 0, shown = 0, baseline = buf ? z->baseline : m->baseline, height = m->baseline - m->desc;
	uint32_t             c  = next_char(&p);
	if (!c) return false;
	while (c) {
		glyph* g = find_glyph(f, px, sf, c);
		if (x + g->x0 < 0) x = -g->x0; /* never off to the left */
		if (baseline + g->y0 + g->h > height) height = baseline + g->y0 + g->h;
		if (baseline + g->y0 < 0) { /* taller than the font says */
			height -= baseline + g->y0;
			baseline = -g->y0;
		}
		lw = x + (g->w ? g->x0 + g->w : 0);
		if (lw > max_w) return false;
		if (lw > right) right = lw;
		shown = !g->w && !*p && shown > lw ? shown : lw;
		if (buf && g->w && g->h) {
			size_t n = (size_t) g->w * (size_t) g->h;
			if (!g->bits) {
				g->bits = malloc(n);
				if (!g->bits) return false;
				stbtt_MakeGlyphBitmap(&f->info, g->bits, g->w, g->h, g->w, sf, sf, g->gi);
				cache_bytes += n;
			}
			const uint8_t* from = g->bits;
			uint8_t*       to   = buf + (size_t) (baseline + g->y0) * (size_t) stride + x + g->x0;
			for (int j = 0; j < g->h; j++, from += g->w, to += stride)
				for (int i = 0; i < g->w; i++)
					if (from[i] && (from[i] == 0xFF || !to[i])) to[i] = from[i]; /* letters can overlap */
		}
		int adv = g->adv, gi = g->gi;
		c = 0;
		if (*p) {
			c = next_char(&p);
			if (!c) return false;
			adv += kern(f, sf, gi, find_glyph(f, px, sf, c)->gi);
		}
		x += adv;
		if (x < 0) return false;
	}
	z->width    = lw;
	z->right    = right;
	z->shown    = shown;
	z->height   = height;
	z->baseline = baseline;
	return true;
}

static bool ready(int set, int face_i, int px, metrics* m)
{
	if (px <= 0 || px > 400 || !faces[set][face_i].path || !set_metrics(set, px, m)) return false;
	/* checked between lines, never while one is being walked along */
	if (cache_bytes > CACHE_MAX || cached > GLYPHS / 2) cache_clear();
	return true;
}

int gl_width(int set, int face_i, int px, const char* s, int max_w)
{
	metrics   m;
	line_size z;
	if (strlen(s) > GLYPHS / 4 || !ready(set, face_i, px, &m)) return -1;
	return walk(&faces[set][face_i], px, &m, s, max_w, &z, NULL, 0) ? z.width : -1;
}

int gl_draw(const gl_target* t, int set, int face_i, int px, const char* s, int x, int y, int w, int h, uint8_t fg, int* tw)
{
	static uint8_t* line;
	static size_t   cap;
	metrics         m;
	line_size       z;
	const face*     f = &faces[set][face_i];
	if (strlen(s) > GLYPHS / 4 || !ready(set, face_i, px, &m)) return -1;
	if (x < 0 || y < 0 || w <= 0 || x + w > t->w || y + h > t->h || t->stride < t->w ||
	    (size_t) t->stride * (size_t) t->h > t->size)
		return -1;
	if (!walk(f, px, &m, s, w, &z, NULL, 0)) return -1;
	if (z.height > h || m.baseline - m.desc + m.gap > h) return -1;
	size_t stride = ((size_t) z.right + 8) & ~(size_t) 7, need = stride * (size_t) z.height;
	if (need > cap) {
		free(line);
		line = malloc(need);
		cap  = line ? need : 0;
		if (!line) return -1;
	}
	memset(line, 0, need);
	line_size again = z;
	if (!walk(f, px, &m, s, w, &again, line, (int) stride)) return -1;

	for (int j = 0; j < z.height; j++) {
		const uint8_t* a   = line + (size_t) j * stride;
		uint8_t*       out = t->px + (size_t) (y + j) * (size_t) t->stride + x;
		for (int i = 0; i < z.shown; i += 8) {
			uint64_t eight;
			memcpy(&eight, a + i, 8);
			if (!eight) continue; /* mostly blank paper */
			for (int k = i; k < i + 8 && k < z.shown; k++) {
				if (a[k] == 0xFF) out[k] = fg;
				else if (a[k]) {
					int v  = out[k] * 255 + (fg - out[k]) * a[k] + 128;
					out[k] = (uint8_t) (((v >> 8) + v) >> 8);
				}
			}
		}
	}
	*tw = z.width;
	return z.height;
}
