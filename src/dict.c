#include "dict.h"

#include "json.h"

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define DICTS 16
#define CANDS 12
#define HITS 8                     /* entries shown from one dictionary */
#define ENTRY_MAX (64 * 1024)      /* no more than this of one entry */
#define UNPACK_MAX (64u << 20)     /* of a file that has to be unpacked whole */

/* ---- inflate (RFC 1951) ---- */

typedef struct {
	const unsigned char* in;
	size_t               n, pos;
	uint32_t             buf;
	int                  cnt;
	bool                 end; /* ran out of input */
} bits;

static int get(bits* b, int need)
{
	while (b->cnt < need) {
		if (b->pos >= b->n) { b->end = true; return 0; }
		b->buf |= (uint32_t) b->in[b->pos++] << b->cnt;
		b->cnt += 8;
	}
	int v = (int) (b->buf & ((1u << need) - 1));
	b->buf >>= need;
	b->cnt -= need;
	return v;
}

typedef struct {
	uint16_t count[16], sym[288];
} huff;

static bool build(huff* h, const uint8_t* len, int n)
{
	uint16_t at[16];
	int      left = 1;
	memset(h->count, 0, sizeof(h->count));
	for (int i = 0; i < n; i++) h->count[len[i]]++;
	h->count[0] = 0;
	for (int i = 1; i < 16; i++) {
		left = left * 2 - h->count[i];
		if (left < 0) return false; /* more codes than fit */
	}
	at[1] = 0;
	for (int i = 1; i < 15; i++) at[i + 1] = (uint16_t) (at[i] + h->count[i]);
	for (int i = 0; i < n; i++)
		if (len[i]) h->sym[at[len[i]]++] = (uint16_t) i;
	return true;
}

static int decode(bits* b, const huff* h)
{
	int code = 0, first = 0, at = 0;
	for (int l = 1; l < 16; l++) {
		code |= get(b, 1);
		if (b->end) return -1;
		int c = h->count[l];
		if (code - c < first) return h->sym[at + (code - first)];
		at += c;
		first = (first + c) << 1;
		code <<= 1;
	}
	return -1;
}

long dict_inflate(const unsigned char* in, size_t n, unsigned char* out, size_t cap)
{
	static const uint16_t LBASE[] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
	static const uint8_t  LEXT[]  = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
	static const uint16_t DBASE[] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
	static const uint8_t  DEXT[]  = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
	static const uint8_t  ORDER[] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
	bits   b = { .in = in, .n = n };
	size_t o = 0;
	for (bool last = false; !last;) {
		last     = get(&b, 1);
		int kind = get(&b, 2);
		if (b.end) return (long) o; /* a piece of a .dz ends here, not with a last block */
		if (kind == 0) {
			b.buf = 0;
			b.cnt = 0;
			if (b.pos + 4 > n) return -1;
			size_t len = in[b.pos] | (size_t) in[b.pos + 1] << 8;
			if ((len ^ (in[b.pos + 2] | (size_t) in[b.pos + 3] << 8)) != 0xFFFF) return -1;
			b.pos += 4;
			if (len > n - b.pos || len > cap - o) return -1;
			memcpy(out + o, in + b.pos, len);
			b.pos += len;
			o += len;
			continue;
		}
		if (kind == 3) return -1;
		uint8_t len[320] = { 0 };
		huff    L, D;
		if (kind == 1) {
			for (int i = 0; i < 288; i++) len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
			build(&L, len, 288);
			for (int i = 0; i < 30; i++) len[i] = 5;
			build(&D, len, 30);
		} else {
			int nl = get(&b, 5) + 257, nd = get(&b, 5) + 1, nc = get(&b, 4) + 4;
			if (nl > 286 || nd > 30) return -1;
			for (int i = 0; i < nc; i++) len[ORDER[i]] = (uint8_t) get(&b, 3);
			if (!build(&L, len, 19)) return -1;
			memset(len, 0, sizeof(len));
			for (int i = 0; i < nl + nd;) {
				int s = decode(&b, &L);
				if (s < 0) return -1;
				if (s < 16) { len[i++] = (uint8_t) s; continue; }
				if (s == 16 && !i) return -1;
				uint8_t v = s == 16 ? len[i - 1] : 0;
				int     r = s == 16 ? 3 + get(&b, 2) : s == 17 ? 3 + get(&b, 3) : 11 + get(&b, 7);
				if (i + r > nl + nd) return -1;
				while (r--) len[i++] = v;
			}
			if (!build(&L, len, nl) || !build(&D, len + nl, nd)) return -1;
		}
		for (;;) {
			int s = decode(&b, &L);
			if (s < 0) return -1;
			if (s == 256) break;
			if (s < 256) {
				if (o >= cap) return -1;
				out[o++] = (unsigned char) s;
				continue;
			}
			if (s > 285) return -1;
			size_t l = LBASE[s - 257] + (size_t) get(&b, LEXT[s - 257]);
			int    d = decode(&b, &D);
			if (d < 0 || d > 29) return -1;
			size_t dist = DBASE[d] + (size_t) get(&b, DEXT[d]);
			if (b.end || dist > o || l > cap - o) return -1;
			for (; l; l--, o++) out[o] = out[o - dist];
		}
	}
	return (long) o;
}

