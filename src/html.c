#include "html.h"

#include "json.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

block* doc_add(doc* d, block_type t, int level, const char* text, size_t len)
{
	if (d->n == d->cap) {
		d->cap   = d->cap ? d->cap * 2 : 64;
		block* n = realloc(d->v, d->cap * sizeof(block));
		if (!n) abort();
		d->v = n;
	}
	block* b = &d->v[d->n++];
	memset(b, 0, sizeof(*b));
	b->type  = t;
	b->level = level;
	b->text  = malloc(len + 1);
	if (!b->text) abort();
	memcpy(b->text, text, len);
	b->text[len] = '\0';
	b->len       = len;
	b->path      = strdup("");
	d->total_len += len;
	return b;
}

void doc_free(doc* d)
{
	for (size_t i = 0; i < d->n; i++) {
		free(d->v[i].text);
		free(d->v[i].runs);
		free(d->v[i].path);
		free(d->v[i].raw);
		free(d->v[i].src);
	}
	for (size_t i = 0; i < d->nlinks; i++) free(d->links[i]);
	free(d->links);
	free(d->v);
	memset(d, 0, sizeof(*d));
}

/* The run that off is in: they're in order, and a paragraph full of links has hundreds */
static const run* run_at(const block* b, size_t off)
{
	size_t lo = 0, hi = b->nruns;
	while (lo < hi) {
		size_t mid = (lo + hi) / 2;
		if (off >= b->runs[mid].end) lo = mid + 1;
		else hi = mid;
	}
	return lo < b->nruns && off >= b->runs[lo].start ? &b->runs[lo] : NULL;
}

uint8_t block_flags_at(const block* b, size_t off)
{
	const run* r = run_at(b, off);
	return r ? r->flags : 0;
}

uint32_t block_link_at(const block* b, size_t off)
{
	const run* r = run_at(b, off);
	return r ? r->link : 0;
}

/* ---- entities ---- */

static void put_cp(sbuf* b, uint32_t cp)
{
	if (cp == 0xA0) cp = ' ';
	if (cp < 0x80) sb_putc(b, (char) cp);
	else if (cp < 0x800) {
		sb_putc(b, (char) (0xC0 | (cp >> 6)));
		sb_putc(b, (char) (0x80 | (cp & 0x3F)));
	} else if (cp < 0x10000) {
		sb_putc(b, (char) (0xE0 | (cp >> 12)));
		sb_putc(b, (char) (0x80 | ((cp >> 6) & 0x3F)));
		sb_putc(b, (char) (0x80 | (cp & 0x3F)));
	} else if (cp < 0x110000) {
		sb_putc(b, (char) (0xF0 | (cp >> 18)));
		sb_putc(b, (char) (0x80 | ((cp >> 12) & 0x3F)));
		sb_putc(b, (char) (0x80 | ((cp >> 6) & 0x3F)));
		sb_putc(b, (char) (0x80 | (cp & 0x3F)));
	}
}

static const struct {
	const char* name;
	uint32_t    cp;
} ENTITIES[] = {
	{ "amp", '&' },       { "lt", '<' },        { "gt", '>' },         { "quot", '"' },     { "apos", '\'' },
	{ "nbsp", 0xA0 },     { "mdash", 0x2014 },  { "ndash", 0x2013 },   { "hellip", 0x2026 }, { "lsquo", 0x2018 },
	{ "rsquo", 0x2019 },  { "ldquo", 0x201C },  { "rdquo", 0x201D },   { "laquo", 0xAB },    { "raquo", 0xBB },
	{ "copy", 0xA9 },     { "reg", 0xAE },      { "trade", 0x2122 },   { "deg", 0xB0 },      { "middot", 0xB7 },
	{ "bull", 0x2022 },   { "times", 0xD7 },    { "eacute", 0xE9 },    { "egrave", 0xE8 },   { "aacute", 0xE1 },
	{ "agrave", 0xE0 },   { "ouml", 0xF6 },     { "uuml", 0xFC },      { "auml", 0xE4 },     { "szlig", 0xDF },
	{ "ccedil", 0xE7 },   { "euro", 0x20AC },   { "pound", 0xA3 },     { "shy", 0 },         { "zwj", 0 },
	{ "zwnj", 0 },        { "thinsp", 0x2009 }, { "ensp", 0x2002 },    { "emsp", 0x2003 },   { "prime", 0x2032 },
	{ "frac12", 0xBD },   { "sect", 0xA7 },     { "para", 0xB6 },      { "iexcl", 0xA1 },    { "iquest", 0xBF },
	{ "minus", 0x2212 },  { "larr", 0x2190 },   { "rarr", 0x2192 },
};

static size_t decode_entity(const char* p, sbuf* out)
{
	if (*p == '#') {
		char*         end;
		unsigned long cp = (p[1] == 'x' || p[1] == 'X') ? strtoul(p + 2, &end, 16) : strtoul(p + 1, &end, 10);
		if (end == p + 1 || end == p + 2) return 0;
		if (*end == ';') end++;
		if (cp == 0 || cp > 0x10FFFF) cp = 0xFFFD;
		if (cp != 0xAD) put_cp(out, (uint32_t) cp);
		return (size_t) (end - p);
	}
	size_t n = 0;
	while (n < 10 && isalnum((unsigned char) p[n])) n++;
	if (!n || p[n] != ';') return 0;
	for (size_t i = 0; i < sizeof(ENTITIES) / sizeof(ENTITIES[0]); i++) {
		if (strlen(ENTITIES[i].name) == n && !strncmp(ENTITIES[i].name, p, n)) {
			if (ENTITIES[i].cp) put_cp(out, ENTITIES[i].cp);
			return n + 1;
		}
	}
	return 0;
}

/* ---- parser ---- */

#define MAX_DEPTH 48
#define MAX_KIDS 24

typedef struct {
	char     tag[16];
	char     path[256];
	bool     blockish;
	uint32_t raw_start; /* global raw counter when opened */
	struct {
		char tag[16];
		int  n;
	} kids[MAX_KIDS];
	int nkids;
} frame;

#define MATH_DEPTH 32

typedef struct {
	char   tag[16];
	int    kids;
	int    tokens; /* identifiers, numbers and operators inside */
	size_t start;  /* where its text begins in cur */
	bool   op;     /* it is, or ends with, an operator */
	bool   name;   /* it's a word, such as "log" */
} mframe;

