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
	free(d->v);
	memset(d, 0, sizeof(*d));
}

uint8_t block_flags_at(const block* b, size_t off)
{
	for (size_t i = 0; i < b->nruns; i++)
		if (off >= b->runs[i].start && off < b->runs[i].end) return b->runs[i].flags;
	return 0;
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

typedef struct {
	doc*       d;
	sbuf       cur;
	/* per-byte side tables for the block being collected */
	uint8_t*   fl;
	uint32_t*  rw;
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

	uint32_t   raw; /* global DOM text offset (UTF-16 units) */
	frame      st[MAX_DEPTH];
	int        depth, over; /* over: elements open beyond MAX_DEPTH, not in st */
	char       marker[20];  /* a list item's bullet or number, waiting for its first text */
} hp;

static block_type current_type(const hp* s)
{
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
	                  (s->link ? S_LINK : 0));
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

static void push_byte(hp* s, char c, uint8_t flags, uint32_t raw)
{
	if (s->cur.len + 1 >= s->cap) {
		s->cap = s->cap ? s->cap * 2 : 256;
		s->fl  = realloc(s->fl, s->cap);
		s->rw  = realloc(s->rw, s->cap * sizeof(uint32_t));
		if (!s->fl || !s->rw) abort();
	}
	s->fl[s->cur.len] = flags;
	s->rw[s->cur.len] = raw;
	sb_putc(&s->cur, c);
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
		b->raw  = malloc((b->len + 1) * sizeof(uint32_t));
		for (size_t i = 0; i < b->len; i++) b->raw[i] = s->rw[a + i] - s->cur_elem_raw;
		b->raw[b->len] = (len < s->cur.len ? s->rw[len] : s->space_pending ? s->space_raw : s->raw) - s->cur_elem_raw;
		/* compress flags into runs */
		for (size_t i = 0; i < b->len;) {
			uint8_t f = s->fl[a + i];
			size_t  j = i + 1;
			while (j < b->len && s->fl[a + j] == f) j++;
			if (f) {
				b->runs = realloc(b->runs, (b->nruns + 1) * sizeof(run));
				b->runs[b->nruns++] = (run){ (uint32_t) i, (uint32_t) j, f };
			}
			i = j;
		}
	}
	s->cur.len = 0;
	if (s->cur.s) s->cur.s[0] = '\0';
	s->space_pending = false;
	s->have_path     = false;
}

static int utf16_units(unsigned char lead)
{
	if ((lead & 0xC0) == 0x80) return 0; /* continuation */
	return (lead >= 0xF0) ? 2 : 1;
}

