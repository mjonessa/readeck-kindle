#include "json.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
	const char* p;
	int         depth;
} jp;

static jval* parse_value(jp* s);

static void skip_ws(jp* s)
{
	while (*s->p && isspace((unsigned char) *s->p))
		s->p++;
}

static jval* new_val(jtype t)
{
	jval* v = calloc(1, sizeof(*v));
	if (v)
		v->type = t;
	return v;
}

static void put_utf8(sbuf* b, uint32_t cp)
{
	if (cp < 0x80) {
		sb_putc(b, (char) cp);
	} else if (cp < 0x800) {
		sb_putc(b, (char) (0xC0 | (cp >> 6)));
		sb_putc(b, (char) (0x80 | (cp & 0x3F)));
	} else if (cp < 0x10000) {
		sb_putc(b, (char) (0xE0 | (cp >> 12)));
		sb_putc(b, (char) (0x80 | ((cp >> 6) & 0x3F)));
		sb_putc(b, (char) (0x80 | (cp & 0x3F)));
	} else {
		sb_putc(b, (char) (0xF0 | (cp >> 18)));
		sb_putc(b, (char) (0x80 | ((cp >> 12) & 0x3F)));
		sb_putc(b, (char) (0x80 | ((cp >> 6) & 0x3F)));
		sb_putc(b, (char) (0x80 | (cp & 0x3F)));
	}
}

static int hex4(const char* p, uint32_t* out)
{
	uint32_t v = 0;
	for (int i = 0; i < 4; i++) {
		char c = p[i];
		v <<= 4;
		if (c >= '0' && c <= '9')
			v |= (uint32_t) (c - '0');
		else if (c >= 'a' && c <= 'f')
			v |= (uint32_t) (c - 'a' + 10);
		else if (c >= 'A' && c <= 'F')
			v |= (uint32_t) (c - 'A' + 10);
		else
			return -1;
	}
	*out = v;
	return 0;
}

static char* parse_string_raw(jp* s)
{
	if (*s->p != '"')
		return NULL;
	s->p++;
	sbuf b;
	sb_init(&b);
	while (*s->p && *s->p != '"') {
		size_t n = strcspn(s->p, "\"\\");
		if (n) { sb_putn(&b, s->p, n); s->p += n; continue; }
		s->p++;
		char c = *s->p++;
		switch (c) {
		case '"': sb_putc(&b, '"'); break;
		case '\\': sb_putc(&b, '\\'); break;
		case '/': sb_putc(&b, '/'); break;
		case 'b': sb_putc(&b, '\b'); break;
		case 'f': sb_putc(&b, '\f'); break;
		case 'n': sb_putc(&b, '\n'); break;
		case 'r': sb_putc(&b, '\r'); break;
		case 't': sb_putc(&b, '\t'); break;
		case 'u': {
			uint32_t cp;
			if (hex4(s->p, &cp)) goto fail;
			s->p += 4;
			if (cp >= 0xD800 && cp <= 0xDBFF && s->p[0] == '\\' && s->p[1] == 'u') {
				uint32_t lo;
				if (hex4(s->p + 2, &lo) == 0 && lo >= 0xDC00 && lo <= 0xDFFF) {
					cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
					s->p += 6;
				}
			}
			put_utf8(&b, cp);
			break;
		}
		default: goto fail;
		}
	}
	if (*s->p != '"')
		goto fail;
	s->p++;
	if (!b.s)
		sb_putc(&b, '\0'), b.len = 0;
	return b.s;
fail:
	sb_free(&b);
	return NULL;
}

static jval* parse_container(jp* s, bool is_obj)
{
	if (++s->depth > 64)
		return NULL;
	jval* v = new_val(is_obj ? J_OBJ : J_ARR);
	if (!v)
		return NULL;
	s->p++;
	skip_ws(s);
	jval** tail = &v->child;
	char   end  = is_obj ? '}' : ']';
	if (*s->p == end) {
		s->p++;
		s->depth--;
		return v;
	}
	for (;;) {
		char* key = NULL;
		skip_ws(s);
		if (is_obj) {
			key = parse_string_raw(s);
			if (!key) goto fail;
			skip_ws(s);
			if (*s->p != ':') { free(key); goto fail; }
			s->p++;
		}
		jval* item = parse_value(s);
		if (!item) { free(key); goto fail; }
		item->key = key;
		*tail     = item;
		tail      = &item->next;
		skip_ws(s);
		if (*s->p == ',') { s->p++; continue; }
		if (*s->p == end) { s->p++; break; }
		goto fail;
	}
	s->depth--;
	return v;
fail:
	json_free(v);
	return NULL;
}