typedef struct {
	uint32_t id; /* 0: read cell by cell, e.g. because it holds another table */
	int      row, col;
	int      until[TABLE_COLS]; /* a rowspan covers this column up to this row */
} tframe;

typedef struct {
	doc*       d;
	sbuf       cur;
	/* per-byte side tables for the block being collected */
	uint8_t*   fl;
	uint32_t*  rw;
	uint32_t*  ln;   /* the link it belongs to */
	size_t     cap;
	char       cur_path[256];
	uint32_t   cur_elem_raw;
	bool       have_path;

	int        heading, quote, list, pre, skip;
	int        ol_num[8];
	bool       ol[8];
	bool       in_li, in_caption;
	bool       space_pending;
	uint32_t   space_raw;   /* where that space is, so a highlight ends with the word, not after the space */
	int        bold, italic, mono, link;
	uint32_t   link_id; /* 0: goes nowhere a browser would, e.g. to a footnote */

	uint32_t   raw; /* global DOM text offset (UTF-16 units) */
	frame      st[MAX_DEPTH];
	int        depth, over; /* over: elements open beyond MAX_DEPTH, not in st */
	char       marker[20];  /* a list item's bullet or number, waiting for its first text */

	tframe     tb[4];
	int        tables;      /* open <table>s; those past the 4th aren't in tb */
	uint32_t   last_table;
	cell_info  cell;        /* the cell we're in */

	bool       math, math_block, math_gap; /* gap: what follows needs a space, unless it's an operator */
	mframe     mf[MATH_DEPTH];
	int        mdepth, mover;
	size_t     math_start;
	size_t     sup_at;      /* where an open <sup> or <sub> began */
} hp;

static block_type current_type(const hp* s)
{
	if (s->math_block) return B_MATH;
	if (s->heading) return s->heading <= 1 ? B_H1 : s->heading == 2 ? B_H2 : B_H3;
	if (s->pre) return B_PRE;
	if (s->in_caption) return B_CAPTION;
	if (s->in_li) return B_LI;
	if (s->quote) return B_QUOTE;
	return B_PARA;
}

static uint8_t cur_flags(const hp* s)
{
	return (uint8_t) ((s->bold ? S_BOLD : 0) | (s->italic ? S_ITALIC : 0) | ((s->mono || s->pre) ? S_MONO : 0) |
	                  (s->link && s->link_id ? S_LINK : 0));
}

/* innermost open block-level element = where highlight offsets are anchored */
static void note_path(hp* s)
{
	if (s->have_path) return;
	for (int i = s->depth - 1; i >= 0; i--) {
		if (s->st[i].blockish) {
			snprintf(s->cur_path, sizeof(s->cur_path), "%s", s->st[i].path);
			s->cur_elem_raw = s->st[i].raw_start;
			s->have_path    = true;
			return;
		}
	}
	s->cur_path[0]  = '\0';
	s->cur_elem_raw = 0;
	s->have_path    = true;
}

static void reserve(hp* s, size_t n)
{
	if (s->cur.len + n >= s->cap) {
		if (!s->cap) s->cap = 256;
		while (s->cur.len + n >= s->cap) s->cap *= 2;
		s->fl  = realloc(s->fl, s->cap);
		s->rw  = realloc(s->rw, s->cap * sizeof(uint32_t));
		s->ln  = realloc(s->ln, s->cap * sizeof(uint32_t));
		if (!s->fl || !s->rw || !s->ln) abort();
	}
}

static void push_byte(hp* s, char c, uint8_t flags, uint32_t raw)
{
	reserve(s, 1);
	s->ln[s->cur.len] = flags & S_LINK ? s->link_id : 0;
	s->fl[s->cur.len] = flags;
	s->rw[s->cur.len] = raw;
	sb_putc(&s->cur, c);
}

/* Put text in the middle of what's being collected, or in place of the n bytes there */
static void splice(hp* s, size_t at, size_t n, const char* t, uint8_t flags)
{
	size_t   k = strlen(t), tail = s->cur.len - at - n, grow = k > n ? k - n : 0;
	uint32_t raw = at < s->cur.len ? s->rw[at] : s->raw;
	for (size_t i = 0; i < grow; i++) push_byte(s, ' ', 0, s->raw);
	memmove(s->cur.s + at + k, s->cur.s + at + n, tail);
	memmove(s->fl + at + k, s->fl + at + n, tail);
	memmove(s->rw + at + k, s->rw + at + n, tail * sizeof(uint32_t));
	memmove(s->ln + at + k, s->ln + at + n, tail * sizeof(uint32_t));
	memcpy(s->cur.s + at, t, k);
	memset(s->fl + at, flags, k);
	for (size_t i = 0; i < k; i++) s->rw[at + i] = raw, s->ln[at + i] = flags & S_LINK ? s->link_id : 0;
	s->cur.len            = at + k + tail;
	s->cur.s[s->cur.len] = '\0';
}

static void synth(hp* s, const char* t);

static void flush(hp* s)
{
	char*  t   = s->cur.s ? s->cur.s : (char*) "";
	size_t len = s->cur.len, a = 0;
	while (a < len && (t[a] == ' ' || t[a] == '\n')) a++;
	while (len > a && (t[len - 1] == ' ' || t[len - 1] == '\n')) len--;
	if (len > a) {
		block_type ty    = current_type(s);
		int        level = ty == B_LI ? s->list : ty == B_QUOTE ? s->quote : 0;
		block*     b     = doc_add(s->d, ty, level, t + a, len - a);
		free(b->path);
		b->path = strdup(s->cur_path);
		b->cell = s->cell;
		b->raw  = malloc((b->len + 1) * sizeof(uint32_t));
		for (size_t i = 0; i < b->len; i++) b->raw[i] = s->rw[a + i] - s->cur_elem_raw;
		b->raw[b->len] = (len < s->cur.len ? s->rw[len] : s->space_pending ? s->space_raw : s->raw) - s->cur_elem_raw;
		/* compress flags into runs */
		for (size_t i = 0; i < b->len;) {
			uint8_t f = s->fl[a + i];
			size_t  j = i + 1;
			while (j < b->len && s->fl[a + j] == f && s->ln[a + j] == s->ln[a + i]) j++;
			if (f) {
				b->runs = realloc(b->runs, (b->nruns + 1) * sizeof(run));
				b->runs[b->nruns++] = (run){ (uint32_t) i, (uint32_t) j, f, s->ln[a + i] };
			}
			i = j;
		}
	}
	s->cur.len = s->sup_at = 0;
	if (s->cur.s) s->cur.s[0] = '\0';
	s->space_pending = false;
	s->have_path     = false;
}

