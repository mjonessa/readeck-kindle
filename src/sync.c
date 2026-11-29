/* Sync with Readeck.
 *
 * 1. push   queued local changes: progress, archive, favourite, labels -> PATCH /api/bookmarks/{id};
 *           highlights -> /api/bookmarks/{id}/annotations
 * 2. pull   metadata of every unarchived bookmark (paged); untouched items take server progress
 * 3. rule   decide what's kept: the sync rule's pick + pinned + in progress + anything with pending changes
 * 4. fetch  article HTML (+ images, + highlights) for kept items not on the Kindle yet;
 *           drop the files of items that are no longer kept
 */
#include "sync.h"

#include "api.h"
#include "html.h"
#include "json.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#define PAGE 100
#define MAX_IMAGES 40

typedef struct {
	const rk_config* cfg;
	api_ctx          api;
	sync_status_cb   cb;
	void*            user;
	sync_result*     res;
	rk_store*        st;
} ctx;

static void status(ctx* c, const char* msg, int done, int total)
{
	if (c->cb) c->cb(c->user, msg, done, total);
}

static void slog(ctx* c, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static void slog(ctx* c, const char* fmt, ...)
{
	char    line[300];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	time_t     t  = time(NULL);
	struct tm* tm = localtime(&t);
	size_t     n  = strlen(c->res->detail);
	if (n + strlen(line) + 12 < sizeof(c->res->detail))
		snprintf(c->res->detail + n, sizeof(c->res->detail) - n, "%02d:%02d:%02d %s\n", tm->tm_hour, tm->tm_min,
		         tm->tm_sec, line);
	fprintf(stderr, "readeck: %s\n", line);
}

static void fail(ctx* c, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static void fail(ctx* c, const char* fmt, ...)
{
	c->res->errors++;
	if (c->res->error[0]) return;
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(c->res->error, sizeof(c->res->error), fmt, ap);
	va_end(ap);
}

static void offline(ctx* c)
{
	snprintf(c->res->error, sizeof(c->res->error), "Couldn't reach your Readeck server: %s.",
	         http_error_text(&c->api.last));
	slog(c, "network: curl exit %d", c->api.last.curl_exit);
}

static bool auth_failed(ctx* c, int st)
{
	if (st != 401 && st != 403) return false;
	snprintf(c->res->error, sizeof(c->res->error), "Readeck rejected this Kindle's sign-in. Sign in again in Device → Server.");
	slog(c, "HTTP %d: token rejected", st);
	c->res->errors++;
	return true;
}

/* ---------------------------------------------------------------- push */

static void json_list(sbuf* b, const char* key, const char* csv, bool* first)
{
	sb_printf(b, "%s\"%s\":[", *first ? "" : ",", key);
	*first   = false;
	bool one = true;
	for (const char* p = csv; *p;) {
		const char* e = strchr(p, ',');
		size_t      l = e ? (size_t) (e - p) : strlen(p);
		if (l) {
			char v[256];
			snprintf(v, sizeof(v), "%.*s", (int) (l < 255 ? l : 255), p);
			if (!one) sb_putc(b, ',');
			sb_json_str(b, v);
			one = false;
		}
		if (!e) break;
		p = e + 1;
	}
	sb_putc(b, ']');
}

static int push_item(ctx* c, rk_item* it)
{
	sbuf b;
	sb_init(&b);
	bool first = true;
	sb_putc(&b, '{');
#define SEP (first ? (first = false, "") : ",")
	if (it->dirty) sb_printf(&b, "%s\"read_progress\":%d", SEP, it->progress);
	if (it->want_archive) sb_printf(&b, "%s\"is_archived\":true", SEP);
	if (it->want_mark) sb_printf(&b, "%s\"is_marked\":%s", SEP, it->mark_value ? "true" : "false");
#undef SEP
	if (it->add_labels && *it->add_labels) json_list(&b, "add_labels", it->add_labels, &first);
	if (it->del_labels && *it->del_labels) json_list(&b, "remove_labels", it->del_labels, &first);
	sb_putc(&b, '}');
	int st = api_patch(&c->api, it->id, b.s);
	sb_free(&b);
	return st;
}

static void hl_payload(sbuf* b, const rk_highlight* h, bool create)
{
	sb_puts(b, "{\"color\":");
	sb_json_str(b, h->color);
	if (create) {
		sb_puts(b, ",\"start_selector\":");
		sb_json_str(b, h->start_sel);
		sb_printf(b, ",\"start_offset\":%d,\"end_selector\":", h->start_off);
		sb_json_str(b, h->end_sel);
		sb_printf(b, ",\"end_offset\":%d,\"text\":", h->end_off);
		sb_json_str(b, h->text ? h->text : "");
	}
	if (h->note) {
		sb_puts(b, ",\"note\":");
		sb_json_str(b, h->note);
	}
	sb_putc(b, '}');
}

static int push_highlights(ctx* c, rk_item* it)
{
	rk_highlights hs;
	hl_load(c->st, it->id, &hs);
	bool changed = false;
	for (size_t i = 0; i < hs.n; i++) {
		rk_highlight* h = &hs.v[i];
		int           st;
		if (h->deleted) {
			if (h->id[0]) {
				st = api_annotation_delete(&c->api, it->id, h->id);
				if (!st) { hl_free(&hs); return -1; }
				if (st != 404 && (st < 200 || st >= 300)) { slog(c, "highlight delete HTTP %d", st); continue; }
			}
			h->deleted = false;
			h->dirty   = false;
			h->id[0]   = '\x01'; /* tombstone: removed below */
			changed    = true;
			c->res->highlights++;
		} else if (h->dirty) {
			sbuf b;
			sb_init(&b);
			hl_payload(&b, h, !h->id[0]);
			if (!h->id[0]) st = api_annotation_create(&c->api, it->id, b.s, h->id, sizeof(h->id));
			else st = api_annotation_update(&c->api, it->id, h->id, b.s);
			sb_free(&b);
			if (!st) { hl_free(&hs); return -1; }
			if (st >= 200 && st < 300) {
				h->dirty = false;
				changed  = true;
				c->res->highlights++;
			} else {
				slog(c, "highlight on %s: HTTP %d", it->id, st);
				fail(c, "Readeck didn't accept a highlight (HTTP %d).", st);
			}
		}
	}
	if (changed) {
		size_t k = 0;
		for (size_t i = 0; i < hs.n; i++) {
			if (hs.v[i].id[0] == '\x01') { free(hs.v[i].text); free(hs.v[i].note); continue; }
			hs.v[k++] = hs.v[i];
		}
		hs.n = k;
		hl_save(c->st, it->id, &hs);
	}
	hl_free(&hs);
	return 0;
}

static int push(ctx* c)
{
	rk_store* st    = c->st;
	int       total = 0, done = 0;
	for (size_t i = 0; i < st->count; i++)
		if (item_pending(&st->items[i])) total++;
	for (size_t i = 0; i < st->count;) {
		rk_item* it = &st->items[i];
		if (it->downloaded || hl_any_pending(st, it->id)) {
			if (push_highlights(c, it)) return -1;
		}
		if (!item_pending(it)) { i++; continue; }
		status(c, "Sending your changes", done++, total);
		int code = push_item(c, it);
		if (!code) return -1;
		if (auth_failed(c, code)) return -2;
		if (code == 404 || (code >= 200 && code < 300 && it->want_archive)) {
			slog(c, "%s %s", it->id, code == 404 ? "gone on server" : "archived");
			store_remove(st, it->id);
			c->res->pushed += code != 404;
			continue;
		}
		if (code >= 200 && code < 300) {
			if (it->dirty) it->server_progress = it->progress;
			if (it->want_mark) it->server_marked = it->mark_value;
			it->dirty = it->want_mark = false;
			free(it->add_labels); it->add_labels = NULL;
			free(it->del_labels); it->del_labels = NULL;
			c->res->pushed++;
		} else {
			slog(c, "update %s: HTTP %d", it->id, code);
			fail(c, "Readeck didn't accept a change (HTTP %d).", code);
		}
		i++;
	}
	store_save(st);
	return 0;
}

/* ---------------------------------------------------------------- pull */

typedef struct {
	char** ids;
	size_t n, cap;
} idlist;

static void ids_add(idlist* l, const char* id)
{
	if (l->n == l->cap) {
		l->cap = l->cap ? l->cap * 2 : 128;
		l->ids = realloc(l->ids, l->cap * sizeof(char*));
		if (!l->ids) abort();
	}
	l->ids[l->n++] = strdup(id);
}

static bool ids_has(const idlist* l, const char* id)
{
	for (size_t i = 0; i < l->n; i++)
		if (!strcmp(l->ids[i], id)) return true;
	return false;
}

static void ids_free(idlist* l)
{
	for (size_t i = 0; i < l->n; i++) free(l->ids[i]);
	free(l->ids);
}

/* Update an item from a bookmark object. Returns the item (pointer valid until the next add). */
static rk_item* apply_remote(rk_store* st, const jval* b, int* added)
{
	const char* id = json_str(b, "id", NULL);
	if (!id) return NULL;
	int      sp = (int) json_num(b, "read_progress", 0);
	rk_item* it = store_find(st, id);
	if (!it) {
		it = store_add(st, id);
		if (!it) return NULL;
		it->progress = sp;
		it->pos      = sp >= 100 ? 0 : sp / 100.0;
		it->in_rule  = false;
		if (added) (*added)++;
	} else if (!it->dirty && it->progress != sp) {
		it->progress = sp; /* read further elsewhere */
		it->pos      = sp >= 100 ? 0 : sp / 100.0;
	}
	it->server_progress = sp;
	it->server_marked   = json_bool(b, "is_marked", false);
	it->has_article     = json_bool(b, "has_article", true) && (int) json_num(b, "state", 0) != 2;
	it->word_count      = (int) json_num(b, "word_count", 0);
	item_set_str(&it->title, json_str(b, "title", "(untitled)"));
	const char* site = json_str(b, "site_name", NULL);
	if (!site || !*site) site = json_str(b, "site", "");
	item_set_str(&it->site, site);
	item_set_str(&it->url, json_str(b, "url", ""));
	snprintf(it->updated, sizeof(it->updated), "%s", json_str(b, "updated", ""));
	snprintf(it->created, sizeof(it->created), "%s", json_str(b, "created", ""));
	jval* labs = json_get(b, "labels");
	if (labs && labs->type == J_ARR && !(it->add_labels && *it->add_labels) && !(it->del_labels && *it->del_labels)) {
		const char* tmp[RK_MAX_LABELS];
		int         n = 0;
		for (jval* l = labs->child; l && n < RK_MAX_LABELS; l = l->next)
			if (l->type == J_STR) tmp[n++] = l->str;
		item_set_labels(it, tmp, n);
	}
	return it;
}

static int pull_full(ctx* c)
{
	rk_store* st     = c->st;
	idlist    seen   = { 0 };
	int       offset = 0;
	for (;;) {
		status(c, "Checking your reading list", offset, 0);
		api_query q = { .archived = 0, .limit = PAGE, .offset = offset };
		long      total;
		jval*     arr = api_list(&c->api, &q, &total);
		int       code = c->api.last.status;
		if (!arr) {
			ids_free(&seen);
			if (!code) return -1;
			if (auth_failed(c, code)) return -2;
			fail(c, "Readeck sent an unexpected answer (HTTP %d).", code);
			slog(c, "list: HTTP %d", code);
			return -2;
		}
		int n = 0;
		for (jval* b = arr->child; b; b = b->next, n++) {
			const char* id = json_str(b, "id", NULL);
			if (!id) continue;
			ids_add(&seen, id);
			apply_remote(st, b, &c->res->added);
		}
		json_free(arr);
		if (n < PAGE) break;
		offset += n;
	}

	/* Not in the unarchived list: archived or deleted elsewhere. Pinned items and members of the
	 * rule's collection may be archived on purpose. */
	for (size_t i = 0; i < st->count;) {
		rk_item* it = &st->items[i];
		if (ids_has(&seen, it->id) || item_pending(it) || it->in_collection) { i++; continue; }
		if (it->pinned) {
			jval* b = api_get(&c->api, it->id);
			if (b) {
				apply_remote(st, b, NULL);
				json_free(b);
				i++;
				continue;
			}
			if (c->api.last.status != 404) { i++; continue; } /* keep on errors */
		}
		if (it->downloaded) c->res->removed++;
		store_remove(st, it->id);
	}
	ids_free(&seen);
	store_save(st);
	return 0;
}

static void iso_utc(long t, char* out, size_t n)
{
	time_t     tt = (time_t) t;
	struct tm* tm = gmtime(&tt);
	strftime(out, n, "%Y-%m-%dT%H:%M:%SZ", tm);
}

/* Fetch metadata for a list of ids (chunks of 50) and apply it */
static int fetch_ids(ctx* c, char** ids, size_t n)
{
	for (size_t off = 0; off < n; off += 50) {
		size_t    k = n - off < 50 ? n - off : 50;
		api_query q = { .archived = -1, .limit = (int) k, .ids = (const char* const*) ids + off, .nids = (int) k };
		jval*     arr = api_list(&c->api, &q, NULL);
		if (!arr) return c->api.last.status ? -2 : -1;
		for (jval* b = arr->child; b; b = b->next) {
			const char* id = json_str(b, "id", NULL);
			if (!id) continue;
			rk_item* it = store_find(c->st, id);
			if (json_bool(b, "is_archived", false)) {
				/* archived elsewhere: drop unless we're keeping it on purpose */
				if (it && !it->pinned && !it->in_collection && !item_pending(it)) {
					if (it->downloaded) c->res->removed++;
					store_remove(c->st, it->id);
				}
				if (!it || !it->pinned) continue;
			}
			apply_remote(c->st, b, &c->res->added);
		}
		json_free(arr);
	}
	return 0;
}

/* /api/bookmarks/sync: only what changed since the last sync. Returns 1 if the server can't do it. */
static int pull_incremental(ctx* c)
{
	status(c, "Checking what changed", 0, 0);
	jval* arr = api_sync_since(&c->api, c->st->sync_since);
	int   code = c->api.last.status;
	if (!arr) {
		if (!code) return -1;
		if (auth_failed(c, code)) return -2;
		slog(c, "incremental sync not available (HTTP %d), doing a full pull", code);
		c->st->incremental = -1;
		return 1;
	}
	idlist upd = { 0 };
	int    nd  = 0;
	for (jval* e = arr->child; e; e = e->next) {
		const char* id   = json_str(e, "id", NULL);
		const char* type = json_str(e, "type", "update");
		if (!id) continue;
		if (!strcmp(type, "delete")) {
			rk_item* it = store_find(c->st, id);
			if (it) {
				if (it->downloaded) c->res->removed++;
				store_remove(c->st, it->id);
			}
			nd++;
		} else if (!ids_has(&upd, id)) {
			ids_add(&upd, id);
		}
	}
	json_free(arr);
	slog(c, "incremental: %zu updated, %d deleted", upd.n, nd);
	int rc = fetch_ids(c, upd.ids, upd.n);
	ids_free(&upd);
	if (rc) return rc;
	c->st->incremental = 1;
	store_save(c->st);
	return 0;
}

static int pull(ctx* c, bool force_full)
{
	rk_store* st      = c->st;
	long      now     = (long) time(NULL);
	char      since[40];
	iso_utc(now - 120, since, sizeof(since)); /* small overlap for clock skew */
	bool      can_inc = !force_full && st->sync_since[0] && st->incremental >= 0 && now - st->full_sync_at < 7 * 86400L;
	int       rc      = 1;
	if (can_inc) rc = pull_incremental(c);
	if (rc == 1) {
		rc = pull_full(c);
		if (!rc) st->full_sync_at = now;
	}
	if (!rc) snprintf(st->sync_since, sizeof(st->sync_since), "%s", since);
	return rc;
}

/* The rule's Readeck collection: page through its bookmarks, mark membership */
static int collect(ctx* c)
{
	rk_store* st = c->st;
	if (!c->cfg->rule_collection[0]) {
		for (size_t i = 0; i < st->count; i++) st->items[i].in_collection = false;
		return 0;
	}
	status(c, "Reading your collection", 0, 0);
	jval* col = api_collection(&c->api, c->cfg->rule_collection);
	if (!col) {
		int code = c->api.last.status;
		if (!code) return -1;
		if (auth_failed(c, code)) return -2;
		fail(c, code == 404 ? "The collection \xE2\x80\x9C%s\xE2\x80\x9D no longer exists in Readeck. Pick another in Sync settings."
		                    : "Couldn't read the collection \xE2\x80\x9C%s\xE2\x80\x9D.",
		     c->cfg->rule_collection_name);
		slog(c, "collection %s: HTTP %d", c->cfg->rule_collection, code);
		return -2;
	}
	char* extra = api_collection_query(col);
	json_free(col);
	slog(c, "collection filters:%s", extra);
	idlist members = { 0 };
	int    offset  = 0;
	for (;;) {
		api_query q = { .archived = -1, .limit = PAGE, .offset = offset, .extra = extra };
		long      total;
		jval*     arr = api_list(&c->api, &q, &total);
		if (!arr) {
			free(extra);
			ids_free(&members);
			return c->api.last.status ? -2 : -1;
		}
		int n = 0;
		for (jval* b = arr->child; b; b = b->next, n++) {
			const char* id = json_str(b, "id", NULL);
			if (!id) continue;
			ids_add(&members, id);
			apply_remote(st, b, &c->res->added);
		}
		json_free(arr);
		if (n < PAGE || members.n >= 5000) break;
		offset += n;
	}
	free(extra);
	for (size_t i = 0; i < st->count; i++) st->items[i].in_collection = ids_has(&members, st->items[i].id);
	slog(c, "collection: %zu bookmarks", members.n);
	ids_free(&members);
	store_save(st);
	return 0;
}

/* ---------------------------------------------------------------- rule */

bool sync_keep(const rk_item* it)
{
	if (!it->has_article && !it->downloaded) return false;
	if (it->pinned || item_pending(it)) return true;
	if (it->excluded) return false;
	if (it->progress > 0 && it->progress < 100) return true; /* in progress */
	return it->in_rule;
}

static int rule_dir;
static long rule_seed;

static unsigned long mix(const char* id, long seed)
{
	unsigned long h = 1469598103934665603UL ^ (unsigned long) seed;
	for (const char* p = id; *p; p++) h = (h ^ (unsigned char) *p) * 1099511628211UL;
	h ^= h >> 29;
	return h;
}

static int cmp_rule(const void* a, const void* b)
{
	const rk_item* x = *(rk_item* const*) a;
	const rk_item* y = *(rk_item* const*) b;
	if (rule_dir == 2) {
		unsigned long hx = mix(x->id, rule_seed), hy = mix(y->id, rule_seed);
		return hx < hy ? -1 : hx > hy;
	}
	int c = strcmp(x->created, y->created);
	if (!c) c = strcmp(x->id, y->id);
	return rule_dir ? c : -c;
}

int sync_apply_rule(const rk_config* cfg, rk_store* st, long now)
{
	int day = (int) (now / 86400);
	if (cfg->rule == RULE_RANDOM) {
		bool reseed = !st->shuffle_seed || cfg->shuffle == SHUFFLE_SYNC ||
		              (cfg->shuffle == SHUFFLE_DAILY && day != st->shuffle_day);
		if (reseed) {
			st->shuffle_seed = (long) (((unsigned long) now * 2654435761UL) ^ (unsigned long) st->count ^ 0x5bd1e995UL) & 0x3fffffffL; /* stays exact in JSON */
			if (!st->shuffle_seed) st->shuffle_seed = 1;
			st->shuffle_day = day;
		}
	}
	rk_item** cand = calloc(st->count ? st->count : 1, sizeof(rk_item*));
	size_t    nc   = 0;
	for (size_t i = 0; i < st->count; i++) {
		rk_item* it = &st->items[i];
		it->in_rule = false;
		if (!it->has_article || it->excluded) continue;
		if (cfg->rule_collection[0]) {
			if (it->in_collection) cand[nc++] = it;
			continue;
		}
		if (cfg->pool == POOL_UNREAD && it->progress > 0) continue;
		if (cfg->pool == POOL_READING && it->progress >= 100) continue;
		if (cfg->rule_favs && !item_is_favourite(it)) continue;
		if (cfg->rule_label[0] && !item_has_label(it, cfg->rule_label)) continue;
		cand[nc++] = it;
	}
	rule_dir  = cfg->rule == RULE_OLDEST ? 1 : cfg->rule == RULE_RANDOM ? 2 : 0;
	rule_seed = st->shuffle_seed;
	qsort(cand, nc, sizeof(*cand), cmp_rule);
	size_t take = cfg->rule == RULE_ALL ? nc : (size_t) cfg->rule_count;
	if (take > (size_t) cfg->max_articles) take = (size_t) cfg->max_articles;
	for (size_t i = 0; i < nc && i < take; i++) cand[i]->in_rule = true;
	free(cand);
	int kept = 0;
	for (size_t i = 0; i < st->count; i++) kept += sync_keep(&st->items[i]);
	return kept;
}

/* ---------------------------------------------------------------- fetch */

typedef struct {
	ctx*     c;
	rk_item* it;
	char     dir[1200];
	int      n;
	int      ok;
} img_job;

static void fetch_image(void* u, const char* src)
{
	img_job* j = u;
	if (j->n >= MAX_IMAGES) return;
	j->n++;
	char name[64], path[1300];
	html_image_name(src, name, sizeof(name));
	snprintf(path, sizeof(path), "%s/%s", j->dir, name);
	struct stat sb;
	if (!stat(path, &sb)) { j->ok++; return; }
	int code = api_download(&j->c->api, src, path);
	if (code == 200) j->ok++;
}

static void merge_remote_highlights(ctx* c, rk_item* it)
{
	jval* arr = api_annotations(&c->api, it->id);
	if (!arr) return;
	rk_highlights local, out = { 0 };
	hl_load(c->st, it->id, &local);
	/* keep local unsent work, take everything else from the server */
	for (size_t i = 0; i < local.n; i++) {
		rk_highlight* h = &local.v[i];
		if (h->dirty || h->deleted) {
			rk_highlight* n = hl_add(&out);
			*n              = *h;
			h->text = h->note = NULL;
		}
	}
	for (jval* a = arr->child; a; a = a->next) {
		const char* id   = json_str(a, "id", "");
		bool        skip = false;
		for (size_t i = 0; i < out.n; i++)
			if (*id && !strcmp(out.v[i].id, id)) skip = true;
		if (skip) continue;
		rk_highlight* h = hl_add(&out);
		snprintf(h->id, sizeof(h->id), "%s", id);
		snprintf(h->start_sel, sizeof(h->start_sel), "%s", json_str(a, "start_selector", ""));
		snprintf(h->end_sel, sizeof(h->end_sel), "%s", json_str(a, "end_selector", ""));
		h->start_off = (int) json_num(a, "start_offset", 0);
		h->end_off   = (int) json_num(a, "end_offset", 0);
		snprintf(h->color, sizeof(h->color), "%s", json_str(a, "color", "yellow"));
		h->text = strdup(json_str(a, "text", ""));
		const char* note = json_str(a, "note", "");
		h->note = *note ? strdup(note) : NULL;
	}
	json_free(arr);
	hl_save(c->st, it->id, &out);
	hl_free(&local);
	hl_free(&out);
}

static int fetch_item(ctx* c, rk_item* it)
{
	char path[1200];
	store_article_path(c->st, it->id, path, sizeof(path));
	int code = api_article(&c->api, it->id, path);
	if (!code) return -1;
	if (code != 200) {
		/* one bad article (e.g. a proxy 502 on a huge page) shouldn't fail the whole sync: count it,
		 * it's retried next time */
		slog(c, "article %s: HTTP %d", it->id, code);
		if (!c->res->not_downloaded++) snprintf(c->res->dl_error, sizeof(c->res->dl_error), "HTTP %d", code);
		return 0;
	}
	it->downloaded       = true;
	it->downloaded_words = it->word_count;
	if (c->cfg->download_images) {
		char* html = read_file(path, NULL);
		if (html) {
			img_job j = { .c = c, .it = it };
			store_image_dir(c->st, it->id, j.dir, sizeof(j.dir));
			mkdir(j.dir, 0755);
			html_each_image(html, fetch_image, &j);
			free(html);
		}
	}
	merge_remote_highlights(c, it);
	store_measure(c->st, it);
	c->res->downloaded++;
	return 0;
}

static int fetch(ctx* c)
{
	rk_store* st    = c->st;
	int       total = 0, done = 0;
	for (size_t i = 0; i < st->count; i++) {
		rk_item* it = &st->items[i];
		bool     keep = sync_keep(it);
		if (!keep && it->downloaded) {
			store_delete_files(st, it);
			c->res->removed++;
		}
		if (keep && !it->downloaded && it->has_article) total++;
	}
	store_save(st);
	for (size_t i = 0; i < st->count; i++) {
		rk_item* it = &st->items[i];
		if (!sync_keep(it) || !it->has_article) continue;
		if (it->downloaded) continue;
		status(c, "Downloading articles", done++, total);
		if (fetch_item(c, it)) { store_save(st); return -1; }
		if (done % 5 == 0) store_save(st);
	}
	store_save(st);
	return 0;
}

/* Refresh highlights from the server for articles changed since the last sync */
static void refresh_highlights(ctx* c, char** prev_updated)
{
	for (size_t i = 0; i < c->st->count; i++) {
		rk_item* it = &c->st->items[i];
		if (!it->downloaded || !prev_updated[i]) continue;
		if (strcmp(prev_updated[i], it->updated)) merge_remote_highlights(c, it);
	}
}

static void init_ctx(ctx* c, const rk_config* cfg, rk_store* st, const char* tmp, sync_status_cb cb, void* user,
                     sync_result* res)
{
	memset(res, 0, sizeof(*res));
	memset(c, 0, sizeof(*c));
	c->cfg  = cfg;
	c->cb   = cb;
	c->user = user;
	c->res  = res;
	c->st   = st;
	api_init(&c->api, cfg, tmp);
}

static void count_pending(ctx* c)
{
	for (size_t i = 0; i < c->st->count; i++) c->res->pending += item_pending(&c->st->items[i]);
}

int sync_run(const rk_config* cfg, rk_store* st, const char* tmp_dir, sync_status_cb cb, void* user, sync_result* res)
{
	ctx c;
	init_ctx(&c, cfg, st, tmp_dir, cb, user, res);
	if (!cfg->server[0] || !cfg->token[0]) {
		snprintf(res->error, sizeof(res->error), "Not signed in yet. Open Device → Server to connect.");
		res->errors = 1;
		return -2;
	}
	slog(&c, "sync start, %zu items", st->count);
	store_sweep_partial(st); /* we hold the library lock, so no other download is running */

	/* server version / features, cached */
	jval* info = api_info(&c.api);
	if (info) {
		jval*       ver = json_get(info, "version");
		const char* v   = ver && ver->type == J_OBJ ? json_str(ver, "canonical", "") : json_str(info, "version", "");
		free(st->server_version);
		st->server_version = strdup(v);
		jval* feats        = json_get(info, "features");
		st->server_oauth   = false;
		for (jval* f = feats ? feats->child : NULL; f; f = f->next)
			if (f->type == J_STR && !strcmp(f->str, "oauth")) st->server_oauth = true;
		json_free(info);
	} else if (!c.api.last.status) {
		offline(&c);
		count_pending(&c);
		return -1;
	}

	int rc = push(&c);
	if (rc == -1) { offline(&c); count_pending(&c); store_save(st); return -1; }
	if (rc) { count_pending(&c); return rc; }

	char** prev = calloc(st->count ? st->count : 1, sizeof(char*));
	size_t np   = st->count;
	for (size_t i = 0; i < np; i++) prev[i] = strdup(st->items[i].updated);
	/* map previous timestamps by id after pull reshuffles the array */
	char** ids = calloc(np ? np : 1, sizeof(char*));
	for (size_t i = 0; i < np; i++) ids[i] = strdup(st->items[i].id);

	char key[300];
	rule_summary(cfg, key, sizeof(key));
	strncat(key, cfg->rule_collection, sizeof(key) - strlen(key) - 1);
	bool force_full = strcmp(key, st->rule_key) != 0;
	rc = collect(&c);
	if (rc == 0) rc = pull(&c, force_full);
	if (rc == 0) {
		snprintf(st->rule_key, sizeof(st->rule_key), "%s", key);
		char** byidx = calloc(st->count ? st->count : 1, sizeof(char*));
		for (size_t i = 0; i < st->count; i++)
			for (size_t k = 0; k < np; k++)
				if (!strcmp(ids[k], st->items[i].id)) byidx[i] = prev[k];
		sync_apply_rule(cfg, st, (long) time(NULL));
		refresh_highlights(&c, byidx);
		free(byidx);
		rc = fetch(&c);
	}
	for (size_t i = 0; i < np; i++) { free(prev[i]); free(ids[i]); }
	free(prev);
	free(ids);
	if (rc == -1) { offline(&c); count_pending(&c); return -1; }
	count_pending(&c);
	if (!rc) {
		st->last_sync_at = (long) time(NULL);
		store_save(st);
	}
	slog(&c, "sync done: %d sent, %d new, %d removed, %d downloaded", res->pushed, res->added, res->removed,
	     res->downloaded);
	return rc ? rc : (res->errors ? -2 : 0);
}

int sync_push_only(const rk_config* cfg, rk_store* st, const char* tmp_dir, sync_result* res)
{
	ctx c;
	init_ctx(&c, cfg, st, tmp_dir, NULL, NULL, res);
	if (!cfg->server[0] || !cfg->token[0]) return -2;
	int rc = push(&c);
	if (rc == -1) offline(&c);
	count_pending(&c);
	return rc;
}

int sync_fetch_one(const rk_config* cfg, rk_store* st, const char* tmp_dir, const char* id, char* err, size_t errn)
{
	sync_result res;
	ctx         c;
	init_ctx(&c, cfg, st, tmp_dir, NULL, NULL, &res);
	jval* b = api_get(&c.api, id);
	if (!b) {
		snprintf(err, errn, c.api.last.status ? "Readeck answered HTTP %d." : "Couldn't reach your Readeck server.",
		         c.api.last.status);
		return -1;
	}
	rk_item* it = apply_remote(st, b, NULL);
	json_free(b);
	if (!it) return -1;
	it->pinned   = true;
	it->excluded = false;
	int rc       = fetch_item(&c, it);
	store_save(st);
	if (rc || !it->downloaded) {
		if (res.error[0]) snprintf(err, errn, "%s", res.error);
		else if (res.dl_error[0]) snprintf(err, errn, "Readeck wouldn't send the article (%s).", res.dl_error);
		else snprintf(err, errn, "Download failed.");
		return -1;
	}
	return 0;
}
