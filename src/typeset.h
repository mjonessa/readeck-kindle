/* Our own line layout on top of FBInk: we measure words, break lines, justify, paginate
 * into one or two columns, and keep every word's box so taps can find text (highlights). */
#ifndef RK_TYPESET_H
#define RK_TYPESET_H

#include "html.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum { BX_TEXT, BX_IMAGE, BX_HR, BX_BAR } box_kind;

typedef struct {
	box_kind kind;
	int16_t  x, y, w, h;   /* line box (text drawn at y + ty) */
	int16_t  ty;           /* glyph-top offset inside the line box */
	uint8_t  flags;        /* TX_* */
	uint8_t  px;
	uint32_t block, off, len; /* text slice (BX_TEXT); block for others */
	bool     word_end;     /* last segment of a word (for hit-testing) */
	bool     justified;    /* line was stretched: draw word by word */
	uint32_t line;         /* line number, groups boxes for drawing */
} box;

typedef struct {
	int x, y, w, h;  /* text area */
	int cols, gap;
	int body_px;
	float spacing;   /* line height / font size */
	bool justify;
	bool images;
	const char* img_dir; /* where downloaded images live, NULL = none */
} ts_params;

typedef struct {
	box*   boxes;
	size_t nboxes, cap;
	size_t* page_start;  /* index into boxes */
	size_t  npages, pcap;
	uint32_t* page_block; /* first text position on each page */
	uint32_t* page_off;
	ts_params p;
} ts_layout;

int    ts_layout_doc(const doc* d, const ts_params* p, ts_layout* out);
void   ts_free(ts_layout* l);
double ts_page_fraction(const doc* d, const ts_layout* l, size_t page);
size_t ts_page_for_fraction(const doc* d, const ts_layout* l, double frac);
size_t ts_page_for_pos(const ts_layout* l, uint32_t block, uint32_t off); /* the page this bit of text is on */

/* Draw one page. hl_cb returns a hatch kind (0-3) for text at (block, off) or -1 */
typedef int (*ts_hl_cb)(void* u, uint32_t block, uint32_t off);
/* Decode the pictures on a page ahead of drawing it */
void ts_preload_page(const doc* d, const ts_layout* l, size_t page);
void ts_draw_page(const doc* d, const ts_layout* l, size_t page, ts_hl_cb hl, void* u, uint32_t sel_b0, uint32_t sel_o0,
                  uint32_t sel_b1, uint32_t sel_o1);

/* Word under a point on a page: returns box index or -1 */
long ts_hit(const ts_layout* l, size_t page, int x, int y);
/* expand a box to its whole word: [block, start, end) */
void ts_word_range(const doc* d, const ts_layout* l, long bi, uint32_t* block, uint32_t* start, uint32_t* end);

/* position helpers */
int pos_cmp(uint32_t b0, uint32_t o0, uint32_t b1, uint32_t o1);

#endif