static int utf16_units(unsigned char lead)
{
	if ((lead & 0xC0) == 0x80) return 0; /* continuation */
	return (lead >= 0xF0) ? 2 : 1;
}

static void math_char(hp* s, char c, bool blank, uint32_t raw);
static void put_marker(hp* s);

static void text_char(hp* s, char c)
{
	uint32_t raw_here = s->raw;
	s->raw += (uint32_t) utf16_units((unsigned char) c);
	if (s->skip) return;
	bool blank = c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f';
	if (s->math) { math_char(s, c, blank, raw_here); return; }
	if (!blank && !s->pre) { /* now, not at <li>: "<li><p>text" is one line, not two */
		uint32_t now = s->raw;
		s->raw       = raw_here;
		put_marker(s);
		s->raw = now;
	}
	note_path(s);
	uint8_t f = cur_flags(s);
	if (s->pre) {
		push_byte(s, c == '\t' ? ' ' : c, f, raw_here);
		return;
	}
	if (blank) {
		if (!s->space_pending) s->space_raw = raw_here;
		s->space_pending = true;
		return;
	}
	if (s->space_pending && s->cur.len && s->cur.s[s->cur.len - 1] != '\n') push_byte(s, ' ', 0, s->space_raw);
	s->space_pending = false;
	push_byte(s, c, f, raw_here);
}

/* n characters of a word: ASCII, no spaces. Most of an article is this, so it goes in one go. */
static void text_word(hp* s, const char* t, size_t n)
{
	if (s->skip) { s->raw += (uint32_t) n; return; }
	if (s->math || s->pre) {
		while (n--) text_char(s, *t++);
		return;
	}
	text_char(s, *t++); /* sees to what comes before a word */
	if (!--n) return;
	uint8_t  f  = s->fl[s->cur.len - 1];
	uint32_t ln = s->ln[s->cur.len - 1];
	reserve(s, n);
	memset(s->fl + s->cur.len, f, n);
	for (size_t i = 0; i < n; i++) {
		s->ln[s->cur.len + i] = ln;
		s->rw[s->cur.len + i] = s->raw++;
	}
	sb_putn(&s->cur, t, n);
}

static void text_str(hp* s, const char* t)
{
	while (*t) text_char(s, *t++);
}

/* synthetic text (bullets): no DOM offset of its own */
static void synth(hp* s, const char* t)
{
	note_path(s);
	while (*t) push_byte(s, *t++, 0, s->raw);
}

static void put_marker(hp* s)
{
	if (!s->marker[0]) return;
	char m[20];
	snprintf(m, sizeof(m), "%s", s->marker);
	s->marker[0]     = '\0';
	s->space_pending = false;
	synth(s, m);
}

/* Tag names are in lower case by the time they get here: tokenize() does that */
static bool is_tag(const char* name, const char* const* list)
{
	for (; *list; list++)
		if (*name == **list && !strcmp(name, *list)) return true;
	return false;
}

static const char* const BLOCK_TAGS[] = { "p",       "div",   "section", "article", "header", "footer", "main",
	                                  "aside",   "figure", "table",   "tr",      "dl",     "dt",     "dd",
	                                  "details", "summary", "nav",    "address", "center", "caption", NULL };
static const char* const SKIP_TAGS[]  = { "script", "style", "noscript", "svg", "head", "iframe",
	                                  "button", "form",  "template", "select", NULL };
static const char* const VOID_TAGS[]  = { "br", "hr", "img", "meta", "link", "input", "source", "wbr", "col", "area", "base", "track", NULL };
static const char* const ANCHOR_TAGS[] = { "p", "li", "h1", "h2", "h3", "h4", "h5", "h6", "blockquote", "pre",
	                                   "figcaption", "caption", "td", "th", "dt", "dd", "div", "section", "article", NULL };

static void get_attr(const char* attrs, size_t alen, const char* name, sbuf* out)
{
	size_t nl = strlen(name);
	for (size_t i = 0; i + nl < alen; i++) {
		if (strncasecmp(attrs + i, name, nl) || (i && !isspace((unsigned char) attrs[i - 1]))) continue;
		size_t j = i + nl;
		while (j < alen && isspace((unsigned char) attrs[j])) j++;
		if (j >= alen || attrs[j] != '=') continue;
		j++;
		while (j < alen && isspace((unsigned char) attrs[j])) j++;
		char q = (j < alen && (attrs[j] == '"' || attrs[j] == '\'')) ? attrs[j++] : ' ';
		while (j < alen && attrs[j] != q && !(q == ' ' && (attrs[j] == '>' || isspace((unsigned char) attrs[j])))) {
			if (attrs[j] == '&') {
				size_t k = decode_entity(attrs + j + 1, out);
				if (k) { j += k + 1; continue; }
			}
			sb_putc(out, attrs[j++]);
		}
		return;
	}
}

static uint32_t add_link(doc* d, const char* attrs, size_t alen)
{
	sbuf h, u;
	sb_init(&h);
	sb_init(&u);
	get_attr(attrs, alen, "href", &h);
	for (size_t i = 0; i < h.len; i++) { /* as a browser reads it: no line breaks, spaces escaped */
		if (h.s[i] == ' ' && u.len) sb_puts(&u, "%20");
		else if ((unsigned char) h.s[i] > ' ') sb_putc(&u, h.s[i]);
	}
	while (u.len >= 3 && !strcmp(u.s + u.len - 3, "%20")) u.s[u.len -= 3] = '\0';
	uint32_t id = 0;
	if (u.len && (!strncasecmp(u.s, "http://", 7) || !strncasecmp(u.s, "https://", 8))) {
		if (d->nlinks && !strcmp(d->links[d->nlinks - 1], u.s)) id = (uint32_t) d->nlinks;
		else {
			d->links = realloc(d->links, (d->nlinks + 1) * sizeof(char*));
			if (!d->links) abort();
			d->links[d->nlinks++] = strdup(u.s);
			id                    = (uint32_t) d->nlinks;
		}
	}
	sb_free(&h);
	sb_free(&u);
	return id;
}

static void lower(char* t)
{
	for (; *t; t++) *t = (char) tolower((unsigned char) *t);
}

