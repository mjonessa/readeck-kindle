#include "search.h"

#include "json.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
	char*     s;  /* folded text */
	uint32_t* at; /* where each byte of it comes from in the original */
	size_t    n, cap;
} folded;

static void reserve(folded* f, size_t n)
{
	if (f->n + n + 1 <= f->cap) return;
	if (!f->cap) f->cap = 1024;
	while (f->n + n + 1 > f->cap) f->cap *= 2;
	f->s  = realloc(f->s, f->cap);
	f->at = realloc(f->at, f->cap * sizeof(uint32_t));
	if (!f->s || !f->at) abort();
}

static void put(folded* f, const char* t, size_t from)
{
	for (; *t; t++) {
		reserve(f, 1);
		f->at[f->n]  = (uint32_t) from;
		f->s[f->n++] = *t;
		f->s[f->n]   = '\0';
	}
}

/* Latin letters without their accents, U+00C0 to U+017F ("?" stands for itself) */
static const char* const LATIN[0x180 - 0xC0] = {
	"a", "a", "a", "a", "a", "a", "ae", "c", "e", "e", "e", "e", "i", "i", "i", "i", "d", "n", "o", "o", "o", "o", "o", "?", "o", "u", "u", "u", "u", "y", "th", "ss",
	"a", "a", "a", "a", "a", "a", "ae", "c", "e", "e", "e", "e", "i", "i", "i", "i", "d", "n", "o", "o", "o", "o", "o", "?", "o", "u", "u", "u", "u", "y", "th", "y",
	"a", "a", "a", "a", "a", "a", "c", "c", "c", "c", "c", "c", "c", "c", "d", "d", "d", "d", "e", "e", "e", "e", "e", "e", "e", "e", "e", "e", "g", "g", "g", "g",
	"g", "g", "g", "g", "h", "h", "h", "h", "i", "i", "i", "i", "i", "i", "i", "i", "i", "i", "ij", "ij", "j", "j", "k", "k", "k", "l", "l", "l", "l", "l", "l", "l",
	"l", "l", "l", "n", "n", "n", "n", "n", "n", "n", "n", "n", "o", "o", "o", "o", "o", "o", "oe", "oe", "r", "r", "r", "r", "r", "r", "s", "s", "s", "s", "s", "s",
	"s", "s", "t", "t", "t", "t", "t", "t", "u", "u", "u", "u", "u", "u", "u", "u", "u", "u", "u", "u", "w", "w", "y", "y", "y", "z", "z", "z", "z", "z", "z", "s",
};

static void fold(folded* f, const char* t, size_t n)
{
	f->n = 0;
	put(f, " ", 0); /* so that there's always something, and a word can be looked for from its start */
	reserve(f, n);
	for (size_t i = 0; i < n;) {
		unsigned char c = (unsigned char) t[i];
		if (c && c < 0x80) { /* nearly all of it */
			reserve(f, 1);
			f->at[f->n]  = (uint32_t) i++;
			f->s[f->n++] = c >= 'A' && c <= 'Z' ? (char) (c + 32) : c == '\n' ? ' ' : (char) c;
			continue;
		}
		size_t        l = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
		if (l > n - i) l = n - i;
		uint32_t cp = l == 1 ? c : c & (0x7Fu >> l);
		for (size_t k = 1; k < l; k++) cp = (cp << 6) | ((unsigned char) t[i + k] & 0x3F);
		char out[8] = "";
		if (cp >= 'A' && cp <= 'Z') out[0] = (char) (cp + 32);
		else if (cp == '\n' || cp == 0xA0) out[0] = ' ';
		else if (cp >= 0xC0 && cp <= 0x17F && LATIN[cp - 0xC0][0] != '?') strcpy(out, LATIN[cp - 0xC0]);
		else if (cp >= 0x300 && cp <= 0x36F) { i += l; continue; } /* an accent of its own */
		else if (cp == 0x2018 || cp == 0x2019) out[0] = '\'';
		else if (cp == 0x2010 || cp == 0x2011) out[0] = '-';
		else if (cp == 0xB9 || cp == 0xB2 || cp == 0xB3) out[0] = cp == 0xB9 ? '1' : cp == 0xB2 ? '2' : '3';
		else if (cp == 0x2070 || (cp >= 0x2074 && cp <= 0x2079)) out[0] = (char) ('0' + (cp - 0x2070));
		else if (cp >= 0x2080 && cp <= 0x2089) out[0] = (char) ('0' + (cp - 0x2080));
		else {
			if ((cp >= 0x391 && cp <= 0x3A9) || (cp >= 0x410 && cp <= 0x42F)) cp += 32; /* Greek, Cyrillic */
			else if (cp >= 0x400 && cp <= 0x40F) cp += 80;
			else { memcpy(out, t + i, l); cp = 0; }
			if (cp) { out[0] = (char) (0xC0 | (cp >> 6)); out[1] = (char) (0x80 | (cp & 0x3F)); }
		}
		put(f, out, i);
		i += l;
	}
	f->s[f->n] = '\0';
}

static void fold_free(folded* f)
{
	free(f->s);
	free(f->at);
}

