/* CLI for exercising sync without the UI (also used by bin/sync.sh on the Kindle):
 *   rk-cli <base_dir> sync | list [all] | progress <id> <pct> | archive <id> | fav <id> 0|1
 *          label <id> +name|-name | pin <id> | exclude <id> | fetch <id> | oauth | hl <id> <sel> <a> <b> <color>
 *          hledit <id> <highlight> <color> | hldel <id> <highlight> (its Readeck id, or its key from "hls")
 *          refetch <id> (re-download) | forget (empty the library, e.g. to change server with unsent changes)
 *          save <url> (save a link to Readeck) | search <text> (list matching server bookmarks)
 */
#include "../src/api.h"
#include "../src/config.h"
#include "../src/html.h"
#include "../src/search.h"
#include "../src/dict.h"
#include "../src/store.h"
#include "../src/sync.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void cb(void* u, const char* msg, int done, int total)
{
	(void) u;
	fprintf(stderr, "  %s %d/%d\n", msg, done, total);
}

int main(int argc, char** argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: %s <base_dir> <command> ...\n", argv[0]);
		return 2;
	}
	rk_config cfg;
	config_defaults(&cfg, argv[1]);
	char p[1100];
	snprintf(p, sizeof(p), "%s/config.ini", argv[1]);
	config_load(&cfg, p);
	settings_load(&cfg);
	/* the app (or another rk-cli) has the library: a sync just skips, other commands wait a little */
	bool is_sync = !strcmp(argv[2], "sync");
	bool is_hl   = !strncmp(argv[2], "hl", 2); /* only touches one highlights file, which has its own lock */
	int  lock    = getenv("RK_AS_READER") && is_hl ? -2 : store_lock(cfg.data_dir, is_sync ? 0 : 30); /* tests: highlight during a sync, as the app does */
	if (lock == -1) {
		if (is_sync) printf("rc=-3 busy: Readeck or another sync is using the library\n");
		else fprintf(stderr, "the library is in use (Readeck is open or a sync is running)\n");
		return 3;
	}
	rk_store st;
	if (store_open(&st, cfg.data_dir)) { fprintf(stderr, "library.json unreadable\n"); return 1; }
	const char* tmp = getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";

	const char* cmd = argv[2];
	rk_item*    it  = argc >= 4 ? store_find(&st, argv[3]) : NULL;
	int         rc  = 0;
	if (!strcmp(cmd, "sync")) {
		sync_result r;
		rc = sync_run(&cfg, &st, tmp, getenv("RK_QUIET") ? NULL : cb, NULL, &r);
		printf("rc=%d pushed=%d added=%d removed=%d downloaded=%d highlights=%d errors=%d not_downloaded=%d images_missing=%d pending=%d %s\n", rc,
		       r.pushed, r.added, r.removed, r.downloaded, r.highlights, r.errors, r.not_downloaded, r.images_missing, r.pending, r.error);
		if (getenv("RK_DETAIL")) fputs(r.detail, stdout);
	} else if (!strcmp(cmd, "list")) {
		bool all = argc >= 4 && !strcmp(argv[3], "all");
		for (size_t i = 0; i < st.count; i++) {
			rk_item* x = &st.items[i];
			if (!all && !x->downloaded) continue;
			printf("%s\t%3d%%%s%s%s%s%s%s\t%s\n", x->id, x->progress, x->dirty ? " dirty" : "",
			       x->want_archive ? " archive" : "", x->pinned ? " pinned" : "", item_is_favourite(x) ? " fav" : "",
			       x->downloaded ? "" : " (not on kindle)", x->in_rule ? " rule" : "", x->title);
		}
	} else if (!strcmp(cmd, "progress") && it && argc >= 5) {
		int pct = atoi(argv[4]);
		store_set_progress(&st, it, pct / 100.0, pct);
	} else if (!strcmp(cmd, "note") && it && argc >= 5) {
		store_set_note(&st, it, argv[4]);
	} else if (!strcmp(cmd, "archive") && it) {
		store_mark_archive(&st, it);
	} else if (!strcmp(cmd, "fav") && it && argc >= 5) {
		store_set_favourite(&st, it, atoi(argv[4]) != 0);
	} else if (!strcmp(cmd, "label") && it && argc >= 5) {
		store_change_label(&st, it, argv[4] + 1, argv[4][0] == '+');
	} else if (!strcmp(cmd, "pin") && it) {
		it->pinned = !it->pinned;
	} else if (!strcmp(cmd, "exclude") && it) {
		it->excluded = true;
		it->pinned   = false;
	} else if (!strcmp(cmd, "forget")) {
		store_reset(&st);
	} else if ((!strcmp(cmd, "fetch") || !strcmp(cmd, "refetch")) && argc >= 4) {
		char err[256] = "";
		rc = sync_fetch_one(&cfg, &st, tmp, argv[3], cmd[0] == 'r', err, sizeof(err));
		printf("fetch rc=%d %s\n", rc, err);
	} else if (!strcmp(cmd, "hl") && it && argc >= 8) {
		rk_highlights h = { 0 };
		rk_highlight* x = hl_new(&h);
		snprintf(x->start_sel, sizeof(x->start_sel), "%s", argv[4]);
		snprintf(x->end_sel, sizeof(x->end_sel), "%s", argv[4]);
		x->start_off = atoi(argv[5]);
		x->end_off   = atoi(argv[6]);
		snprintf(x->color, sizeof(x->color), "%s", argv[7]);
		x->text = strdup("cli highlight");
		hl_put(&st, it->id, x, NULL);
		hl_free(&h);
	} else if (!strcmp(cmd, "hls") && it) {
		rk_highlights h;
		hl_load(&st, it->id, &h);
		for (size_t i = 0; i < h.n; i++)
			printf("%s %s %d-%d %s%s%s\n", h.v[i].id[0] ? h.v[i].id : h.v[i].key, h.v[i].start_sel, h.v[i].start_off, h.v[i].end_off, h.v[i].color,
			       h.v[i].dirty ? " dirty" : "", h.v[i].deleted ? " deleted" : "");
		hl_free(&h);
	} else if (((!strcmp(cmd, "hldel") && argc >= 5) || (!strcmp(cmd, "hledit") && argc >= 6)) && it) {
		rk_highlights h;
		hl_load(&st, it->id, &h);
		for (size_t i = 0; i < h.n; i++)
			if (!strcmp(h.v[i].id, argv[4]) || !strcmp(h.v[i].key, argv[4])) {
				if (cmd[2] == 'd') h.v[i].deleted = true;
				else snprintf(h.v[i].color, sizeof(h.v[i].color), "%s", argv[5]);
				hl_put(&st, it->id, &h.v[i], NULL);
			}
		hl_free(&h);
	} else if (!strcmp(cmd, "text") && it) { /* the article as the reader sees it, a line for each block */
		static const char* const T[B__COUNT] = { "title", "meta", "p", "h1", "h2", "h3", "li", "quote", "pre", "caption", "math", "hr", "img" };
		store_article_path(&st, it->id, p, sizeof(p));
		char* html = read_file(p, NULL);
		doc   d    = { 0 };
		if (html) html_to_doc(html, &d);
		for (size_t i = 0; i < d.n; i++) {
			const block* b = &d.v[i];
			printf("%s", T[b->type]);
			if (b->cell.table) printf(" %u:%d,%d+%d%s", b->cell.table, b->cell.row, b->cell.col, b->cell.span, b->cell.head ? "h" : "");
			printf(" %s|", b->path);
			for (const char* c = b->text; *c; c++) putchar(*c == '\n' ? '~' : *c);
			putchar('\n');
		}
		doc_free(&d);
		free(html);
	} else if (!strcmp(cmd, "links") && it) { /* web addresses in the article, with their words */
		store_article_path(&st, it->id, p, sizeof(p));
		char* html = read_file(p, NULL);
		doc   d    = { 0 };
		if (html) html_to_doc(html, &d);
		for (size_t i = 0; i < d.n; i++)
			for (size_t k = 0; k < d.v[i].nruns; k++) {
				const run* r = &d.v[i].runs[k];
				if (r->link) printf("%s\t%.*s\n", d.links[r->link - 1], (int) (r->end - r->start), d.v[i].text + r->start);
			}
		doc_free(&d);
		free(html);
	} else if (!strcmp(cmd, "tap-link") && argc >= 4) { /* what a tap on a link in the reader does */
		printf("%d\n", links_add(&st, argv[3]));
	} else if (!strcmp(cmd, "save") && argc >= 4) {
		api_ctx a;
		api_init(&a, &cfg, tmp);
		char id[64] = "";
		int  status = api_save_link(&a, argv[3], id, sizeof(id));
		printf("save status=%d id=%s\n", status, id);
		if (status < 200 || status >= 300) rc = 1;
	} else if (!strcmp(cmd, "define") && argc >= 4) { /* look a word up in data/dict */
		int n = 0;
		snprintf(p, sizeof(p), "%s/dict", st.dir);
		const char* dirs[2] = { p, cfg.dict_dir };
		char*       html    = dict_define(dirs, 2, argv[3], &n);
		printf("%d dictionaries\n%s\n", n, html ? html : "nothing");
		free(html);
	} else if (!strcmp(cmd, "find") && argc >= 4) { /* on the Kindle */
		search_query q;
		char         snip[200];
		for (size_t i = 0; search_parse(argv[3], &q) && i < st.count; i++)
			if (st.items[i].downloaded && search_item(&st, &st.items[i], &q, snip, sizeof(snip))) printf("%s\t%s\n", st.items[i].id, snip);
	} else if (!strcmp(cmd, "search") && argc >= 4) {
		api_ctx a;
		api_init(&a, &cfg, tmp);
		api_query q     = { .archived = -1, .limit = 50, .search = argv[3] };
		long      total = -1;
		jval*     arr   = api_list(&a, &q, &total);
		if (!arr) { printf("search failed: HTTP %d\n", a.last.status); rc = 1; }
		for (jval* b = arr ? arr->child : NULL; b; b = b->next) printf("%s\t%s\n", json_str(b, "id", ""), json_str(b, "title", ""));
		json_free(arr);
	} else if (!strcmp(cmd, "oauth")) {
		api_ctx a;
		api_init(&a, &cfg, tmp);
		oauth_flow f;
		char       err[300] = "", tok[512] = "";
		if (oauth_start(&a, cfg.server, &f, err, sizeof(err))) { printf("oauth start failed: %s\n", err); return 1; }
		printf("code %s at %s\n", f.user_code, f.verify_uri_complete);
		fflush(stdout);
		for (int i = 0; i < 30; i++) {
			int r = oauth_poll(&a, cfg.server, &f, tok, sizeof(tok), err, sizeof(err));
			if (r == 1) {
				snprintf(cfg.token, sizeof(cfg.token), "%s", tok);
				settings_save(&cfg);
				printf("token saved\n");
				break;
			}
			if (r < 0) { printf("oauth failed: %s\n", err); rc = 1; break; }
			sleep((unsigned) f.interval);
		}
	} else {
		fprintf(stderr, "unknown command or id\n");
		rc = 2;
	}
	if (!is_hl) store_save(&st);
	store_close(&st);
	store_unlock(lock);
	return rc < 0 ? 1 : rc;
}