/* ---- files ---- */

typedef struct {
	unsigned char* p;
	size_t         n;
	bool           mapped;
} blob;

static bool blob_map(blob* b, const char* path)
{
	struct stat sb;
	int         fd = open(path, O_RDONLY | O_CLOEXEC);
	b->p           = NULL;
	if (fd < 0) return false;
	if (!fstat(fd, &sb) && sb.st_size > 0) {
		void* m = mmap(NULL, (size_t) sb.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
		if (m != MAP_FAILED) { b->p = m; b->n = (size_t) sb.st_size; b->mapped = true; }
	}
	close(fd);
	return b->p != NULL;
}

static void blob_free(blob* b)
{
	if (b->p && b->mapped) munmap(b->p, b->n);
	else free(b->p);
	b->p = NULL;
}

static uint32_t le(const unsigned char* p, int n)
{
	uint32_t v = 0;
	while (n--) v = v << 8 | p[n];
	return v;
}

static uint32_t be32(const unsigned char* p) { return (uint32_t) p[0] << 24 | (uint32_t) p[1] << 16 | (uint32_t) p[2] << 8 | p[3]; }

/* Where the data starts in a .gz, 0 if it isn't one. ra: dictzip's table of pieces, NULL without. */
static size_t gz_start(const blob* z, const unsigned char** ra, size_t* nra)
{
	const unsigned char* p = z->p;
	size_t               i = 10;
	*ra = NULL;
	if (z->n < 20 || p[0] != 0x1F || p[1] != 0x8B || p[2] != 8) return 0;
	if (p[3] & 4) {
		size_t end = i + 2 + le(p + i, 2);
		if (end >= z->n) return 0;
		for (i += 2; i + 4 <= end;) {
			size_t len = le(p + i + 2, 2);
			if (i + 4 + len > end) break;
			if (p[i] == 'R' && p[i + 1] == 'A' && len >= 6) { *ra = p + i + 4; *nra = len; }
			i += 4 + len;
		}
		i = end;
	}
	for (int f = 8; f <= 16; f *= 2) { /* name, comment */
		if (!(p[3] & f)) continue;
		while (i < z->n && p[i]) i++;
		i++;
	}
	if (p[3] & 2) i += 2;
	return i + 8 < z->n ? i : 0;
}

static bool unpack(blob* b)
{
	const unsigned char* ra;
	size_t               nra, at = gz_start(b, &ra, &nra), size = b->n > 4 ? le(b->p + b->n - 4, 4) : 0;
	if (!at || !size || size > UNPACK_MAX) return false;
	unsigned char* out = malloc(size);
	if (!out) return false;
	if (dict_inflate(b->p + at, b->n - at, out, size) != (long) size) { free(out); return false; }
	blob_free(b);
	b->p      = out;
	b->n      = size;
	b->mapped = false;
	return true;
}

/* size bytes at off of the unpacked .dict; NULL if they aren't there */
static char* dict_read(blob* z, uint64_t off, size_t size)
{
	const unsigned char* ra;
	size_t               nra, at = gz_start(z, &ra, &nra);
	if (size > ENTRY_MAX) size = ENTRY_MAX;
	if (at && !ra) {
		if (!unpack(z)) return NULL;
		at = 0;
	}
	char* out = malloc(size + 1);
	if (!out) return NULL;
	out[size] = '\0';
	if (!at) {
		if (off > z->n || size > z->n - off) { free(out); return NULL; }
		memcpy(out, z->p + off, size);
		return out;
	}
	size_t         chunk = le(ra + 2, 2), n = le(ra + 4, 2), got = 0;
	unsigned char* buf = chunk ? malloc(chunk) : NULL;
	if (!buf || 6 + n * 2 > nra) { free(buf); free(out); return NULL; }
	for (size_t i = 0; i < n && got < size; i++) {
		size_t len = le(ra + 6 + i * 2, 2);
		if (len > z->n - at) break;
		if ((i + 1) * (uint64_t) chunk > off) {
			long   have = dict_inflate(z->p + at, len, buf, chunk);
			size_t from = got ? 0 : (size_t) (off - i * (uint64_t) chunk);
			if (have < 0 || from >= (size_t) have) break;
			size_t k = (size_t) have - from < size - got ? (size_t) have - from : size - got;
			memcpy(out + got, buf + from, k);
			got += k;
		}
		at += len;
	}
	free(buf);
	if (got < size) { free(out); return NULL; }
	return out;
}

/* ---- the word ---- */

typedef struct {
	char w[CANDS][80]; /* best first */
	int  n;
} cands;

/* Lower case, for the letters words are likely to have */
static void lower(char* t)
{
	for (unsigned char* p = (unsigned char*) t; *p; p++) {
		if (*p >= 'A' && *p <= 'Z') *p += 32;
		else if (*p == 0xC3 && p[1] >= 0x80 && p[1] <= 0x9E && p[1] != 0x97) *++p += 32; /* À-Þ */
		else if (*p == 0xD0 && p[1] >= 0x90 && p[1] <= 0x9F) *++p += 32;                /* А-П */
		else if (*p == 0xD0 && p[1] >= 0xA0 && p[1] <= 0xAF) { *p = 0xD1; *++p -= 32; }  /* Р-Я */
		else if (*p == 0xD0 && p[1] == 0x81) { *p = 0xD1; *++p = 0x91; }                /* Ё */
	}
}

static void cand(cands* c, const char* w, size_t n, const char* add)
{
	char t[80];
	if (n < 2 || n + strlen(add) >= sizeof(t) || c->n == CANDS) return;
	snprintf(t, sizeof(t), "%.*s%s", (int) n, w, add);
	for (int i = 0; i < c->n; i++)
		if (!strcmp(c->w[i], t)) return;
	strcpy(c->w[c->n++], t);
}

static bool ends(const char* w, size_t n, const char* e)
{
	size_t k = strlen(e);
	return n > k + 1 && !strcmp(w + n - k, e);
}

static bool word_byte(unsigned char c) { return c >= 0x80 || isalnum(c); }

static bool find_cands(const char* text, cands* c)
{
	char   w[80];
	size_t n = 0;
	c->n     = 0;
	for (const char* p = text; *p; p++) { /* ’ and line breaks as dictionaries write them */
		if (n + 1 >= sizeof(w)) return false;
		if (!strncmp(p, "\xE2\x80\x99", 3)) { w[n++] = '\''; p += 2; }
		else if (!strncmp(p, "\xE2\x80", 2) && p[2]) p += 2; /* quotes, dashes */
		else if (!strncmp(p, "\xC2\xAB", 2) || !strncmp(p, "\xC2\xBB", 2)) p++;
		else w[n++] = *p == '\n' ? ' ' : *p;
	}
	while (n && !word_byte((unsigned char) w[n - 1])) n--;
	w[n]    = '\0';
	char* s = w;
	while (*s && !word_byte((unsigned char) *s)) s++;
	n = strlen(s);
	if (!n) return false;
	lower(s);
	if (n == 1) { strcpy(c->w[c->n++], s); return true; }
	cand(c, s, n, "");
	if (ends(s, n, "'s")) { s[n -= 2] = '\0'; cand(c, s, n, ""); }
	if (ends(s, n, "ies") || ends(s, n, "ied")) cand(c, s, n - 3, "y");
	if (ends(s, n, "s") && !ends(s, n, "ss")) cand(c, s, n - 1, "");
	if (ends(s, n, "es")) cand(c, s, n - 2, "");
	static const char* const E[] = { "ed", "ing", "er", "est" };
	for (int i = 0; i < 4; i++) {
		if (!ends(s, n, E[i])) continue;
		size_t k = n - strlen(E[i]);
		if (k > 2 && s[k - 1] == s[k - 2]) cand(c, s, k - 1, ""); /* stopped, running */
		cand(c, s, k, "e");
		cand(c, s, k, "");
	}
	if (ends(s, n, "ly")) cand(c, s, n - 2, "");
	return true;
}

static int rank(const cands* c, const char* w, size_t n)
{
	for (int i = 0; i < c->n; i++) {
		if ((unsigned char) c->w[i][0] < 0x80 && tolower((unsigned char) *w) != c->w[i][0]) continue;
		char t[80];
		if (n >= sizeof(t)) return -1;
		memcpy(t, w, n);
		t[n] = '\0';
		lower(t);
		for (int k = i; k < c->n; k++)
			if (!strcmp(t, c->w[k])) return k;
		return -1;
	}
	return -1;
}

/* ---- one dictionary ---- */

typedef struct {
	char     word[80];
	uint64_t off;
	uint32_t size;
} entry;

typedef struct {
	int   best, n;
	entry v[HITS];
} hits;

/* The entry at i of the .idx; returns where the next one starts, 0 at the end */
static size_t idx_next(const blob* x, size_t i, int offbytes, size_t* nw)
{
	const unsigned char* z = i < x->n ? memchr(x->p + i, 0, x->n - i) : NULL;
	if (!z) return 0;
	*nw = (size_t) (z - x->p) - i;
	size_t e = (size_t) (z - x->p) + 1 + (size_t) offbytes + 4;
	return e <= x->n ? e : 0;
}

static void add_hit(hits* h, int r, const char* w, size_t nw, const unsigned char* at, int offbytes)
{
	if (r < h->best) { h->best = r; h->n = 0; }
	if (r > h->best || h->n == HITS) return;
	entry e;
	snprintf(e.word, sizeof(e.word), "%.*s", (int) (nw < 79 ? nw : 79), w);
	e.off  = offbytes == 8 ? (uint64_t) be32(at) << 32 | be32(at + 4) : be32(at);
	e.size = be32(at + offbytes);
	for (int i = 0; i < h->n; i++)
		if (h->v[i].off == e.off) return;
	h->v[h->n++] = e;
}

static void put_text(sbuf* b, const char* t, size_t n)
{
	sb_puts(b, "<p>");
	for (size_t i = 0; i < n && t[i]; i++) {
		if (t[i] == '&') sb_puts(b, "&amp;");
		else if (t[i] == '<') sb_puts(b, "&lt;");
		else if (t[i] == '\n') sb_puts(b, "<br>");
		else sb_putc(b, t[i]);
	}
	sb_puts(b, "</p>");
}

/* One field of an entry: plain text, or markup we can read. Sounds and pictures are left out. */
static void put_field(sbuf* b, char type, const char* t, size_t n)
{
	if (strchr("mltykwn", type)) put_text(b, t, n);
	else if (type == 'h') { sb_puts(b, "<div>"); sb_putn(b, t, strnlen(t, n)); sb_puts(b, "</div>"); }
	else if (type == 'x' || type == 'g') { /* XDXF, Pango: tags as in HTML, but line breaks count */
		sb_puts(b, "<div>");
		for (size_t i = 0; i < n && t[i]; i++)
			if (t[i] == '\n') sb_puts(b, "<br>");
			else sb_putc(b, t[i]);
		sb_puts(b, "</div>");
	}
}

static void put_entry(sbuf* b, const char* t, size_t n, const char* types)
{
	for (size_t i = 0; i < n || (types && *types);) {
		char type;
		bool last = false;
		if (types) {
			if (!*types) break;
			type = *types++;
			last = !*types; /* the last one has no end mark */
		} else type = t[i++];
		size_t len;
		if (isupper((unsigned char) type) && !last) {
			if (n - i < 4) break;
			len = be32((const unsigned char*) t + i);
			i += 4;
			if (len > n - i) break;
		} else if (last) len = n - i;
		else len = strnlen(t + i, n - i);
		put_field(b, type, t + i, len);
		i += len + (islower((unsigned char) type) != 0);
		if (i > n) i = n;
		if (last) break;
	}
}

static void ifo_value(const char* ifo, const char* key, char* out, size_t n)
{
	size_t k = strlen(key);
	out[0]   = '\0';
	for (const char* l = ifo; l; l = strchr(l, '\n'), l = l ? l + 1 : NULL)
		if (!strncmp(l, key, k) && l[k] == '=') {
			snprintf(out, n, "%.*s", (int) strcspn(l + k + 1, "\r\n"), l + k + 1);
			return;
		}
}

static void look_up(const char* ifo_path, const cands* c, sbuf* out)
{
	char  base[1100], p[1200], name[120], types[32], bits64[8];
	char* ifo = read_file(ifo_path, NULL);
	if (!ifo) return;
	ifo_value(ifo, "bookname", name, sizeof(name));
	ifo_value(ifo, "sametypesequence", types, sizeof(types));
	ifo_value(ifo, "idxoffsetbits", bits64, sizeof(bits64));
	free(ifo);
	int  ob  = !strcmp(bits64, "64") ? 8 : 4;
	blob idx = { 0 }, syn = { 0 }, dict = { 0 };
	hits h   = { .best = CANDS };
	snprintf(base, sizeof(base), "%.*s", (int) strlen(ifo_path) - 4, ifo_path);
	snprintf(p, sizeof(p), "%s.idx", base);
	if (!blob_map(&idx, p)) {
		snprintf(p, sizeof(p), "%s.idx.gz", base);
		if (!blob_map(&idx, p)) return;
		if (!unpack(&idx)) { blob_free(&idx); return; }
	}
	snprintf(p, sizeof(p), "%s.dict", base);
	if (!blob_map(&dict, p)) {
		snprintf(p, sizeof(p), "%s.dict.dz", base);
		if (!blob_map(&dict, p)) { blob_free(&idx); return; }
	}
	size_t nw = 0;
	for (size_t i = 0, next; (next = idx_next(&idx, i, ob, &nw)); i = next) {
		int r = rank(c, (const char*) idx.p + i, nw);
		if (r >= 0) add_hit(&h, r, (const char*) idx.p + i, nw, idx.p + i + nw + 1, ob);
	}
	snprintf(p, sizeof(p), "%s.syn", base);
	if (blob_map(&syn, p)) { /* other forms: word, then which entry it belongs to */
		uint32_t at[HITS];
		int      n = 0, best = h.best;
		for (size_t i = 0, next; (next = idx_next(&syn, i, 0, &nw)); i = next) {
			int r = rank(c, (const char*) syn.p + i, nw);
			if (r < 0 || r > best) continue;
			if (r < best) { best = r; n = 0; }
			if (n < HITS) at[n++] = be32(syn.p + i + nw + 1);
		}
		uint32_t k = 0;
		for (size_t i = 0, next; n && (next = idx_next(&idx, i, ob, &nw)); i = next, k++)
			for (int j = 0; j < n; j++)
				if (at[j] == k) { add_hit(&h, best, (const char*) idx.p + i, nw, idx.p + i + nw + 1, ob); break; }
		blob_free(&syn);
	}
	if (h.n) {
		sb_puts(out, "<h3>");
		put_text(out, name[0] ? name : "Dictionary", sizeof(name));
		sb_puts(out, "</h3>");
	}
	for (int i = 0; i < h.n; i++) {
		size_t n = h.v[i].size < ENTRY_MAX ? h.v[i].size : ENTRY_MAX;
		char*  t = dict_read(&dict, h.v[i].off, n);
		sb_puts(out, "<p><b>");
		sb_puts(out, h.v[i].word);
		sb_puts(out, "</b></p>");
		if (t) put_entry(out, t, n, types[0] ? types : NULL);
		else sb_puts(out, "<p>This entry can't be read.</p>");
		free(t);
	}
	blob_free(&idx);
	blob_free(&dict);
}

static int cmp_path(const void* a, const void* b) { return strcmp(*(char* const*) a, *(char* const*) b); }

static void find_dicts(const char* dir, int depth, char** v, int* n)
{
	DIR* d = opendir(dir);
	if (!d) return;
	struct dirent* e;
	while ((e = readdir(d)) && *n < DICTS) {
		if (e->d_name[0] == '.') continue;
		char   p[1100];
		size_t l = strlen(e->d_name);
		if (snprintf(p, sizeof(p), "%s/%s", dir, e->d_name) >= (int) sizeof(p)) continue;
		struct stat sb;
		if (stat(p, &sb)) continue;
		if (S_ISDIR(sb.st_mode)) { if (depth) find_dicts(p, depth - 1, v, n); }
		else if (l > 4 && !strcasecmp(e->d_name + l - 4, ".ifo")) v[(*n)++] = strdup(p);
	}
	closedir(d);
}

char* dict_define(const char* const* dirs, int ndirs, const char* word, int* found)
{
	char* v[DICTS];
	int   n = 0;
	sbuf  b;
	cands c;
	sb_init(&b);
	bool ok = find_cands(word, &c);
	for (int i = 0; i < ndirs; i++) {
		int from = n;
		if (dirs[i] && *dirs[i]) find_dicts(dirs[i], 2, v, &n);
		qsort(v + from, (size_t) (n - from), sizeof(char*), cmp_path);
	}
	for (int i = 0; i < n; i++) {
		if (ok) look_up(v[i], &c, &b);
		free(v[i]);
	}
	*found = n;
	if (!b.len) { sb_free(&b); return NULL; }
	return b.s;
}