static void text_char(hp* s, char c)
{
	uint32_t raw_here = s->raw;
	s->raw += (uint32_t) utf16_units((unsigned char) c);
	if (s->skip) return;
	bool blank = c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f';
	if (s->marker[0] && !blank && !s->pre) { /* now, not at <li>: "<li><p>text" is one line, not two */
		char m[20];
		snprintf(m, sizeof(m), "%s", s->marker);
		s->marker[0]     = '\0';
		s->space_pending = false;
		uint32_t now     = s->raw;
		s->raw           = raw_here;
		synth(s, m);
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

static bool is_tag(const char* name, const char* const* list)
{
	for (; *list; list++)
		if (!strcasecmp(name, *list)) return true;
	return false;
}

static const char* const BLOCK_TAGS[] = { "p",       "div",   "section", "article", "header", "footer", "main",
	                                  "aside",   "figure", "table",   "tr",      "dl",     "dt",     "dd",
	                                  "details", "summary", "nav",    "address", "center", NULL };
static const char* const SKIP_TAGS[]  = { "script", "style", "noscript", "svg", "head", "iframe",
	                                  "button", "form",  "template", "math", "select", NULL };
static const char* const VOID_TAGS[]  = { "br", "hr", "img", "meta", "link", "input", "source", "wbr", "col", "area", "base", "track", NULL };
static const char* const ANCHOR_TAGS[] = { "p", "li", "h1", "h2", "h3", "h4", "h5", "h6", "blockquote", "pre",
	                                   "figcaption", "td", "th", "dt", "dd", "div", "section", "article", NULL };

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
	lower(f->tag);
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
	char t[16];
	snprintf(t, sizeof(t), "%s", name);
	lower(t);
	for (int i = s->depth - 1; i >= 0; i--) {
		if (!strcmp(s->st[i].tag, t)) {
			s->depth = i;
			return;
		}
	}
}

static bool is_heading(const char* n)
{
	return (n[0] == 'h' || n[0] == 'H') && n[1] >= '1' && n[1] <= '6' && !n[2];
}

static bool is_any(const char* n, const char* a, const char* b, const char* c)
{
	return !strcasecmp(n, a) || (b && !strcasecmp(n, b)) || (c && !strcasecmp(n, c));
}

static void open_tag(hp* s, const char* name, const char* attrs, size_t alen, bool self_closing)
{
	if (is_tag(name, SKIP_TAGS)) {
		if (!self_closing) s->skip++;
		return;
	}
	if (s->skip) return;
	bool is_void = is_tag(name, VOID_TAGS);

	if (is_heading(name)) {
		flush(s);
		s->heading = name[1] - '0';
	} else if (!strcasecmp(name, "br")) {
		note_path(s);
		push_byte(s, '\n', 0, s->raw);
		s->space_pending = false;
	} else if (!strcasecmp(name, "hr")) {
		flush(s);
		doc_add(s->d, B_HR, 0, "", 0);
	} else if (!strcasecmp(name, "pre")) {
		flush(s);
		s->pre++;
	} else if (!strcasecmp(name, "blockquote")) {
		flush(s);
		s->quote++;
	} else if (is_any(name, "ul", "ol", NULL)) {
		flush(s);
		if (s->list < 7) {
			s->list++;
			s->ol[s->list]     = !strcasecmp(name, "ol");
			s->ol_num[s->list] = 0;
		}
	} else if (!strcasecmp(name, "li")) {
		flush(s);
		s->in_li = true;
	} else if (!strcasecmp(name, "figcaption")) {
		flush(s);
		s->in_caption = true;
	} else if (!strcasecmp(name, "img")) {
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
		flush(s);
	} else if (is_any(name, "b", "strong", NULL)) {
		s->bold++;
	} else if (is_any(name, "i", "em", "cite")) {
		s->italic++;
	} else if (is_any(name, "code", "kbd", "samp")) {
		s->mono++;
	} else if (!strcasecmp(name, "a")) {
		s->link++;
	} else if (is_tag(name, BLOCK_TAGS)) {
		flush(s);
	}

	if (!is_void && !self_closing) dom_open(s, name);

	if (!strcasecmp(name, "li")) {
		if (s->list && s->ol[s->list]) snprintf(s->marker, sizeof(s->marker), "%d. ", ++s->ol_num[s->list]);
		else snprintf(s->marker, sizeof(s->marker), "\xE2\x80\xA2 ");
	}
}

static void close_tag(hp* s, const char* name)
{
	if (is_tag(name, SKIP_TAGS)) {
		if (s->skip) s->skip--;
		return;
	}
	if (s->skip) return;
	if (is_heading(name)) {
		flush(s);
		s->heading = 0;
	} else if (!strcasecmp(name, "pre")) {
		flush(s);
		if (s->pre) s->pre--;
	} else if (!strcasecmp(name, "blockquote")) {
		flush(s);
		if (s->quote) s->quote--;
	} else if (is_any(name, "ul", "ol", NULL)) {
		flush(s);
		if (s->list) s->list--;
		s->in_li = false;
	} else if (!strcasecmp(name, "li")) {
		flush(s);
		s->in_li     = false;
		s->marker[0] = '\0';
	} else if (!strcasecmp(name, "figcaption")) {
		flush(s);
		s->in_caption = false;
	} else if (is_any(name, "b", "strong", NULL)) {
		if (s->bold) s->bold--;
	} else if (is_any(name, "i", "em", "cite")) {
		if (s->italic) s->italic--;
	} else if (is_any(name, "code", "kbd", "samp")) {
		if (s->mono) s->mono--;
	} else if (!strcasecmp(name, "a")) {
		if (s->link) s->link--;
	} else if (is_tag(name, BLOCK_TAGS) || is_any(name, "td", "th", NULL)) {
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
				if (nl < sizeof(name) - 1) name[nl] = n[nl];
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
			if (!closing && !sc && (!strcasecmp(name, "script") || !strcasecmp(name, "style"))) {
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
	if (closing || strcasecmp(name, "img")) return;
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
