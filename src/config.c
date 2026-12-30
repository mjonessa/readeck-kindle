#include "config.h"

#include "json.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

void config_defaults(rk_config* c, const char* base)
{
	memset(c, 0, sizeof(*c));
	snprintf(c->curl, sizeof(c->curl), "curl");
#ifdef RK_UPDATE_REPO
	snprintf(c->update_repo, sizeof(c->update_repo), "%s", RK_UPDATE_REPO); /* set by CI: the repo it built from */
#endif
	snprintf(c->base_dir, sizeof(c->base_dir), "%s", base);
	snprintf(c->data_dir, sizeof(c->data_dir), "%s/data", base);
	snprintf(c->fonts_dir, sizeof(c->fonts_dir), "%s/fonts", base);
	c->rule            = RULE_NEWEST;
	c->rule_count      = 50;
	c->pool            = POOL_UNREAD;
	c->shuffle         = SHUFFLE_SYNC;
	c->sync_on_start   = true;
	c->sync_on_exit    = true;
	c->sync_open_after_min = 60;
	c->max_articles    = 300;
	c->download_images = true;
	c->finish          = FINISH_ARCHIVE;
	c->show_end_screen = true;
	c->sort            = SORT_ADDED_DESC;
	c->font            = FONT_SERIF;
	snprintf(c->kindle_fonts_dir, sizeof(c->kindle_fonts_dir), "/usr/java/lib/fonts");
	c->font_size_pt    = 11;
	c->spacing         = SPACING_NORMAL;
	c->margins         = MARGIN_NORMAL;
	c->landscape_cols  = 2;
	c->show_images     = true;
	c->schedule        = SCHED_OFF;
	c->wifi_off_after_sync = true;
	c->exit_to_home    = true;
	snprintf(c->framework_mode, sizeof(c->framework_mode), "pause");
}

void config_normalise_server(char* s)
{
	/* trim, add scheme, drop trailing slashes and /api */
	char tmp[512];
	char* p = s;
	while (isspace((unsigned char) *p)) p++;
	snprintf(tmp, sizeof(tmp), "%s", p);
	size_t n = strlen(tmp);
	while (n && (isspace((unsigned char) tmp[n - 1]) || tmp[n - 1] == '/')) tmp[--n] = '\0';
	if (n >= 4 && !strcmp(tmp + n - 4, "/api")) tmp[n -= 4] = '\0';
	while (n && tmp[n - 1] == '/') tmp[--n] = '\0';
	/* a phone's keyboard makes it "Https://" */
	for (size_t i = 0; i < 5 && (!strncasecmp(tmp, "http://", 7) || !strncasecmp(tmp, "https://", 8)); i++)
		tmp[i] = (char) tolower((unsigned char) tmp[i]);
	if (n && strncmp(tmp, "http://", 7) && strncmp(tmp, "https://", 8)) {
		char t2[512];
		snprintf(t2, sizeof(t2), "https://%s", tmp);
		snprintf(tmp, sizeof(tmp), "%s", t2);
	}
	strcpy(s, tmp);
}

static char* trim(char* s)
{
	while (isspace((unsigned char) *s)) s++;
	char* e = s + strlen(s);
	while (e > s && isspace((unsigned char) e[-1])) *--e = '\0';
	if (e - s >= 2 && ((s[0] == '"' && e[-1] == '"') || (s[0] == '\'' && e[-1] == '\''))) {
		e[-1] = '\0';
		s++;
	}
	return s;
}

static bool parse_bool(const char* v)
{
	return !strcmp(v, "1") || !strcasecmp(v, "true") || !strcasecmp(v, "yes") || !strcasecmp(v, "on");
}

static int pick(const char* v, const char* const* names, int n, int def)
{
	for (int i = 0; i < n; i++)
		if (!strcasecmp(v, names[i])) return i;
	return def;
}

static const char* const RULES[]    = { "newest", "oldest", "random", "all" };
static const char* const POOLS[]    = { "unread", "reading", "all" };
static const char* const SHUFFLES[] = { "sync", "daily", "never" };
static const char* const FINISHES[] = { "archive", "read", "none" };
static const char* const SORTS[]    = { "added_desc", "added_asc", "len_asc", "len_desc", "progress", "site", "title", "shuffle" };
static const char* const FONTS[]    = { "serif", "sans", "own", "kindle" };
static const char* const SPACINGS[] = { "tight", "normal", "loose" };
static const char* const MARGINS[]  = { "narrow", "normal", "wide" };
static const char* const ORIENTS[]  = { "portrait", "landscape", "auto" };
static const char* const SCHEDS[]   = { "off", "nightly", "6h" };
#define N(a) ((int) (sizeof(a) / sizeof((a)[0])))