static jval* parse_value(jp* s)
{
	skip_ws(s);
	char c = *s->p;
	if (c == '{') return parse_container(s, true);
	if (c == '[') return parse_container(s, false);
	if (c == '"') {
		char* str = parse_string_raw(s);
		if (!str) return NULL;
		jval* v = new_val(J_STR);
		if (!v) { free(str); return NULL; }
		v->str = str;
		return v;
	}
	if (!strncmp(s->p, "true", 4)) { s->p += 4; jval* v = new_val(J_BOOL); if (v) v->b = true; return v; }
	if (!strncmp(s->p, "false", 5)) { s->p += 5; return new_val(J_BOOL); }
	if (!strncmp(s->p, "null", 4)) { s->p += 4; return new_val(J_NULL); }
	if (c == '-' || isdigit((unsigned char) c)) {
		char*  end;
		double d = strtod(s->p, &end);
		if (end == s->p) return NULL;
		s->p    = end;
		jval* v = new_val(J_NUM);
		if (v) v->num = d;
		return v;
	}
	return NULL;
}

jval* json_parse(const char* text)
{
	if (!text) return NULL;
	jp    s = { text, 0 };
	jval* v = parse_value(&s);
	if (!v) return NULL;
	skip_ws(&s);
	if (*s.p) { json_free(v); return NULL; }
	return v;
}

void json_free(jval* v)
{
	while (v) {
		jval* next = v->next;
		json_free(v->child);
		free(v->key);
		free(v->str);
		free(v);
		v = next;
	}
}

jval* json_get(const jval* obj, const char* key)
{
	if (!obj || obj->type != J_OBJ) return NULL;
	for (jval* c = obj->child; c; c = c->next)
		if (c->key && !strcmp(c->key, key)) return c;
	return NULL;
}

const char* json_str(const jval* obj, const char* key, const char* def)
{
	jval* v = json_get(obj, key);
	return (v && v->type == J_STR) ? v->str : def;
}

double json_num(const jval* obj, const char* key, double def)
{
	jval* v = json_get(obj, key);
	return (v && v->type == J_NUM) ? v->num : def;
}

bool json_bool(const jval* obj, const char* key, bool def)
{
	jval* v = json_get(obj, key);
	return (v && v->type == J_BOOL) ? v->b : def;
}

/* ---- sbuf ---- */

void sb_init(sbuf* b) { b->s = NULL; b->len = b->cap = 0; }
void sb_free(sbuf* b) { free(b->s); sb_init(b); }

static void sb_grow(sbuf* b, size_t extra)
{
	if (b->len + extra + 1 <= b->cap) return;
	size_t cap = b->cap ? b->cap : 64;
	while (cap < b->len + extra + 1) cap *= 2;
	char* n = realloc(b->s, cap);
	if (!n) abort();
	b->s   = n;
	b->cap = cap;
}

void sb_putn(sbuf* b, const char* s, size_t n)
{
	sb_grow(b, n);
	memcpy(b->s + b->len, s, n);
	b->len += n;
	b->s[b->len] = '\0';
}
void sb_putc(sbuf* b, char c)
{
	if (b->len + 2 > b->cap) sb_grow(b, 1);
	b->s[b->len++] = c;
	b->s[b->len]   = '\0';
}
void sb_puts(sbuf* b, const char* s) { sb_putn(b, s, strlen(s)); }

void sb_printf(sbuf* b, const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	if (n < 0) return;
	sb_grow(b, (size_t) n);
	va_start(ap, fmt);
	vsnprintf(b->s + b->len, (size_t) n + 1, fmt, ap);
	va_end(ap);
	b->len += (size_t) n;
}

void sb_json_str(sbuf* b, const char* s)
{
	sb_putc(b, '"');
	while (s && *s) {
		size_t n = 0; /* most of it needs no escaping */
		while ((unsigned char) s[n] >= 0x20 && s[n] != '"' && s[n] != '\\') n++;
		if (n) { sb_putn(b, s, n); s += n; continue; }
		unsigned char c = (unsigned char) *s++;
		switch (c) {
		case '"': sb_puts(b, "\\\""); break;
		case '\\': sb_puts(b, "\\\\"); break;
		case '\n': sb_puts(b, "\\n"); break;
		case '\r': sb_puts(b, "\\r"); break;
		case '\t': sb_puts(b, "\\t"); break;
		default: sb_printf(b, "\\u%04x", c);
		}
	}
	sb_putc(b, '"');
}

char* read_file(const char* path, size_t* len_out)
{
	FILE* f = fopen(path, "rb");
	if (!f) return NULL;
	sbuf b;
	sb_init(&b);
	char   buf[8192];
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0) sb_putn(&b, buf, n);
	fclose(f);
	if (!b.s) sb_putn(&b, "", 0);
	if (len_out) *len_out = b.len;
	return b.s;
}

int write_file_atomic(const char* path, const char* data, size_t len)
{
	char tmp[4096];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE* f = fopen(tmp, "wb");
	if (!f) return -1;
	/* a full disk may only show at the flush: never let a short file replace a good one */
	bool ok = fwrite(data, 1, len, f) == len && !fflush(f);
	if (ok && fsync(fileno(f)) && errno != EINVAL && errno != ENOTSUP) ok = false;
	if (fclose(f)) ok = false;
	if (!ok || rename(tmp, path)) { unlink(tmp); return -1; }
	return 0;
}