bool search_parse(const char* text, search_query* q)
{
	folded f = { 0 };
	memset(q, 0, sizeof(*q));
	fold(&f, text, strlen(text));
	for (char *save = NULL, *w = strtok_r(f.s, " \t\"", &save); w && q->n < SEARCH_WORDS; w = strtok_r(NULL, " \t\"", &save))
		if (strlen(w) < sizeof(q->w[0])) strcpy(q->w[q->n++], w);
	fold_free(&f);
	return q->n > 0;
}

/* The text around [a, b), cut at spaces */
static void snippet(const block* b, size_t from, size_t to, char* out, size_t n)
{
	size_t s = from > 60 ? from - 60 : 0, e = to + 110 < b->len ? to + 110 : b->len;
	while (s > 0 && s < from && b->text[s] != ' ') s++;
	while (e < b->len && e > to && b->text[e] != ' ') e--;
	while (s > 0 && s < b->len && ((unsigned char) b->text[s] & 0xC0) == 0x80) s++;
	while (e < b->len && e > s && ((unsigned char) b->text[e] & 0xC0) == 0x80) e--;
	while (s < e && b->text[s] == ' ') s++;
	size_t len = e - s;
	if (len > n - 8) { /* one very long word */
		len = n - 8;
		while (len && ((unsigned char) b->text[s + len] & 0xC0) == 0x80) len--;
	}
	size_t k = 0;
	if (s > 0) { memcpy(out, "\xE2\x80\xA6", 3); k = 3; }
	for (size_t i = 0; i < len; i++) out[k++] = b->text[s + i] == '\n' ? ' ' : b->text[s + i];
	if (e < b->len) { memcpy(out + k, "\xE2\x80\xA6", 3); k += 3; }
	out[k] = '\0';
}

static bool all_found(const bool* seen, int n)
{
	for (int i = 0; i < n; i++)
		if (!seen[i]) return false;
	return true;
}

static void look_in(folded* f, const char* t, const search_query* q, bool* seen)
{
	if (!t || !*t) return;
	fold(f, t, strlen(t));
	for (int i = 0; i < q->n; i++)
		if (!seen[i] && strstr(f->s, q->w[i])) seen[i] = true;
}

bool search_item(const rk_store* s, const rk_item* it, const search_query* q, char* snip, size_t n)
{
	bool   seen[SEARCH_WORDS] = { false };
	folded f                  = { 0 };
	snip[0]                   = '\0';
	look_in(&f, it->title, q, seen);
	look_in(&f, it->site, q, seen);
	look_in(&f, it->authors, q, seen);
	look_in(&f, it->note, q, seen);
	look_in(&f, it->url, q, seen);
	for (int i = 0; i < it->nlabels; i++) look_in(&f, it->labels[i], q, seen);

	rk_highlights hl;
	if (!hl_load(s, it->id, &hl)) {
		for (size_t i = 0; i < hl.n; i++)
			if (!hl.v[i].deleted) look_in(&f, hl.v[i].note, q, seen);
		hl_free(&hl);
	}
	char path[1200];
	store_article_path(s, it->id, path, sizeof(path));
	char* html = it->downloaded ? read_file(path, NULL) : NULL;
	doc   d    = { 0 };
	if (html) html_to_doc(html, &d);
	free(html);
	int best = 0; /* show the place that has most of the words */
	for (size_t i = 0; i < d.n; i++) {
		const block* b = &d.v[i];
		if (!b->len) continue;
		fold(&f, b->text, b->len);
		int    here  = 0;
		size_t first = 0, len = 0;
		for (int k = 0; k < q->n; k++) {
			const char* p = strstr(f.s, q->w[k]);
			if (!p) continue;
			seen[k] = true;
			if (!here++) { first = (size_t) (p - f.s); len = strlen(q->w[k]); }
		}
		if (here > best) {
			best = here;
			snippet(b, f.at[first], f.at[first + len - 1] + 1, snip, n);
		}
		if (best == q->n && all_found(seen, q->n)) break;
	}
	doc_free(&d);
	fold_free(&f);
	return all_found(seen, q->n);
}

size_t search_doc(const doc* d, const search_query* q, search_hit* out, size_t max)
{
	folded f = { 0 };
	size_t n = 0;
	for (size_t i = 0; i < d->n && n < max; i++) {
		const block* b = &d->v[i];
		if (!b->len) continue;
		fold(&f, b->text, b->len);
		for (size_t from = 0; from < f.n && n < max;) {
			const char* p   = NULL;
			size_t      len = 0;
			for (int k = 0; k < q->n; k++) {
				const char* h = strstr(f.s + from, q->w[k]);
				if (h && (!p || h < p)) { p = h; len = strlen(q->w[k]); }
			}
			if (!p) break;
			size_t at    = (size_t) (p - f.s);
			out[n].block = (uint32_t) i;
			out[n].off   = f.at[at];
			snippet(b, f.at[at], f.at[at + len - 1] + 1, out[n].snippet, sizeof(out[n].snippet));
			n++;
			from = at + len + 100; /* the snippet shows what's right after it */
		}
	}
	fold_free(&f);
	return n;
}