/* One table drives both config.ini and settings.json */
typedef enum { K_STR, K_INT, K_BOOL, K_ENUM } kind;
typedef struct {
	const char*        key;
	kind               k;
	size_t             off;
	size_t             size; /* K_STR */
	const char* const* names;
	int                nnames;
	bool               in_settings; /* persisted by the app */
} field;

#define F_STR(name, s) { #name, K_STR, offsetof(rk_config, name), sizeof(((rk_config*) 0)->name), NULL, 0, s }
#define F_INT(name, s) { #name, K_INT, offsetof(rk_config, name), 0, NULL, 0, s }
#define F_BOOL(name, s) { #name, K_BOOL, offsetof(rk_config, name), 0, NULL, 0, s }
#define F_ENUM(name, tbl) { #name, K_ENUM, offsetof(rk_config, name), 0, tbl, N(tbl), true }

#include <stddef.h>
static const field FIELDS[] = {
	F_STR(server, true),        F_STR(ca_bundle, false),    F_STR(curl, false),       F_STR(update_repo, false),
	F_STR(data_dir, false),     F_STR(own_font, true), F_STR(dict_dir, false),      F_STR(kindle_font, true), F_STR(kindle_fonts_dir, false),      F_ENUM(rule, RULES),      F_INT(rule_count, true),
	F_ENUM(pool, POOLS),        F_STR(rule_label, true),    F_STR(rule_collection, true), F_STR(rule_collection_name, true),
	F_INT(sync_open_after_min, true),    F_BOOL(rule_favs, true),  F_ENUM(shuffle, SHUFFLES),
	F_BOOL(sync_on_start, true), F_BOOL(sync_on_exit, true), F_INT(max_articles, true), F_BOOL(download_images, true),
	F_ENUM(finish, FINISHES),   F_BOOL(show_end_screen, true), F_ENUM(sort, SORTS),   F_ENUM(font, FONTS),
	F_INT(font_size_pt, true),  F_ENUM(spacing, SPACINGS),  F_ENUM(margins, MARGINS), F_BOOL(justify, true),
	F_BOOL(dark, true),         F_ENUM(orient, ORIENTS),    F_INT(landscape_cols, true), F_BOOL(swap_page_keys, true),
	F_BOOL(show_images, true),  F_ENUM(schedule, SCHEDS),   F_BOOL(wifi_off_after_sync, true), F_BOOL(exit_to_home, true),
	F_INT(dpi, false),          F_STR(framework_mode, false),
};

static void set_field(rk_config* c, const field* f, const char* v)
{
	char* base = (char*) c + f->off;
	switch (f->k) {
	case K_STR: snprintf(base, f->size, "%s", v); break;
	case K_INT: *(int*) base = atoi(v); break;
	case K_BOOL: *(bool*) base = parse_bool(v); break;
	case K_ENUM: *(int*) base = pick(v, f->names, f->nnames, *(int*) base); break;
	}
}

static void sanitize(rk_config* c)
{
	config_normalise_server(c->server);
	if (c->font_size_pt < 7) c->font_size_pt = 7;
	if (c->font_size_pt > 24) c->font_size_pt = 24;
	if (c->rule_count < 1) c->rule_count = 1;
	if (c->rule_count > 1000) c->rule_count = 1000;
	if (c->landscape_cols != 1) c->landscape_cols = 2;
	if (c->max_articles < 1) c->max_articles = 300;
}

int config_load(rk_config* c, const char* path)
{
	FILE* f = fopen(path, "r");
	if (!f) return -1;
	char line[2048];
	while (fgets(line, sizeof(line), f)) {
		char* s = trim(line);
		if (!*s || *s == '#' || *s == ';' || *s == '[') continue;
		char* eq = strchr(s, '=');
		if (!eq) continue;
		*eq     = '\0';
		char* k = trim(s);
		char* v = trim(eq + 1);
		if (!strcmp(k, "token")) { snprintf(c->token, sizeof(c->token), "%s", v); continue; }
		/* v0.1 compatibility */
		if (!strcmp(k, "archive_on_finish")) { c->finish = parse_bool(v) ? FINISH_ARCHIVE : FINISH_READ; continue; }
		for (int i = 0; i < N(FIELDS); i++)
			if (!strcmp(k, FIELDS[i].key)) set_field(c, &FIELDS[i], v);
	}
	fclose(f);
	sanitize(c);
	return 0;
}