static void dom_open(hp* s, const char* name)
{
	if (s->depth >= MAX_DEPTH) { s->over++; return; }
	frame* parent = s->depth ? &s->st[s->depth - 1] : NULL;
	frame* f      = &s->st[s->depth++];
	memset(f, 0, sizeof(*f));
	snprintf(f->tag, sizeof(f->tag), "%s", name);
	f->blockish  = is_tag(f->tag, ANCHOR_TAGS);
	f->raw_start = s->raw;
	int idx      = 1;
	if (parent) {
		int k;
		for (k = 0; k < parent->nkids; k++)
			if (!strcmp(parent->kids[k].tag, f->tag)) break;
		if (k == parent->nkids && parent->nkids < MAX_KIDS) {
			snprintf(parent->kids[k].tag, sizeof(parent->kids[k].tag), "%s", f->tag);
			parent->nkids++;
		}
		if (k < MAX_KIDS) idx = ++parent->kids[k].n;
	}
	char seg[40];
	if (idx > 1) snprintf(seg, sizeof(seg), "%s[%d]", f->tag, idx);
	else snprintf(seg, sizeof(seg), "%s", f->tag);
	if (parent && parent->path[0]) snprintf(f->path, sizeof(f->path), "%s/%s", parent->path, seg);
	else snprintf(f->path, sizeof(f->path), "%s", seg);
}

static void dom_close(hp* s, const char* name)
{
	if (s->over) { s->over--; return; }
	for (int i = s->depth - 1; i >= 0; i--) {
		if (!strcmp(s->st[i].tag, name)) {
			s->depth = i;
			return;
		}
	}
}

static bool is_heading(const char* n)
{
	return n[0] == 'h' && n[1] >= '1' && n[1] <= '6' && !n[2];
}

static bool is_any(const char* n, const char* a, const char* b, const char* c)
{
	return !strcmp(n, a) || (b && !strcmp(n, b)) || (c && !strcmp(n, c));
}

/* ---- tables ---- */

static int attr_num(const char* attrs, size_t alen, const char* name)
{
	sbuf v;
	sb_init(&v);
	get_attr(attrs, alen, name, &v);
	int n = v.len ? atoi(v.s) : 1;
	sb_free(&v);
	return n < 1 ? 1 : n > 1000 ? 1000 : n;
}

static tframe* cur_table(hp* s) { return s->tables >= 1 && s->tables <= 4 ? &s->tb[s->tables - 1] : NULL; }

/* Not a table to lay out after all: its cells become ordinary paragraphs */
static void table_flat(hp* s, tframe* t)
{
	for (size_t i = s->d->n; t->id && i > 0; i--)
		if (s->d->v[i - 1].cell.table == t->id) memset(&s->d->v[i - 1].cell, 0, sizeof(cell_info));
	t->id = 0;
}

static void table_open(hp* s)
{
	flush(s);
	if (cur_table(s)) table_flat(s, cur_table(s)); /* the outer one was for page layout, usually */
	memset(&s->cell, 0, sizeof(s->cell));
	s->tables++;
	tframe* t = cur_table(s);
	if (!t) return;
	memset(t, 0, sizeof(*t));
	t->id  = ++s->last_table;
	t->row = -1;
}

static void cell_open(hp* s, bool head, const char* attrs, size_t alen)
{
	flush(s);
	memset(&s->cell, 0, sizeof(s->cell));
	tframe* t = cur_table(s);
	if (!t || !t->id) return;
	if (t->row < 0) t->row = 0; /* a cell without a row */
	while (t->col < TABLE_COLS && t->until[t->col] > t->row) t->col++;
	int span = attr_num(attrs, alen, "colspan"), rows = attr_num(attrs, alen, "rowspan");
	if (t->col + span > TABLE_COLS || t->row > 30000) { table_flat(s, t); return; }
	s->cell = (cell_info){ t->id, (int16_t) t->row, (int16_t) t->col, (int16_t) span, head };
	for (int i = 0; i < span; i++) t->until[t->col++] = t->row + rows;
}

/* ---- maths ----
 * MathML becomes a line of text: fractions as a/b, roots as √x, exponents and indices with the
 * superscript and subscript characters where there are any, else x^(...) and x_(...). */

static const char* script_char(uint32_t cp, bool up)
{
	static const struct { uint32_t cp; const char *sup, *sub; } T[] = {
		{ '0', "⁰", "₀" }, { '1', "¹", "₁" }, { '2', "²", "₂" }, { '3', "³", "₃" }, { '4', "⁴", "₄" },
		{ '5', "⁵", "₅" }, { '6', "⁶", "₆" }, { '7', "⁷", "₇" }, { '8', "⁸", "₈" }, { '9', "⁹", "₉" },
		{ '+', "⁺", "₊" }, { '-', "⁻", "₋" }, { 0x2212, "⁻", "₋" }, { '=', "⁼", "₌" }, { '(', "⁽", "₍" }, { ')', "⁾", "₎" },
		{ 'n', "ⁿ", "ₙ" }, { 'i', "ⁱ", "ᵢ" }, { 'a', "ᵃ", "ₐ" }, { 'b', "ᵇ", NULL }, { 'c', "ᶜ", NULL }, { 'd', "ᵈ", NULL },
		{ 'e', "ᵉ", "ₑ" }, { 't', "ᵗ", "ₜ" }, { 'x', "ˣ", "ₓ" }, { 'o', NULL, "ₒ" }, { 'j', NULL, "ⱼ" }, { 'k', NULL, "ₖ" },
		{ 'm', NULL, "ₘ" }, { 'p', NULL, "ₚ" }, { 's', NULL, "ₛ" }, { 'l', NULL, "ₗ" }, { 'r', NULL, "ᵣ" }, { 'u', NULL, "ᵤ" },
		{ 0x2032, "′", NULL }, { 0x2033, "″", NULL }, { '\'', "′", NULL },
	};
	for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++)
		if (T[i].cp == cp) return up ? T[i].sup : T[i].sub;
	return NULL;
}

static uint32_t cp_at(const char* p, size_t n, size_t* len)
{
	unsigned char c = (unsigned char) *p;
	size_t        l = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
	if (l > n) l = n;
	uint32_t cp = l == 1 ? c : c & (0x7F >> l);
	for (size_t i = 1; i < l; i++) cp = (cp << 6) | ((unsigned char) p[i] & 0x3F);
	*len = l;
	return cp;
}

