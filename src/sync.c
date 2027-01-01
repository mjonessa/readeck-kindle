/* Sync with Readeck.
 *
 * 1. push   queued local changes: progress, archive, favourite, labels -> PATCH /api/bookmarks/{id};
 *           highlights -> /api/bookmarks/{id}/annotations
 * 2. pull   metadata of every unarchived bookmark (paged); untouched items take server progress
 * 3. rule   decide what's kept: the sync rule's pick + pinned + in progress + anything with pending changes
 * 4. fetch  article HTML (+ images, + highlights) for kept items not on the Kindle yet;
 *           drop the files of items that are no longer kept
 */
#define _GNU_SOURCE /* memmem */
#include "sync.h"

#include "api.h"
#include "html.h"
#include "json.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define PAGE 100
#define MAX_IMAGES 40
#define IMAGE_TRIES 10      /* syncs that go back for an article's missing images... */
#define IMAGE_TRIES_GONE 3  /* ...when the server says they don't exist (404 and the like) */
#define DROPS_IN_A_ROW 3    /* requests that die before we check that the server is still there */
#define BATCH 10            /* articles asked for in one go */
#define BATCH_FAILS 2       /* batches that go wrong before a sync asks for one article at a time */
#define DROPS_MAX 10        /* and in one sync, before leaving the rest for the next */