int settings_load(rk_config* c)
{
	char p[1100];
	snprintf(p, sizeof(p), "%s/settings.json", c->data_dir);
	char* txt = read_file(p, NULL);
	if (txt) {
		jval* root = json_parse(txt);
		free(txt);
		for (int i = 0; root && i < N(FIELDS); i++) {
			const field* f = &FIELDS[i];
			if (!f->in_settings) continue;
			jval* v = json_get(root, f->key);
			if (!v) continue;
			char  buf[600];
			if (v->type == J_STR) snprintf(buf, sizeof(buf), "%s", v->str);
			else if (v->type == J_NUM) snprintf(buf, sizeof(buf), "%d", (int) v->num);
			else if (v->type == J_BOOL) snprintf(buf, sizeof(buf), "%s", v->b ? "true" : "false");
			else continue;
			set_field(c, f, buf);
		}
		json_free(root);
	}
	snprintf(p, sizeof(p), "%s/token", c->data_dir);
	char* tok = read_file(p, NULL);
	if (tok) {
		char* t = trim(tok);
		if (*t) snprintf(c->token, sizeof(c->token), "%s", t);
		free(tok);
	}
	sanitize(c);
	return 0;
}

int settings_save(const rk_config* c)
{
	mkdir(c->data_dir, 0755);
	sbuf b;
	sb_init(&b);
	sb_puts(&b, "{\n");
	bool first = true;
	for (int i = 0; i < N(FIELDS); i++) {
		const field* f = &FIELDS[i];
		if (!f->in_settings) continue;
		const char* base = (const char*) c + f->off;
		sb_puts(&b, first ? "  " : ",\n  ");
		first = false;
		sb_json_str(&b, f->key);
		sb_putc(&b, ':');
		switch (f->k) {
		case K_STR: sb_json_str(&b, base); break;
		case K_INT: sb_printf(&b, "%d", *(const int*) base); break;
		case K_BOOL: sb_puts(&b, *(const bool*) base ? "true" : "false"); break;
		case K_ENUM: {
			int v = *(const int*) base;
			sb_json_str(&b, (v >= 0 && v < f->nnames) ? f->names[v] : f->names[0]);
			break;
		}
		}
	}
	sb_puts(&b, "\n}\n");
	char p[1100];
	snprintf(p, sizeof(p), "%s/settings.json", c->data_dir);
	int rc = write_file_atomic(p, b.s, b.len);
	sb_free(&b);

	snprintf(p, sizeof(p), "%s/token", c->data_dir);
	if (c->token[0]) {
		/* settings are saved often, the token hardly ever changes: leave it alone then, and swap a
		 * new one in whole, so a hard restart can't lose the sign-in */
		char* had  = read_file(p, NULL);
		bool  same = had && !strcmp(had, c->token);
		free(had);
		if (!same) {
			char tmp[1200];
			snprintf(tmp, sizeof(tmp), "%s.tmp", p);
			unlink(tmp);
			int    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
			size_t n  = strlen(c->token);
			bool   ok = fd >= 0 && write(fd, c->token, n) == (ssize_t) n;
			if (fd >= 0) {
				fchmod(fd, 0600);
				fsync(fd);
				if (close(fd)) ok = false;
			}
			if (!ok || rename(tmp, p)) { unlink(tmp); rc = -1; }
		}
	} else {
		unlink(p);
	}
	return rc;
}

const char* rule_summary(const rk_config* c, char* buf, int n)
{
	static const char* pools[] = { "unread", "unread + in progress", "unarchived" };
	if (c->rule_collection[0]) {
		if (c->rule == RULE_ALL) snprintf(buf, (size_t) n, "all of \xE2\x80\x9C%s\xE2\x80\x9D", c->rule_collection_name);
		else snprintf(buf, (size_t) n, "%s %d from \xE2\x80\x9C%s\xE2\x80\x9D", RULES[c->rule], c->rule_count, c->rule_collection_name);
		return buf;
	}
	if (c->rule == RULE_ALL)
		snprintf(buf, (size_t) n, "all %s%s%s%s", pools[c->pool], c->rule_favs ? " favourites" : "",
		         c->rule_label[0] ? " · " : "", c->rule_label);
	else
		snprintf(buf, (size_t) n, "%s %d %s%s%s%s", RULES[c->rule], c->rule_count, pools[c->pool],
		         c->rule_favs ? " favourites" : "", c->rule_label[0] ? " · " : "", c->rule_label);
	return buf;
}