/* Raise (or lower) the text from `at` on. False when some of it has no such character. */
static bool raise_text(hp* s, size_t at, bool up)
{
	for (size_t i = at, l; i < s->cur.len; i += l) {
		uint32_t cp = cp_at(s->cur.s + i, s->cur.len - i, &l);
		if (cp != ' ' && !script_char(cp, up)) return false;
	}
	for (size_t i = at, l; i < s->cur.len;) {
		uint32_t    cp = cp_at(s->cur.s + i, s->cur.len - i, &l);
		const char* t  = cp == ' ' ? "" : script_char(cp, up); /* "n + 1" is closed up there */
		splice(s, i, l, t, (uint8_t) ((s->fl[i] & ~S_ITALIC) | S_MATH));
		i += strlen(t);
	}
	return true;
}

static void math_script(hp* s, const mframe* f, bool up)
{
	if (f->start >= s->cur.len || raise_text(s, f->start, up)) return;
	size_t l;
	cp_at(s->cur.s + f->start, s->cur.len - f->start, &l);
	bool one = f->start + l == s->cur.len;
	splice(s, f->start, 0, one ? (up ? "^" : "_") : up ? "^(" : "_(", S_MATH);
	if (!one) splice(s, s->cur.len, 0, ")", S_MATH);
	else s->math_gap = true;
}

static void math_group(hp* s, const mframe* f)
{
	if (f->tokens < 2) return;
	splice(s, f->start, 0, "(", S_MATH);
	splice(s, s->cur.len, 0, ")", S_MATH);
}

static bool ends_with(const hp* s, size_t from, const char* chars) /* ASCII ones */
{
	return s->cur.len > from && strchr(chars, s->cur.s[s->cur.len - 1]);
}

/* A child of `p` is complete: do what the parent does with its first, second or third one */
static void math_child(hp* s, mframe* p, const mframe* f)
{
	int k = ++p->kids;
	p->op = f->op;
#define IS(name) (!strcmp(p->tag, name))
	if (IS("mfrac")) {
		math_group(s, f);
		if (k == 1) splice(s, s->cur.len, 0, "/", S_MATH);
	} else if (IS("msup") || IS("mover")) {
		if (k == 2 && !(IS("mover") && f->op)) math_script(s, f, true); /* an operator above is an accent */
	} else if (IS("msub") || IS("munder")) {
		if (k == 2) math_script(s, f, false);
	} else if (IS("msubsup") || IS("munderover")) {
		if (k > 1) math_script(s, f, k == 3);
	} else if (IS("mroot")) {
		if (k == 1) math_group(s, f);
		else { /* the 3rd root of x is x^(1/3): the index comes after the base in the text too */
			splice(s, f->start, 0, "^(1/", S_MATH);
			splice(s, s->cur.len, 0, ")", S_MATH);
		}
	}
	if (k == 1) p->name = f->name;
	else s->math_gap = IS("mfrac") || IS("munder") || (IS("munderover") && k == 3) || (p->name && !IS("mrow")) || (s->math_gap && !IS("munderover") && !IS("msubsup"));
	p->tokens += f->tokens;
	if (k > 1 && (IS("mfrac") || IS("mroot"))) p->op = false;
}

static bool math_token(const char* t)
{
	static const char* const T[] = { "mi", "mn", "mo", "mtext", "ms", NULL };
	return is_tag(t, T);
}

static void math_char(hp* s, char c, bool blank, uint32_t raw)
{
	if (!s->mdepth || s->mover) return;
	const mframe* f = &s->mf[s->mdepth - 1];
	if (!math_token(f->tag)) return; /* spaces between the tags */
	if (blank) {
		if (strcmp(f->tag, "mtext") || s->cur.len == 0 || s->cur.s[s->cur.len - 1] == ' ') return;
		c = ' ';
	}
	push_byte(s, c, (uint8_t) ((cur_flags(s) & ~S_ITALIC) | S_MATH), raw);
}