typedef struct {
	const rk_config* cfg;
	api_ctx          api;
	sync_status_cb   cb;
	void*            user;
	sync_result*     res;
	rk_store*        st;
	int              batch_fails;
	int              drops, drops_row; /* downloads whose connection died, though the server is up */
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

/* Has the note been changed in Readeck as well? Then keep both. Returns the HTTP status, 0 offline. */
static int merge_note(ctx* c, rk_item* it)
{
	jval* now = api_get(&c->api, it->id);
	if (!now) return c->api.last.status;
	const char* theirs = json_str(now, "note", "");
	if (strcmp(theirs, it->note_base) && strcmp(theirs, it->note)) {
		sbuf b;
		sb_init(&b);
		sb_puts(&b, theirs);
		if (b.len && it->note[0]) sb_puts(&b, "\n\n");
		sb_puts(&b, it->note);
		item_set_str(&it->note, b.s);
		sb_free(&b);
		slog(c, "%s: its note was changed in Readeck too, both are kept", it->id);
	}
	item_set_str(&it->note_base, theirs);
	json_free(now);
	return 200;
}

static int push_item(ctx* c, rk_item* it)
{
	int got = it->want_note ? merge_note(c, it) : 200;
	if (got != 200) return got;
	sbuf b;
	sb_init(&b);
	bool first = true;
	sb_putc(&b, '{');
#define SEP (first ? (first = false, "") : ",")
	if (it->dirty) sb_printf(&b, "%s\"read_progress\":%d", SEP, it->progress);
	if (it->want_archive && !it->archive_sent) sb_printf(&b, "%s\"is_archived\":true", SEP);
	if (it->want_mark) sb_printf(&b, "%s\"is_marked\":%s", SEP, it->mark_value ? "true" : "false");
	if (it->want_note) { sb_printf(&b, "%s\"note\":", SEP); sb_json_str(&b, it->note); }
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

/* Send one highlight. Returns the HTTP status, 0 offline. */
static int push_highlight(ctx* c, const char* item, rk_highlight* h)
{
	if (h->deleted) {
		int st = h->id[0] ? api_annotation_delete(&c->api, item, h->id) : 204; /* never sent: just forget it */
		return st == 404 ? 204 : st;
	}
	int st = 404;
	for (int create = !h->id[0]; create <= 1 && st == 404; create++) { /* gone in Readeck: the change here wins, make it again */
		sbuf b;
		sb_init(&b);
		hl_payload(&b, h, create);
		st = create ? api_annotation_create(&c->api, item, b.s, h->id, sizeof(h->id))
		            : api_annotation_update(&c->api, item, h->id, b.s);
		sb_free(&b);
	}
	return st;
}

static int push_highlights(ctx* c, rk_item* it)
{
	rk_highlights hs;
	hl_load(c->st, it->id, &hs);
	for (size_t i = 0; i < hs.n; i++) {
		rk_highlight* h = &hs.v[i];
		if (!h->deleted && !h->dirty) continue;
		int st = push_highlight(c, it->id, h);
		if (!st) { hl_free(&hs); return -1; }
		if (st >= 200 && st < 300) {
			/* note it on disk straight away: the reader may be adding highlights to the same file */
			hl_settle(c->st, it->id, h);
			c->res->highlights++;
		} else if (h->deleted) {
			slog(c, "highlight delete HTTP %d", st);
		} else {
			slog(c, "highlight on %s: HTTP %d", it->id, st);
			if (st == 404) continue; /* the bookmark is gone: the pull finds out for sure */
			fail(c, "Readeck didn't accept a highlight in \xE2\x80\x9C%.80s\xE2\x80\x9D (HTTP %d). It's kept on the Kindle.",
			     it->title, st);
		}
	}
	hl_free(&hs);
	return 0;
}

/* Archived in Readeck, but a highlight hasn't been accepted: the only copy is here, so the article
 * stays until it is (or the highlight is removed). push() lets go of it then. */
static void keep_for_highlight(ctx* c, rk_item* it)
{
	slog(c, "%s kept for now: it's open, or has a highlight that isn't sent", it->id);
	it->want_archive = it->archive_sent = true;
}

/* Links tapped in an article. They're pinned, like links saved in Browse. Readeck needs a moment to
 * fetch the page, so the article itself usually comes with the next sync. */
static int push_links(ctx* c)
{
	int   skip = 0;
	char* url;
	while ((url = links_next(c->st, skip))) {
		char id[64] = "";
		int  code   = api_save_link(&c->api, url, id, sizeof(id));
		if (!code || code == 401 || code == 403) {
			free(url);
			return code ? (auth_failed(c, code), -2) : -1;
		}
		if (code >= 200 && code < 300) {
			links_drop(c->st, url);
			c->res->pushed++;
			rk_item* it = id[0] ? store_find(c->st, id) : NULL;
			if (id[0] && !it) it = store_add(c->st, id);
			if (it) it->pinned = true;
			slog(c, "link saved as %s", id);
		} else if (code == 400 || code == 422) { /* it never will */
			links_drop(c->st, url);
			slog(c, "Readeck doesn't take %s: HTTP %d", url, code);
			fail(c, "Readeck couldn't save a link you tapped: %.120s", url);
		} else {
			skip++;
			slog(c, "saving a link: HTTP %d", code);
			fail(c, "Readeck couldn't save a link right now (HTTP %d).", code);
		}
		free(url);
	}
	return 0;
}

static int push(ctx* c)
{
	int rc = push_links(c);
	if (rc) { store_save(c->st); return rc; }
	rk_store* st    = c->st;
	int       total = 0, done = 0;
	for (size_t i = 0; i < st->count; i++)
		if (item_pending(&st->items[i])) total++;
	char(*ids)[64];
	size_t nids = store_hl_ids(st, &ids);
	for (size_t i = 0; i < nids && !rc; i++) {
		rk_item* it = store_find(st, ids[i]);
		if (it) rc = push_highlights(c, it);
	}
	free(ids);
	if (rc) return rc;
	for (size_t i = 0; i < st->count;) {
		rk_item* it = &st->items[i];
		if (!item_pending(it)) { i++; continue; }
		status(c, "Sending your changes", done++, total);
		char id[64];
		snprintf(id, sizeof(id), "%s", it->id);
		bool was_sent = it->archive_sent;
		if (was_sent && !it->dirty && !it->want_mark && !it->want_note && !(it->add_labels && *it->add_labels) &&
		    !(it->del_labels && *it->del_labels)) { /* only its highlights were left */
			if (store_remove_sent(st, id)) slog(c, "%s archived", id);
			else i++;
			continue;
		}
		int  code     = push_item(c, it);
		if (!code) return -1;
		if (auth_failed(c, code)) return -2;
		if (code == 404) { /* deleted in Readeck: nowhere left to send anything */
			slog(c, "%s gone on server", it->id);
			store_remove(st, it->id);
			continue;
		}
		if (code >= 200 && code < 300 && it->want_archive) {
			c->res->pushed += !was_sent;
			if (store_remove_sent(st, id)) { slog(c, "%s archived", id); continue; }
			keep_for_highlight(c, it);
		}
		if (code >= 200 && code < 300) {
			if (it->dirty) it->server_progress = it->progress;
			if (it->want_mark) it->server_marked = it->mark_value;
			it->dirty = it->want_mark = it->want_note = false;
			free(it->add_labels); it->add_labels = NULL;
			free(it->del_labels); it->del_labels = NULL;
			c->res->pushed += !it->want_archive;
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
	size_t at; /* where ids_has looks first */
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

static bool ids_has(idlist* l, const char* id)
{
	for (size_t k = 0, i = l->at; k < l->n; k++, i++) { /* asked for in much the same order, usually */
		if (i >= l->n) i = 0;
		if (strcmp(l->ids[i], id)) continue;
		l->at = i + 1;
		return true;
	}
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
	if (it->downloaded && strcmp(it->updated, json_str(b, "updated", ""))) it->hl_stale = true;
	if (it->archive_sent && !json_bool(b, "is_archived", false)) it->want_archive = it->archive_sent = false; /* taken out of the archive again */
	it->server_progress = sp;
	it->server_marked   = json_bool(b, "is_marked", false);
	it->has_article     = json_bool(b, "has_article", true) && (int) json_num(b, "state", 0) != 2;
	it->word_count      = (int) json_num(b, "word_count", 0);
	const jval* res = json_get(b, "resources");
	const jval* img = res && res->type == J_OBJ ? json_get(res, "image") : NULL;
	bool        pic = !strcmp(json_str(b, "type", ""), "photo") && !json_bool(b, "has_article", true) && (int) json_num(b, "state", 0) != 2 &&
	           img && img->type == J_OBJ && *json_str(img, "src", "");
	item_set_str(&it->picture, pic ? json_str(img, "src", "") : "");
	item_set_str(&it->about, pic ? json_str(b, "description", "") : "");
	if (pic) it->has_article = true; /* picture_article() makes one */
	item_set_str(&it->title, json_str(b, "title", "(untitled)"));
	const char* site = json_str(b, "site_name", NULL);
	if (!site || !*site) site = json_str(b, "site", "");
	item_set_str(&it->site, site);
	item_set_str(&it->url, json_str(b, "url", ""));
	sbuf  who;
	sb_init(&who);
	jval* au = json_get(b, "authors");
	for (jval* a = au && au->type == J_ARR ? au->child : NULL; a; a = a->next)
		if (a->type == J_STR && *a->str) {
			if (who.len) sb_puts(&who, ", ");
			sb_puts(&who, a->str);
		}
	item_set_str(&it->authors, who.s ? who.s : "");
	sb_free(&who);
	jval* note = json_get(b, "note");
	if (note && note->type == J_STR) {
		st->server_notes = true;
		if (!it->want_note) item_set_str(&it->note, note->str);
	}
	snprintf(it->published, sizeof(it->published), "%.10s", json_str(b, "published", ""));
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
		if (ids_has(&seen, it->id) || (item_pending(it) && !it->archive_sent) || it->in_collection) { i++; continue; }
		bool unsent = hl_any_pending(st, it->id);
		if (it->pinned || unsent || store_is_open(st, it->id)) {
			jval* b = api_get(&c->api, it->id);
			if (b) {
				if (!it->pinned && json_bool(b, "is_archived", false)) keep_for_highlight(c, it);
				apply_remote(st, b, NULL);
				json_free(b);
				i++;
				continue;
			}
			if (c->api.last.status != 404) { i++; continue; } /* keep on errors */
		}
		bool had = it->downloaded;
		if (unsent || store_is_open(st, it->id)) store_remove(st, it->id); /* deleted in Readeck, highlights and all */
		else if (!store_remove_sent(st, it->id)) { i++; continue; } /* highlighted just now */
		c->res->removed += had;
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

/* The server wouldn't give us a list. Says so; returns -1 offline, -2 otherwise. */
static int list_failed(ctx* c)
{
	int code = c->api.last.status;
	if (!code) return -1;
	if (!auth_failed(c, code)) {
		fail(c, "Readeck sent an unexpected answer (HTTP %d).", code);
		slog(c, "list: HTTP %d", code);
	}
	return -2;
}

/* Fetch metadata for a list of ids (chunks of 50) and apply it */
static int fetch_ids(ctx* c, char** ids, size_t n)
{
	for (size_t off = 0; off < n; off += 50) {
		size_t    k = n - off < 50 ? n - off : 50;
		api_query q = { .archived = -1, .limit = (int) k, .ids = (const char* const*) ids + off, .nids = (int) k };
		jval*     arr = api_list(&c->api, &q, NULL);
		if (!arr) return list_failed(c);
		for (jval* b = arr->child; b; b = b->next) {
			const char* id = json_str(b, "id", NULL);
			if (!id) continue;
			rk_item* it     = store_find(c->st, id);
			bool     pinned = it && it->pinned;
			if (json_bool(b, "is_archived", false)) {
				/* archived elsewhere: drop unless we're keeping it on purpose */
				if (it && !it->pinned && !it->in_collection && !item_pending(it)) {
					bool had = it->downloaded;
					if (store_remove_sent(c->st, it->id)) c->res->removed += had;
					else keep_for_highlight(c, it);
				}
				if (!pinned) continue;
			}
			apply_remote(c->st, b, &c->res->added);
		}
		json_free(arr);
	}
	return 0;
}

/* /api/bookmarks/sync: only what changed since the last sync. Returns 1 if that isn't to be had: for
 * good when the server has no such route, or just now when it (or a proxy) had a hiccup. */
static int pull_incremental(ctx* c)
{
	status(c, "Checking what changed", 0, 0);
	jval* arr = api_sync_since(&c->api, c->st->sync_since);
	int   code = c->api.last.status;
	if (!arr) {
		if (!code) return -1;
		if (auth_failed(c, code)) return -2;
		slog(c, "incremental sync not available (HTTP %d), doing a full pull", code);
		if (code == 404 || code == 405) c->st->incremental = -1;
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
	/* by the server's clock: the Kindle's may be wrong, and one that runs ahead would miss changes */
	iso_utc((c->api.last.date ? (long) c->api.last.date : now) - 120, since, sizeof(since));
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
		fail(c, code == 404 ? "The collection \xE2\x80\x9C%s\xE2\x80\x9D no longer exists in Readeck. Pick another in Settings."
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
			return list_failed(c);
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
	if (it->excluded && it->archive_sent) return false; /* removed by hand; only its highlights wait */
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
	size_t take = (size_t) (cfg->rule == RULE_ALL ? cfg->max_articles : cfg->rule_count);
	for (size_t i = 0; i < nc && i < take; i++) cand[i]->in_rule = true;
	free(cand);
	int kept = 0;
	for (size_t i = 0; i < st->count; i++) kept += sync_keep(&st->items[i]);
	return kept;
}

/* ---------------------------------------------------------------- fetch */

typedef struct {
	ctx*  c;
	char  dir[1200];
	bool  refresh;           /* fetch images we already have, too */
	int   n;
	int   missing, gone;     /* not here after this; of those, the server says there's no such image */
	int   dead;              /* connections that failed in a row */
	bool  down;              /* our own server went away */
	char  names[MAX_IMAGES][64];
} img_job;

static void fetch_image(void* u, const char* src)
{
	img_job* j = u;
	ctx*     c = j->c;
	if (j->n >= MAX_IMAGES) return;
	char* name = j->names[j->n++];
	char  path[1300];
	html_image_name(src, name, sizeof(j->names[0]));
	snprintf(path, sizeof(path), "%s/%s", j->dir, name);
	struct stat sb;
	bool        have = !stat(path, &sb);
	if (have && !j->refresh) return;
	if (src[0] != '/' && strncasecmp(src, "http://", 7) && strncasecmp(src, "https://", 8)) return; /* nothing to fetch */
	if (j->down || j->dead >= DROPS_IN_A_ROW) { j->missing++; return; }
	int code = api_download(&c->api, src, path);
	j->dead  = code ? 0 : j->dead + 1;
	if (code == 200) return;
	if (code) slog(c, "image %.80s: HTTP %d", src, code);
	else slog(c, "image %.80s: curl exit %d", src, c->api.last.curl_exit);
	if (!code && http_unreachable(&c->api.last) && (src[0] == '/' || http_same_origin(c->cfg->server, src))) j->down = true;
	j->missing++;
	if (code >= 400 && code < 500 && code != 408 && code != 425 && code != 429) j->gone++;
}

/* Fetch an article's missing images (all of them with refresh) and note whether it now has them.
 * Returns -1 when our server can't be reached. */
static int fetch_images(ctx* c, rk_item* it, bool refresh)
{
	char path[1200];
	store_article_path(c->st, it->id, path, sizeof(path));
	char* html = read_file(path, NULL);
	if (!html) return 0;
	img_job* j = calloc(1, sizeof(*j));
	if (!j) abort();
	j->c       = c;
	j->refresh = refresh;
	store_image_dir(c->st, it->id, j->dir, sizeof(j->dir));
	mkdir(j->dir, 0755);
	html_each_image(html, fetch_image, j);
	free(html);
	if (refresh) { /* images the new text no longer uses */
		DIR*           d = opendir(j->dir);
		struct dirent* e;
		while (d && (e = readdir(d))) {
			bool used = e->d_name[0] == '.';
			for (int i = 0; i < j->n && !used; i++) used = !strcmp(j->names[i], e->d_name);
			if (used) continue;
			char p[1500];
			snprintf(p, sizeof(p), "%s/%s", j->dir, e->d_name);
			unlink(p);
		}
		if (d) closedir(d);
	}
	int rc = j->down ? -1 : 0;
	if (!j->missing) {
		it->images_done = true;
		it->image_tries = 0;
	} else if (!rc) { /* being offline isn't the images' fault */
		it->images_done = false;
		it->image_tries++;
		if (it->image_tries >= (j->gone == j->missing ? IMAGE_TRIES_GONE : IMAGE_TRIES)) {
			slog(c, "%s: giving up on %d missing images", it->id, j->missing);
			it->images_done = true;
		} else c->res->images_missing++;
	} else it->images_done = false;
	free(j);
	store_measure(c->st, it);
	return rc;
}

/* The article's highlights as the server has them (arr, NULL for none), plus what's unsent here */
static void merge_highlights(ctx* c, rk_item* it, const jval* arr)
{
	it->hl_stale = false;
	rk_highlights local, out = { 0 };
	int           lock = hl_lock(c->st); /* after the network call: the reader may be waiting to save */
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
	for (const jval* a = arr ? arr->child : NULL; a; a = a->next) {
		const char* id   = json_str(a, "id", "");
		bool        skip = false;
		for (size_t i = 0; i < out.n; i++)
			if (*id && !strcmp(out.v[i].id, id)) skip = true;
		if (skip) continue;
		rk_highlight* h = hl_add(&out);
		snprintf(h->id, sizeof(h->id), "%s", id);
		snprintf(h->key, sizeof(h->key), "%s", id);
		for (size_t i = 0; i < local.n; i++)
			if (*id && !strcmp(local.v[i].id, id)) {
				snprintf(h->key, sizeof(h->key), "%s", local.v[i].key);
				h->created = local.v[i].created;
			}
		snprintf(h->start_sel, sizeof(h->start_sel), "%s", json_str(a, "start_selector", ""));
		snprintf(h->end_sel, sizeof(h->end_sel), "%s", json_str(a, "end_selector", ""));
		h->start_off = (int) json_num(a, "start_offset", 0);
		h->end_off   = (int) json_num(a, "end_offset", 0);
		snprintf(h->color, sizeof(h->color), "%s", json_str(a, "color", "yellow"));
		h->text = strdup(json_str(a, "text", ""));
		const char* note = json_str(a, "note", "");
		h->note = *note ? strdup(note) : NULL;
	}
	hl_save(c->st, it->id, &out);
	hl_unlock(lock);
	hl_free(&local);
	hl_free(&out);
}

/* Returns -1 when the server can't be reached. Until it works, the item stays marked stale. */
static int merge_remote_highlights(ctx* c, rk_item* it)
{
	jval* arr = api_annotations(&c->api, it->id);
	if (!arr) {
		int code = c->api.last.status;
		slog(c, "highlights of %s: HTTP %d", it->id, code);
		it->hl_stale = !(code == 404 || code == 405); /* gone, or no such thing here: don't keep asking */
		return !code && http_unreachable(&c->api.last) ? -1 : 0;
	}
	merge_highlights(c, it, arr);
	json_free(arr);
	return 0;
}
/* The text is on the Kindle: now its images and highlights (ask: the server may have some).
 * Returns -1 when the server can't be reached. */
static int got_article(ctx* c, rk_item* it, bool refresh, bool ask)
{
	it->dl_failed        = false;
	it->downloaded       = true;
	it->downloaded_words = it->word_count;
	int rc = 0;
	if (refresh || !c->cfg->download_images) it->image_tries = 0;
	it->images_done = false;
	it->hl_stale    = true;
	if (c->cfg->download_images || it->picture[0]) rc = fetch_images(c, it, refresh); /* measures it, too */
	else store_measure(c->st, it);
	if (!rc && ask) rc = merge_remote_highlights(c, it);
	else if (!rc) merge_highlights(c, it, NULL);
	c->res->downloaded++;
	return rc;
}

static void put_escaped(sbuf* b, const char* t)
{
	for (; *t; t++) {
		if (*t == '&') sb_puts(b, "&amp;");
		else if (*t == '<') sb_puts(b, "&lt;");
		else if (*t == '"') sb_puts(b, "&quot;");
		else sb_putc(b, *t);
	}
}

/* Readeck has no text for a bookmarked picture: write the page that shows it */
static int picture_article(const rk_item* it, const char* path)
{
	sbuf b;
	sb_init(&b);
	sb_puts(&b, "<section><figure><img src=\"");
	put_escaped(&b, it->picture);
	sb_puts(&b, "\" alt=\"");
	put_escaped(&b, it->title);
	sb_puts(&b, "\">");
	if (it->about[0] && strcmp(it->about, it->title)) {
		sb_puts(&b, "<figcaption>");
		put_escaped(&b, it->about);
		sb_puts(&b, "</figcaption>");
	}
	sb_puts(&b, "</figure></section>\n");
	int rc = write_file_atomic(path, b.s, b.len);
	sb_free(&b);
	return rc;
}

/* 0 downloaded, 1 this article wouldn't come (retried next time), -1 the server can't be reached.
 * The new text replaces the old only once it's all here. */
static int fetch_item(ctx* c, rk_item* it, bool refresh)
{
	char path[1200];
	store_article_path(c->st, it->id, path, sizeof(path));
	if (it->picture[0] && !picture_article(it, path)) return got_article(c, it, refresh, false);
	int code = api_article(&c->api, it->id, path);
	if (code != 200) {
		/* one bad article (e.g. a proxy 502 on a huge page, or a connection that's dropped every time)
		 * shouldn't fail the whole sync, or stop the ones after it: count it, it's retried next time */
		http_resp last = c->api.last;
		if (!code && http_unreachable(&last)) return -1;
		char why[80];
		if (code) snprintf(why, sizeof(why), "HTTP %d", code);
		else snprintf(why, sizeof(why), "%s", http_error_text(&last));
		slog(c, "article %s: %s", it->id, why);
		it->dl_failed = true;
		if (!c->res->not_downloaded++) snprintf(c->res->dl_error, sizeof(c->res->dl_error), "%s", why);
		if (code) { c->drops_row = 0; return 1; }
		c->drops++;
		if (++c->drops_row >= DROPS_IN_A_ROW) { /* bad articles, or is the connection gone? */
			json_free(api_info(&c->api));
			if (!c->api.last.status) { c->api.last = last; return -1; }
			c->drops_row = 0;
		}
		return 1;
	}
	c->drops_row = 0;
	return got_article(c, it, refresh, true);
}

/* ---- several articles in one request ---- */

typedef struct {
	const char* id;       /* not terminated: these point into the answer */
	const char* type;
	const char* location;
	size_t      nid, ntype, nlocation;
	const char* body;
	size_t      len;
	long        want; /* Content-Length, -1 if it doesn't say */
} part;

static void part_header(part* p, const char* l, size_t n)
{
	const char* v = memchr(l, ':', n);
	if (!v) return;
	size_t k = (size_t) (v++ - l);
	while (v < l + n && (*v == ' ' || *v == '\t')) v++;
	size_t m = (size_t) (l + n - v);
#define IS(name) (k == sizeof(name) - 1 && !strncasecmp(l, name, k))
	if (IS("Bookmark-Id")) p->id = v, p->nid = m;
	else if (IS("Type")) p->type = v, p->ntype = m;
	else if (IS("Location")) p->location = v, p->nlocation = m;
	else if (IS("Content-Length")) {
		p->want = 0;
		for (size_t i = 0; i < m && v[i] >= '0' && v[i] <= '9' && p->want < 1L << 30; i++) p->want = p->want * 10 + (v[i] - '0');
	}
#undef IS
}

/* Calls cb for every complete part of a multipart body. The first line is the boundary. */
static void each_part(const char* s, size_t n, void (*cb)(void* u, const part* p), void* u)
{
	const char* end = s + n;
	const char* nl  = memmem(s, n, "\r\n", 2);
	char        sep[200];
	size_t      sn = nl ? (size_t) (nl - s) : 0;
	if (sn < 3 || sn + 2 >= sizeof(sep) || memcmp(s, "--", 2)) return;
	memcpy(sep, "\r\n", 2);
	memcpy(sep + 2, s, sn);
	sn += 2;
	const char* at = nl + 2;
	for (;;) {
		part p = { .want = -1 };
		for (;;) { /* headers, up to an empty line */
			const char* e = memmem(at, (size_t) (end - at), "\r\n", 2);
			if (!e) return;
			size_t l = (size_t) (e - at);
			if (l) part_header(&p, at, l);
			at = e + 2;
			if (!l) break;
		}
		p.body        = at;
		const char* e = memmem(at, (size_t) (end - at), sep, sn);
		if (!e) return; /* cut off: this part can't be trusted */
		p.len = (size_t) (e - at);
		if (p.want < 0 || (size_t) p.want == p.len) cb(u, &p);
		at = e + sn;
		if (end - at < 2 || memcmp(at, "\r\n", 2)) return; /* "--": that was the last one */
		at += 2;
	}
}

static bool part_is(const char* v, size_t n, const char* want) { return n == strlen(want) && !memcmp(v, want, n); }

typedef struct {
	char dir[1200];
	int  n;
	char names[MAX_IMAGES][64];
	bool got, highlights;
} batch_item;

typedef struct {
	ctx*       c;
	rk_item**  v;
	int        n, images;
	batch_item b[BATCH];
} batch;

static void batch_image(void* u, const char* src)
{
	batch_item* b = u;
	if (b->n < MAX_IMAGES) html_image_name(src, b->names[b->n++], sizeof(b->names[0]));
}

static bool save_part(const char* path, const part* p)
{
	char tmp[1400];
	snprintf(tmp, sizeof(tmp), "%s.part", path);
	FILE* f = fopen(tmp, "wb");
	if (!f) return false;
	bool ok = fwrite(p->body, 1, p->len, f) == p->len;
	if (fclose(f)) ok = false;
	if (ok && !rename(tmp, path)) return true;
	unlink(tmp);
	return false;
}

static void batch_part(void* u, const part* p)
{
	batch* j = u;
	int    i = 0;
	while (i < j->n && !part_is(p->id, p->nid, j->v[i]->id)) i++;
	if (i == j->n || !p->len) return;
	batch_item* b = &j->b[i];
	char        path[1300];
	if (part_is(p->type, p->ntype, "html")) { /* comes before its images */
		store_article_path(j->c->st, j->v[i]->id, path, sizeof(path));
		if (!save_part(path, p)) return;
		b->got        = true;
		b->highlights = memmem(p->body, p->len, "<rd-annotation", 14) != NULL;
		if (!j->c->cfg->download_images) return;
		char* html    = strndup(p->body, p->len);
		if (!html) abort();
		store_image_dir(j->c->st, j->v[i]->id, b->dir, sizeof(b->dir));
		mkdir(b->dir, 0755);
		html_each_image(html, batch_image, b);
		free(html);
	} else if (b->got && part_is(p->type, p->ntype, "resource")) {
		char src[2048], name[64];
		if (p->nlocation >= sizeof(src)) return;
		snprintf(src, sizeof(src), "%.*s", (int) p->nlocation, p->location ? p->location : "");
		html_image_name(src, name, sizeof(name));
		for (int k = 0; k < b->n; k++)
			if (!strcmp(b->names[k], name)) { /* the others: thumbnails, icons, images the text doesn't show */
				snprintf(path, sizeof(path), "%s/%s", b->dir, name);
				if (save_part(path, p)) j->images++;
				return;
			}
	}
}

/* Ask for these articles together. The ones that come are marked downloaded; the caller asks for the
 * rest one at a time. Returns -1 when the server can't be reached. */
static int fetch_batch(ctx* c, rk_item** v, int n)
{
	const char* ids[BATCH];
	for (int i = 0; i < n; i++) ids[i] = v[i]->id;
	char path[1200];
	snprintf(path, sizeof(path), "%s/articles/batch", c->st->dir); /* not in /tmp, which is memory */
	int code = api_batch(&c->api, ids, n, c->cfg->download_images, path);
	if (code != 200) {
		if (!code && http_unreachable(&c->api.last)) return -1;
		if (code) slog(c, "batch of %d articles: HTTP %d", n, code);
		else slog(c, "batch of %d articles: %s", n, http_error_text(&c->api.last));
		c->batch_fails = code ? BATCH_FAILS : c->batch_fails + 1; /* no such thing here, or a bad moment? */
		return 0;
	}
	int         fd = open(path, O_RDONLY | O_CLOEXEC), rc = 0, got = 0, images = 0;
	struct stat sb;
	char*       s = MAP_FAILED;
	if (fd >= 0 && !fstat(fd, &sb) && sb.st_size > 0) s = mmap(NULL, (size_t) sb.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
	if (fd >= 0) close(fd);
	if (s != MAP_FAILED) {
		batch* j = calloc(1, sizeof(*j));
		if (!j) abort();
		j->c = c;
		j->v = v;
		j->n = n;
		each_part(s, (size_t) sb.st_size, batch_part, j);
		munmap(s, (size_t) sb.st_size);
		for (int i = 0; i < n; i++) {
			if (!j->b[i].got) continue;
			got++;
			/* what's missing is asked for here; highlights only if the text shows some */
			if (!rc) rc = got_article(c, v[i], false, j->b[i].highlights);
			else { /* the connection went: it's readable, the rest comes with the next sync */
				v[i]->downloaded       = v[i]->hl_stale = true;
				v[i]->dl_failed        = v[i]->images_done = false;
				v[i]->downloaded_words = v[i]->word_count;
				store_measure(c->st, v[i]);
				c->res->downloaded++;
			}
		}
		images = j->images;
		free(j);
	}
	unlink(path);
	slog(c, "batch: %d of %d articles, %d images", got, n, images);
	if (!got) c->batch_fails++;
	return rc;
}
static int fetch(ctx* c)
{
	rk_store* st    = c->st;
	int       total = 0, done = 0;
	for (size_t i = 0; i < st->count; i++) {
		rk_item* it = &st->items[i];
		bool     keep = sync_keep(it);
		if (!keep && it->downloaded && !store_is_open(st, it->id)) {
			store_delete_files(st, it);
			c->res->removed++;
		}
		if (keep && !it->downloaded && it->has_article && !it->excluded) total++;
	}
	store_save(st);
	bool* tried = calloc(st->count ? st->count : 1, sizeof(bool));
	if (!tried) abort();
	/* the ones that went wrong last time go last, so they can't hold up the rest */
	for (int again = 0; again < 2; again++) {
		size_t batched = 0; /* asked for together up to here */
		for (size_t i = 0; i < st->count; i++) {
			rk_item* it = &st->items[i];
			if (!sync_keep(it) || !it->has_article || it->downloaded || it->excluded) continue;
			if (!again && it->dl_failed) continue;
			if (tried[i]) continue;
			if (!again && i >= batched && c->batch_fails < BATCH_FAILS) {
				rk_item* v[BATCH];
				size_t   at[BATCH];
				int      n = 0;
				for (batched = i; batched < st->count && n < BATCH; batched++) {
					rk_item* x = &st->items[batched];
					if (sync_keep(x) && x->has_article && !x->picture[0] && !x->downloaded && !x->excluded && !x->dl_failed) {
						at[n]  = batched;
						v[n++] = x;
					}
				}
				if (n > 1) {
					status(c, "Downloading articles", done, total);
					int rc = fetch_batch(c, v, n);
					for (int k = 0; k < n; k++)
						if (v[k]->downloaded) { tried[at[k]] = true; done++; }
					store_save(st);
					if (rc < 0) { free(tried); return -1; }
					if (it->downloaded) continue;
				}
			}
			tried[i] = true;
			if (c->drops >= DROPS_MAX) {
				slog(c, "%d connections dropped, leaving the rest for the next sync", c->drops);
				c->res->not_downloaded++;
				continue;
			}
			status(c, "Downloading articles", done++, total);
			int rc = fetch_item(c, it, false);
			if (rc < 0) { store_save(st); free(tried); return -1; }
			if (done % 5 == 0) store_save(st);
		}
	}
	/* images that didn't come with their article, or were switched off then */
	for (size_t i = 0; i < st->count; i++) {
		rk_item* it = &st->items[i];
		if (!it->downloaded || it->images_done) continue;
		if (!c->cfg->download_images && !it->picture[0]) { it->image_tries = 0; continue; } /* a fresh start when they're back on */
		if (tried[i]) continue; /* just now */
		status(c, "Checking for missing images", 0, 0);
		if (fetch_images(c, it, false)) { store_save(st); free(tried); return -1; }
	}
	free(tried);
	store_save(st);
	return 0;
}

/* ---------------------------------------------------------------- whose library is this? */

static bool same_server(const char* a, const char* b)
{
	if (!http_same_origin(a, b) && !http_same_origin(b, a)) return !strcmp(a, b);
	const char* pa = strchr(strstr(a, "://") + 3, '/');
	const char* pb = strchr(strstr(b, "://") + 3, '/');
	return !strcmp(pa ? pa : "", pb ? pb : "");
}

/* Does the library belong to the server and account we're signed in to? 0 yes, 1 no, -1 can't reach
 * the server, -2 it won't say. A new address for the same Readeck (http -> https, another name)
 * or a renamed account still knows our articles, so ask before calling it another library: ids are
 * unique, and an account only sees its own. */
static int check_library(ctx* c)
{
	rk_store* st = c->st;
	char      account[128];
	int       code = api_account(&c->api, account, sizeof(account));
	if (!code) return -1;
	if (code == 401) { auth_failed(c, code); return -2; }
	bool server = st->owner_server[0] && same_server(st->owner_server, c->cfg->server);
	bool known  = server && (!account[0] || !strcmp(account, st->owner_account));
	bool same   = !st->count || known;
	if (!st->count && st->owner_server[0] && !known) { /* nothing to lose, but ask the new one for everything */
		st->sync_since[0] = st->rule_key[0] = '\0';
		st->full_sync_at  = 0;
		st->incremental   = 0;
	}
	if (!same) {
		const char* ids[50];
		size_t      n = 0, step = st->count / 50 + 1;
		for (size_t i = 0; i < st->count && n < 50; i += step) ids[n++] = st->items[i].id;
		api_query q   = { .archived = -1, .limit = (int) n, .ids = ids, .nids = (int) n };
		jval*     arr = api_list(&c->api, &q, NULL);
		code          = c->api.last.status;
		if (!arr) {
			if (!code) return -1;
			if (!auth_failed(c, code)) fail(c, "Readeck sent an unexpected answer (HTTP %d).", code);
			return -2;
		}
		for (jval* b = arr->child; b && !same; b = b->next) same = store_find(st, json_str(b, "id", "")) != NULL;
		json_free(arr);
	}
	if (!same) return 1;
	snprintf(st->owner_server, sizeof(st->owner_server), "%s", c->cfg->server);
	if (account[0] || !server) snprintf(st->owner_account, sizeof(st->owner_account), "%s", account);
	return 0;
}

int sync_check_library(const rk_config* cfg, rk_store* st, const char* tmp_dir)
{
	sync_result res;
	ctx         c;
	init_ctx(&c, cfg, st, tmp_dir, NULL, NULL, &res);
	int rc = check_library(&c);
	return rc < 0 ? -1 : rc;
}

/* Changes made for another server or account must not go to this one */
static int refuse_other(ctx* c)
{
	int n = store_unsent(c->st);
	fail(c, "This Kindle still has unsent changes in %d article%s%s for %s. To let them go and switch, connect again in Device → Server.",
	     n, n == 1 ? "" : "s", links_count(c->st) ? " or saved links" : "", c->st->owner_server[0] ? c->st->owner_server : "another account");
	slog(c, "the library is for %s (%s), not %s", c->st->owner_server, c->st->owner_account, c->cfg->server);
	return -2;
}

/* Fetch the highlights of articles that changed in Readeck, now or in a sync that didn't get to it */
static int refresh_highlights(ctx* c)
{
	for (size_t i = 0; i < c->st->count; i++) {
		rk_item* it = &c->st->items[i];
		if (it->downloaded && it->hl_stale && merge_remote_highlights(c, it)) return -1;
	}
	return 0;
}

static void count_pending(ctx* c)
{
	c->res->pending += links_count(c->st);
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
	if (!info && !c.api.last.status) {
		offline(&c);
		count_pending(&c);
		return -1;
	}
	int rc = check_library(&c);
	if (rc == 1) {
		if (store_unsent(st)) rc = refuse_other(&c);
		else {
			slog(&c, "now on %s: starting a new library (it was for %s)", cfg->server, st->owner_server);
			store_reset(st);
			res->switched = true;
			rc            = check_library(&c); /* empty now: notes whose it is */
			store_save(st);
		}
	}
	if (rc) {
		json_free(info);
		if (rc == -1) offline(&c);
		count_pending(&c);
		return rc;
	}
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
	}

	rc = push(&c);
	if (rc == -1) { offline(&c); count_pending(&c); store_save(st); return -1; }
	if (rc) { count_pending(&c); return rc; }

	char key[300];
	rule_summary(cfg, key, sizeof(key));
	strncat(key, cfg->rule_collection, sizeof(key) - strlen(key) - 1);
	strncat(key, "|3", sizeof(key) - strlen(key) - 1); /* raise it when apply_remote keeps something new: everything is read again once */
	bool force_full = strcmp(key, st->rule_key) != 0;
	rc = collect(&c);
	if (rc == 0) rc = pull(&c, force_full);
	if (rc == 0) {
		snprintf(st->rule_key, sizeof(st->rule_key), "%s", key);
		sync_apply_rule(cfg, st, (long) time(NULL));
		rc = refresh_highlights(&c);
		if (!rc) rc = fetch(&c);
	}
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
	int rc = check_library(&c);
	if (rc == 1) rc = store_unsent(st) ? refuse_other(&c) : 0;
	else if (!rc) rc = push(&c);
	if (rc == -1) offline(&c);
	count_pending(&c);
	return rc;
}

int sync_fetch_one(const rk_config* cfg, rk_store* st, const char* tmp_dir, const char* id, bool refresh, char* err, size_t errn)
{
	sync_result res;
	ctx         c;
	init_ctx(&c, cfg, st, tmp_dir, NULL, NULL, &res);
	if (st->count && st->owner_server[0] && !same_server(st->owner_server, cfg->server)) {
		snprintf(err, errn, "The server has changed: sync first.");
		return -1;
	}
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
	int rc       = fetch_item(&c, it, refresh);
	bool have    = c.res->downloaded > 0; /* the text is in, even if the connection went during its images */
	store_save(st);
	if (rc && !have) {
		if (res.error[0]) snprintf(err, errn, "%s", res.error);
		else if (res.dl_error[0]) snprintf(err, errn, "Readeck wouldn't send the article (%s).", res.dl_error);
		else snprintf(err, errn, "Download failed.");
		return -1;
	}
	return 0;
}
