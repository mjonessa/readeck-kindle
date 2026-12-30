/* Readeck article HTML -> styled blocks, keeping enough DOM information
 * (element paths, text offsets) to map highlights to Readeck annotations. */
#ifndef RK_HTML_H
#define RK_HTML_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
	B_TITLE,
	B_META,
	B_PARA,
	B_H1,
	B_H2,
	B_H3,
	B_LI,
	B_QUOTE,
	B_PRE,
	B_CAPTION,
	B_MATH,      /* a formula on its own line */
	B_HR,
	B_IMG,
	B__COUNT
} block_type;

/* S_MATH: symbols, superscripts: drawn in the interface font, which has them all */
enum { S_BOLD = 1, S_ITALIC = 2, S_MONO = 4, S_LINK = 8, S_MATH = 32 };

typedef struct {
	uint32_t start, end; /* byte range in block text */
	uint8_t  flags;
	uint32_t link; /* S_LINK: which of the doc's links, from 1 */
} run;

typedef struct {
	uint32_t table;     /* which table, from 1; 0 = not in one */
	int16_t  row, col;  /* from 0 */
	int16_t  span;      /* columns it covers */
	bool     head;      /* <th> */
} cell_info;

typedef struct {
	block_type type;
	int        level;   /* list / quote nesting */
	char*      text;    /* UTF-8 */
	size_t     len;
	run*       runs;    /* style runs covering text (may be empty = plain) */
	size_t     nruns;
	char*      path;    /* element selector, e.g. "section/p[3]" ("" for synthetic blocks) */
	uint32_t*  raw;     /* raw[i] = DOM text offset (UTF-16 units) of byte i within path's element; len+1 entries */
	char*      src;     /* B_IMG: image URL */
	cell_info  cell;    /* a table cell's blocks follow each other, cell by cell */
} block;

typedef struct {
	block* v;
	size_t n, cap;
	size_t total_len;
	char** links; /* web addresses the text links to */
	size_t nlinks;
} doc;

int     html_to_doc(const char* html, doc* out);
block*  doc_add(doc* d, block_type t, int level, const char* text, size_t len);
void    doc_free(doc* d);
uint8_t block_flags_at(const block* b, size_t off);
uint32_t block_link_at(const block* b, size_t off); /* 0: not on a link; else links[n - 1] */

#define TABLE_COLS 32 /* wider tables are read cell by cell */

/* Calls cb for every <img src> in the HTML (used to download images) */
void html_each_image(const char* html, void (*cb)(void* u, const char* src), void* u);

/* Stable file name for an image URL: <16 hex>.<ext> */
void html_image_name(const char* src, char* out, size_t n);

#endif