/* Letters from the "mathematical alphanumerics", and the few symbols our font lacks */
static void math_plain(hp* s, size_t at)
{
	for (size_t i = at, l; i < s->cur.len;) {
		uint32_t    cp = cp_at(s->cur.s + i, s->cur.len - i, &l);
		const char* t  = NULL;
		char        b[8];
		sbuf        u;
		if (cp >= 0x1D400 && cp < 0x1D6A4) { b[0] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"[(cp - 0x1D400) % 52]; b[1] = 0; t = b; }
		else if (cp >= 0x1D7CE && cp < 0x1D800) { b[0] = (char) ('0' + (cp - 0x1D7CE) % 10); b[1] = 0; t = b; }
		else if (cp >= 0x1D6A8 && cp < 0x1D7CA) {
			uint32_t k = (cp - 0x1D6A8) % 58;
			sb_init(&u);
			put_cp(&u, k < 25 ? 0x391 + k : k == 25 ? 0x2207 : k < 51 ? 0x3B1 + k - 26 : k == 51 ? 0x2202 : 0x3B8);
			snprintf(b, sizeof(b), "%s", u.s);
			sb_free(&u);
			t = b;
		} else if (cp == 0x22EF || cp == 0x22EE || cp == 0x22F1) t = "…";
		else if (cp == 0x226A) t = "<<";
		else if (cp == 0x226B) t = ">>";
		else if (cp == 0x2113) t = "l";
		else if (cp == 0x2205) t = "Ø";
		else if (cp == 0x20D7) t = "→";
		else if (cp >= 0x2061 && cp <= 0x2064) t = ""; /* "apply", "times", "comma", "plus", all invisible */
		if (!t) { i += l; continue; }
		splice(s, i, l, t, s->fl[i]);
		i += strlen(t);
	}
}

static void math_token_end(hp* s, mframe* f)
{
	math_plain(s, f->start);
	size_t n = s->cur.len - f->start, l;
	if (!n) return;
	const char* t = s->cur.s + f->start;
	bool        first = f->start == s->math_start;
	char        before = first ? '(' : s->cur.s[f->start - 1];
	if (!strcmp(f->tag, "mo")) {
		/* + and − may be signs; the others always stand between two things */
		static const char* const SIGN[]   = { "+", "-", "−", "±", "∓", "*", "∗", NULL };
		static const char* const SPACED[] = { "=", "<", ">", "≤", "≥", "≠", "≈", "≡", "∼", "≃", "≅", "∝", "→", "←", "↔", "⇒", "⇐", "⇔",
			                                  "∈", "∉", "⊂", "⊆", "⊃", "∪", "∩", "∧", "∨", "×", "⋅", "·", "÷", "∘", "⊕", "⊗", "<<", ">>",
			                                  ":=", "↦", "⟶", "⟹", "∣", "⊥", "∥", NULL };
		static const char* const GROUPS[] = { "mrow", "math", "mstyle", "mtd", "mpadded", "mfenced", "semantics", NULL };
		const mframe* p     = s->mdepth > 1 ? &s->mf[s->mdepth - 2] : NULL;
		bool          group = !p || is_tag(p->tag, GROUPS), blank = before == ' ' || before == '\n';
		int           bars  = 0; /* the 2nd | closes what the 1st opened */
		for (size_t i = s->math_start; i < f->start; i++) bars += s->cur.s[i] == '|';
		if (before == '|' && bars % 2 == 0) before = ')';
		bool closing = strchr(")]}", *t) || (*t == '|' && bars % 2);
		bool sign    = blank || strchr("([{,^/|", before) || !p || p->kids == 0 || p->op;
		if (group && (is_tag(t, SPACED) || (is_tag(t, SIGN) && !sign))) {
			splice(s, s->cur.len, 0, " ", S_MATH);
			if (!blank && !first) splice(s, f->start, 0, " ", S_MATH);
		} else if (!strcmp(t, ",") || !strcmp(t, ";")) splice(s, s->cur.len, 0, " ", S_MATH);
		s->math_gap = false;
		f->op     = !closing;
		f->tokens = 1;
		return;
	}
	f->tokens = 1;
	/* names such as "sin" stand apart from what's next to them */
	cp_at(t, n, &l);
	bool name = !strcmp(f->tag, "mi") && n > l, letter = !strcmp(f->tag, "mi") && !name;
	bool word = isalnum((unsigned char) before) || (unsigned char) before >= 0x80 || before == ')';
	bool ital = letter && (isalpha((unsigned char) *t) || ((unsigned char) *t >= 0xCE && (unsigned char) *t <= 0xCF));
	if (ital)
		for (size_t i = f->start; i < s->cur.len; i++) s->fl[i] |= S_ITALIC;
	const mframe* p = s->mdepth > 1 ? &s->mf[s->mdepth - 2] : NULL;
	bool inline_group = p && (!strcmp(p->tag, "mrow") || !strcmp(p->tag, "math") || !strcmp(p->tag, "mstyle") || !strcmp(p->tag, "mtd"));
	if (inline_group && p->kids && !p->op && word && (name || !strcmp(f->tag, "mtext"))) splice(s, f->start, 0, " ", S_MATH);
	f->op = false;
	f->name     = name;
	s->math_gap = name && inline_group;
}

static void math_open(hp* s, const char* name, const char* attrs, size_t alen, bool self_closing)
{
	if (is_any(name, "annotation", "annotation-xml", NULL) || s->skip) { /* the TeX it was made from */
		if (!self_closing) s->skip++;
		return;
	}
	if (s->mdepth == MATH_DEPTH || s->mover) { if (!self_closing) s->mover++; return; }
	mframe* p = s->mdepth ? &s->mf[s->mdepth - 1] : NULL;
	mframe* f = &s->mf[s->mdepth++];
	if (s->math_gap && !is_any(name, "mo", "mrow", "mstyle")) {
		if (!ends_with(s, s->math_start, " ")) splice(s, s->cur.len, 0, " ", S_MATH);
		s->math_gap = false;
	}
	memset(f, 0, sizeof(*f));
	snprintf(f->tag, sizeof(f->tag), "%s", name);
	f->start = s->cur.len;
	if (p && !strcmp(p->tag, "mtable") && p->kids) {
		if (s->math_block && s->mdepth <= 4 && !ends_with(s, s->math_start, "([{|")) splice(s, s->cur.len, 0, "\n", 0);
		else splice(s, s->cur.len, 0, "; ", S_MATH);
	} else if (p && !strcmp(p->tag, "mtr") && p->kids && !ends_with(s, s->math_start, " \n")) splice(s, s->cur.len, 0, " ", S_MATH);
	else if (!strcmp(f->tag, "msqrt")) splice(s, s->cur.len, 0, "√", S_MATH);
	else if (!strcmp(f->tag, "mspace") && s->cur.len > s->math_start && !ends_with(s, s->math_start, " (\n")) splice(s, s->cur.len, 0, " ", S_MATH);
	else if (!strcmp(f->tag, "mfenced")) {
		sbuf o;
		sb_init(&o);
		get_attr(attrs, alen, "open", &o);
		splice(s, s->cur.len, 0, o.len ? o.s : "(", S_MATH);
		sb_free(&o);
	}
	f->start = s->cur.len;
}

static bool is_heading(const char* n);

static void math_close(hp* s, const char* name)
{
	if (s->skip) { s->skip--; return; }
	if (s->mover) { s->mover--; return; }
	int i = s->mdepth - 1;
	while (i >= 0 && strcmp(s->mf[i].tag, name)) i--;
	if (i < 0) return;
	while (s->mdepth > i) {
		mframe* f = &s->mf[s->mdepth - 1];
		if (math_token(f->tag)) math_token_end(s, f);
		else if (!strcmp(f->tag, "msqrt")) math_group(s, f);
		else if (!strcmp(f->tag, "mfenced")) splice(s, s->cur.len, 0, ")", S_MATH), f->tokens = 1;
		s->mdepth--;
		if (s->mdepth) math_child(s, &s->mf[s->mdepth - 1], f);
	}
	if (s->mdepth) return;
	s->math = false;
	while (s->cur.len > s->math_start && s->cur.s[s->cur.len - 1] == ' ') s->cur.s[--s->cur.len] = '\0';
	if (s->math_block) {
		flush(s);
		s->math_block = false;
	}
}

static void math_begin(hp* s, const char* attrs, size_t alen)
{
	sbuf d;
	sb_init(&d);
	get_attr(attrs, alen, "display", &d);
	bool block = d.len && !strcasecmp(d.s, "block") && !s->heading && !s->in_caption;
	sb_free(&d);
	put_marker(s);
	if (block) {
		flush(s);
		s->math_block = true;
	}
	note_path(s);
	if (s->space_pending && s->cur.len && s->cur.s[s->cur.len - 1] != '\n') push_byte(s, ' ', 0, s->space_raw);
	s->space_pending = false;
	s->math          = true;
	s->math_gap      = false;
	s->mdepth = s->mover = 0;
	s->math_start        = s->cur.len;
	math_open(s, "math", attrs, alen, false);
}

/* A formula that isn't closed ends where the paragraph does */
static bool in_math(hp* s, const char* name)
{
	if (s->math && !s->skip && (is_tag(name, BLOCK_TAGS) || is_heading(name))) math_close(s, "math");
	return s->math;
}

static void open_tag(hp* s, const char* name, const char* attrs, size_t alen, bool self_closing)
{
	if (in_math(s, name)) {
		math_open(s, name, attrs, alen, self_closing);
		if (self_closing) math_close(s, name);
		return;
	}
	if (is_tag(name, SKIP_TAGS)) {
		if (!self_closing) s->skip++;
		return;
	}
	if (s->skip) return;
	if (!strcmp(name, "math")) {
		if (!self_closing) math_begin(s, attrs, alen);
		return;
	}
	bool is_void = is_tag(name, VOID_TAGS);

	if (is_heading(name)) {
		flush(s);
		s->heading = name[1] - '0';
	} else if (!strcmp(name, "br")) {
		note_path(s);
		push_byte(s, '\n', 0, s->raw);
		s->space_pending = false;
	} else if (!strcmp(name, "hr")) {
		flush(s);
		doc_add(s->d, B_HR, 0, "", 0)->cell = s->cell;
	} else if (!strcmp(name, "pre")) {
		flush(s);
		s->pre++;
	} else if (!strcmp(name, "blockquote")) {
		flush(s);
		s->quote++;
	} else if (is_any(name, "ul", "ol", NULL)) {
		flush(s);
		if (s->list < 7) {
			s->list++;
			s->ol[s->list]     = !strcmp(name, "ol");
			s->ol_num[s->list] = 0;
		}
	} else if (!strcmp(name, "li")) {
		flush(s);
		s->in_li = true;
	} else if (is_any(name, "figcaption", "caption", NULL)) {
		flush(s);
		s->in_caption = true;
	} else if (!strcmp(name, "img")) {
		sbuf src, alt;
		sb_init(&src);
		sb_init(&alt);
		get_attr(attrs, alen, "src", &src);
		if (!src.len) get_attr(attrs, alen, "data-src", &src);
		get_attr(attrs, alen, "alt", &alt);
		if (src.len && strncmp(src.s, "data:", 5)) {
			flush(s);
			block* b = doc_add(s->d, B_IMG, 0, alt.s ? alt.s : "", alt.len);
			b->src   = strdup(src.s);
			b->cell  = s->cell;
		} else if (alt.len) {
			flush(s);
			synth(s, "[Image: ");
			synth(s, alt.s);
			synth(s, "]");
			bool was      = s->in_caption;
			s->in_caption = true;
			flush(s);
			s->in_caption = was;
		}
		sb_free(&src);
		sb_free(&alt);
	} else if (is_any(name, "td", "th", NULL)) {
		cell_open(s, !strcmp(name, "th"), attrs, alen);
	} else if (!strcmp(name, "table")) {
		table_open(s);
	} else if (!strcmp(name, "tr")) {
		flush(s);
		if (cur_table(s)) cur_table(s)->row++, cur_table(s)->col = 0;
	} else if (is_any(name, "sup", "sub", NULL)) {
		s->sup_at = s->cur.len + (s->space_pending && s->cur.len);
	} else if (is_any(name, "b", "strong", NULL)) {
		s->bold++;
	} else if (is_any(name, "i", "em", "cite")) {
		s->italic++;
	} else if (is_any(name, "code", "kbd", "samp")) {
		s->mono++;
	} else if (!strcmp(name, "a")) {
		s->link++;
		s->link_id = add_link(s->d, attrs, alen);
	} else if (is_tag(name, BLOCK_TAGS)) {
		flush(s);
	}

	if (!is_void && !self_closing) dom_open(s, name);

	if (!strcmp(name, "li")) {
		if (s->list && s->ol[s->list]) snprintf(s->marker, sizeof(s->marker), "%d. ", ++s->ol_num[s->list]);
		else snprintf(s->marker, sizeof(s->marker), "\xE2\x80\xA2 ");
	}
}

static void close_tag(hp* s, const char* name)
{
	if (in_math(s, name)) { math_close(s, name); return; }
	if (is_tag(name, SKIP_TAGS)) {
		if (s->skip) s->skip--;
		return;
	}
	if (s->skip) return;
	if (is_heading(name)) {
		flush(s);
		s->heading = 0;
	} else if (!strcmp(name, "pre")) {
		flush(s);
		if (s->pre) s->pre--;
	} else if (!strcmp(name, "blockquote")) {
		flush(s);
		if (s->quote) s->quote--;
	} else if (is_any(name, "ul", "ol", NULL)) {
		flush(s);
		if (s->list) s->list--;
		s->in_li = false;
	} else if (!strcmp(name, "li")) {
		flush(s);
		s->in_li     = false;
		s->marker[0] = '\0';
	} else if (is_any(name, "figcaption", "caption", NULL)) {
		flush(s);
		s->in_caption = false;
	} else if (is_any(name, "td", "th", NULL)) {
		flush(s);
		memset(&s->cell, 0, sizeof(s->cell));
	} else if (!strcmp(name, "table")) {
		flush(s);
		memset(&s->cell, 0, sizeof(s->cell));
		if (s->tables) s->tables--;
	} else if (is_any(name, "sup", "sub", NULL)) { /* 10² isn't 102; words stay as they are */
		if (s->sup_at && s->sup_at < s->cur.len && !s->pre) raise_text(s, s->sup_at, !strcmp(name, "sup"));
		s->sup_at = 0;
	} else if (is_any(name, "b", "strong", NULL)) {
		if (s->bold) s->bold--;
	} else if (is_any(name, "i", "em", "cite")) {
		if (s->italic) s->italic--;
	} else if (is_any(name, "code", "kbd", "samp")) {
		if (s->mono) s->mono--;
	} else if (!strcmp(name, "a")) {
		if (s->link) s->link--;
	} else if (is_tag(name, BLOCK_TAGS)) {
		flush(s);
	}
	dom_close(s, name);
}

typedef void (*tag_cb)(void* u, bool closing, const char* name, const char* attrs, size_t alen, bool sc);
typedef void (*text_cb)(void* u, const char* t, size_t n);

/* Shared tokenizer */
static void tokenize(const char* html, tag_cb on_tag, text_cb on_text, void* u)
{
	const char* p = html;
	while (*p) {
		if (*p == '<') {
			if (!strncmp(p, "<!--", 4)) {
				const char* e = strstr(p + 4, "-->");
				p             = e ? e + 3 : p + strlen(p);
				continue;
			}
			if (p[1] == '!' || p[1] == '?') {
				const char* e = strchr(p, '>');
				p             = e ? e + 1 : p + strlen(p);
				continue;
			}
			bool        closing = p[1] == '/';
			const char* n       = p + 1 + closing;
			if (!isalpha((unsigned char) *n)) {
				on_text(u, p, 1);
				p++;
				continue;
			}
			char   name[16];
			size_t nl = 0;
			while (isalnum((unsigned char) n[nl]) || n[nl] == '-' || n[nl] == ':') {
				if (nl < sizeof(name) - 1) name[nl] = (char) tolower((unsigned char) n[nl]);
				nl++;
			}
			name[nl < sizeof(name) ? nl : sizeof(name) - 1] = '\0';
			const char* e = n + nl;
			char        q = 0;
			while (*e && (q || *e != '>')) {
				if (q) { if (*e == q) q = 0; }
				else if (*e == '"' || *e == '\'') q = *e;
				e++;
			}
			const char* attrs = n + nl;
			size_t      alen  = (size_t) (e - attrs);
			bool        sc    = alen && attrs[alen - 1] == '/';
			on_tag(u, closing, name, attrs, alen, sc);
			if (!closing && !sc && (!strcmp(name, "script") || !strcmp(name, "style"))) {
				char end[24];
				snprintf(end, sizeof(end), "</%s", name);
				const char* c = e;
				while (*c && strncasecmp(c, end, strlen(end))) c++;
				e = c;
				if (*c) {
					on_tag(u, true, name, "", 0, false);
					e = strchr(c, '>');
					if (!e) e = c + strlen(c) - 1;
				}
			}
			p = *e ? e + 1 : e;
		} else {
			const char* q = p;
			while (*q && *q != '<') q++;
			on_text(u, p, (size_t) (q - p));
			p = q;
		}
	}
}

static void hp_tag(void* u, bool closing, const char* name, const char* attrs, size_t alen, bool sc)
{
	if (closing) close_tag(u, name);
	else open_tag(u, name, attrs, alen, sc);
}

/* Characters with nothing to show, or only when a line breaks there: soft hyphen, zero-width space
 * and joiners, word joiner, BOM. The font would draw some of them (a "-" in the middle of a word).
 * They still count as a character for highlight offsets. Returns the length, 0 if it isn't one. */
static size_t invisible(const char* t, const char* e)
{
	if (e - t >= 2 && !memcmp(t, "\xC2\xAD", 2)) return 2;
	if (e - t >= 3 && (!memcmp(t, "\xE2\x80\x8B", 3) || !memcmp(t, "\xE2\x80\x8C", 3) || !memcmp(t, "\xE2\x80\x8D", 3) ||
	                   !memcmp(t, "\xE2\x81\xA0", 3) || !memcmp(t, "\xEF\xBB\xBF", 3)))
		return 3;
	return 0;
}

static void hp_text(void* u, const char* t, size_t n)
{
	hp*         s = u;
	const char* e = t + n;
	while (t < e) {
		size_t w = 0;
		while (t + w < e && t[w] > ' ' && t[w] < 0x7F && t[w] != '&') w++;
		if (w) {
			text_word(s, t, w);
			t += w;
			continue;
		}
		size_t inv = invisible(t, e);
		if (inv) {
			s->raw++;
			t += inv;
		} else if (*t == '&') {
			sbuf   tmp;
			sb_init(&tmp);
			size_t k = decode_entity(t + 1, &tmp);
			if (k && t + 1 + k <= e) {
				if (tmp.len && !invisible(tmp.s, tmp.s + tmp.len)) text_str(s, tmp.s);
				else s->raw++;
				t += k + 1;
			} else {
				text_char(s, *t++);
			}
			sb_free(&tmp);
		} else {
			text_char(s, *t++);
		}
	}
}

int html_to_doc(const char* html, doc* out)
{
	hp* s = calloc(1, sizeof(hp));
	if (!s) return -1;
	s->d = out;
	sb_init(&s->cur);
	tokenize(html, hp_tag, hp_text, s);
	flush(s);
	sb_free(&s->cur);
	free(s->fl);
	free(s->rw);
	free(s->ln);
	free(s);
	return 0;
}

typedef struct {
	void (*cb)(void*, const char*);
	void* u;
} img_scan;

static void img_tag(void* u, bool closing, const char* name, const char* attrs, size_t alen, bool sc)
{
	(void) sc;
	if (closing || strcmp(name, "img")) return;
	img_scan* s = u;
	sbuf      src;
	sb_init(&src);
	get_attr(attrs, alen, "src", &src);
	if (!src.len) get_attr(attrs, alen, "data-src", &src);
	if (src.len && strncmp(src.s, "data:", 5)) s->cb(s->u, src.s);
	sb_free(&src);
}

static void img_text(void* u, const char* t, size_t n) { (void) u; (void) t; (void) n; }

void html_each_image(const char* html, void (*cb)(void* u, const char* src), void* u)
{
	img_scan s = { cb, u };
	tokenize(html, img_tag, img_text, &s);
}

void html_image_name(const char* src, char* out, size_t n)
{
	uint64_t h = 1469598103934665603ULL;
	for (const char* p = src; *p; p++) h = (h ^ (unsigned char) *p) * 1099511628211ULL;
	const char* ext = "img";
	const char* q   = strchr(src, '?');
	size_t      L   = q ? (size_t) (q - src) : strlen(src);
	for (size_t i = L; i > 0 && i + 6 > L; i--) {
		if (src[i - 1] == '.') {
			static char e[8];
			size_t      el = L - i;
			if (el && el < sizeof(e)) {
				memcpy(e, src + i, el);
				e[el] = 0;
				lower(e);
				if (!strcmp(e, "jpg") || !strcmp(e, "jpeg") || !strcmp(e, "png") || !strcmp(e, "gif") ||
				    !strcmp(e, "webp") || !strcmp(e, "bmp"))
					ext = e;
			}
			break;
		}
	}
	snprintf(out, n, "%016llx.%s", (unsigned long long) h, ext);
}
