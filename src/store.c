#include "store.h"

#include "json.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

void item_set_str(char** dst, const char* src)
{
	free(*dst);
	*dst = strdup(src ? src : "");
}

static void copy_id(char* dst, size_t n, const char* src)
{
	size_t j = 0;
	for (size_t i = 0; src[i] && j + 1 < n; i++) {
		char c = src[i];
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')
			dst[j++] = c;
	}
	dst[j] = '\0';
}

void store_article_path(const rk_store* s, const char* id, char* out, size_t n)
{
	snprintf(out, n, "%s/articles/%s.html", s->dir, id);
}
void store_image_dir(const rk_store* s, const char* id, char* out, size_t n)
{
	snprintf(out, n, "%s/img/%s", s->dir, id);
}
void store_hl_path(const rk_store* s, const char* id, char* out, size_t n)
{
	snprintf(out, n, "%s/hl/%s.json", s->dir, id);
}

rk_item* store_find(rk_store* s, const char* id)
{
	char clean[64];
	copy_id(clean, sizeof(clean), id);
	/* lists from Readeck come in much the same order as last time: start after the last one found */
	for (size_t k = 0, i = s->at; k < s->count; k++, i++) {
		if (i >= s->count) i = 0;
		if (strcmp(s->items[i].id, clean)) continue;
		s->at = i + 1;
		return &s->items[i];
	}
	return NULL;
}

rk_item* store_add(rk_store* s, const char* id)
{
	if (s->count == s->cap) {
		size_t   cap = s->cap ? s->cap * 2 : 64;
		rk_item* n   = realloc(s->items, cap * sizeof(*n));
		if (!n) return NULL;
		s->items = n;
		s->cap   = cap;
	}
	rk_item* it = &s->items[s->count++];
	memset(it, 0, sizeof(*it));
	copy_id(it->id, sizeof(it->id), id);
	item_set_str(&it->title, "");
	item_set_str(&it->site, "");
	item_set_str(&it->url, "");
	item_set_str(&it->authors, "");
	item_set_str(&it->note, "");
	item_set_str(&it->picture, "");
	item_set_str(&it->about, "");
	item_set_str(&it->note_base, "");
	return it;
}

static void item_free(rk_item* it)
{
	free(it->title);
	free(it->site);
	free(it->url);
	free(it->authors);
	free(it->note);
	free(it->note_base);
	free(it->picture);
	free(it->about);
	free(it->add_labels);
	free(it->del_labels);
	for (int i = 0; i < it->nlabels; i++) free(it->labels[i]);
}

static void rm_tree(const char* path)
{
	DIR* d = opendir(path);
	if (!d) { unlink(path); return; }
	struct dirent* e;
	while ((e = readdir(d))) {
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
		char p[1400];
		snprintf(p, sizeof(p), "%s/%s", path, e->d_name);
		rm_tree(p);
	}
	closedir(d);
	rmdir(path);
}

void store_delete_files(rk_store* s, rk_item* it)
{
	char p[1200];
	store_article_path(s, it->id, p, sizeof(p));
	unlink(p);
	store_delete_images(s, it);
	it->downloaded = false;
	it->bytes      = 0;
}

void store_delete_images(rk_store* s, rk_item* it)
{
	char p[1200];
	store_image_dir(s, it->id, p, sizeof(p));
	rm_tree(p);
	it->images_done = false; /* so they come back once downloads are on again */
	it->image_tries = 0;
}

void store_set_open(rk_store* s, const char* id)
{
	char p[1200];
	snprintf(p, sizeof(p), "%s/.open", s->dir);
	if (id) { /* only matters while we run: no waiting for the flash, as write_file_atomic does */
		char tmp[1300];
		snprintf(tmp, sizeof(tmp), "%s.tmp", p);
		FILE* f  = fopen(tmp, "w");
		bool  ok = f && fputs(id, f) >= 0;
		if (f && fclose(f)) ok = false;
		if (!ok || rename(tmp, p)) unlink(tmp);
		return;
	}
	char* was = read_file(p, NULL);
	unlink(p);
	/* deleted in Readeck while it was on screen: its files were left for the reader, and go now */
	if (was && *was && !strchr(was, '/') && !store_find(s, was)) {
		rk_item gone;
		memset(&gone, 0, sizeof(gone));
		snprintf(gone.id, sizeof(gone.id), "%s", was);
		store_delete_files(s, &gone);
	}
	free(was);
}

bool store_is_open(const rk_store* s, const char* id)
{
	char p[1200];
	snprintf(p, sizeof(p), "%s/.open", s->dir);
	char* open = read_file(p, NULL);
	bool  is   = open && !strcmp(open, id);
	free(open);
	return is;
}

void store_remove(rk_store* s, const char* id)
{
	for (size_t i = 0; i < s->count; i++) {
		if (strcmp(s->items[i].id, id)) continue;
		if (!store_is_open(s, id)) store_delete_files(s, &s->items[i]);
		char p[1200];
		store_hl_path(s, s->items[i].id, p, sizeof(p));
		unlink(p);
		item_free(&s->items[i]);
		memmove(&s->items[i], &s->items[i + 1], (s->count - i - 1) * sizeof(rk_item));
		s->count--;
		return;
	}
}

bool store_remove_sent(rk_store* s, const char* id)
{
	/* locked, so a highlight the reader is saving right now is either seen or written afterwards */
	int  lock    = hl_lock(s);
	bool pending = hl_any_pending(s, id) || store_is_open(s, id);
	if (!pending) store_remove(s, id);
	hl_unlock(lock);
	return !pending;
}

void store_reset(rk_store* s)
{
	while (s->count) {
		char id[64];
		snprintf(id, sizeof(id), "%s", s->items[s->count - 1].id);
		store_remove(s, id);
	}
	char p[1200];
	snprintf(p, sizeof(p), "%s/links", s->dir);
	unlink(p);
	free(s->server_version);
	s->server_version = NULL;
	s->sync_since[0] = s->rule_key[0] = s->owner_server[0] = s->owner_account[0] = '\0';
	s->full_sync_at = s->last_sync_at = s->shuffle_seed = 0;
	s->shuffle_day = s->incremental = 0;
	s->server_oauth = s->server_notes = false;
}

/* Articles with highlights to send; with others_only, those with nothing else to send */
static int hl_pending(const rk_store* s, bool others_only)
{
	char(*ids)[64];
	size_t n = store_hl_ids(s, &ids);
	int    k = 0;
	for (size_t i = 0; i < n; i++) {
		const rk_item* it = store_find((rk_store*) s, ids[i]);
		k += it && !(others_only && item_pending(it)) && hl_any_pending(s, ids[i]);
	}
	free(ids);
	return k;
}

int store_unsent(const rk_store* s)
{
	int n = links_count(s);
	for (size_t i = 0; i < s->count; i++) n += item_pending(&s->items[i]);
	return n + hl_pending(s, true);
}

/* Few articles have a highlights file: look at those there are, not for one per article */
size_t store_hl_ids(const rk_store* s, char (**out)[64])
{
	char p[1200];
	*out = NULL;
	snprintf(p, sizeof(p), "%s/hl", s->dir);
	DIR* d = opendir(p);
	if (!d) return 0;
	size_t         n = 0, cap = 0;
	struct dirent* e;
	while ((e = readdir(d))) {
		size_t l = strlen(e->d_name);
		if (l < 6 || l - 5 >= sizeof(**out) || strcmp(e->d_name + l - 5, ".json")) continue;
		if (n == cap) {
			cap  = cap ? cap * 2 : 32;
			*out = realloc(*out, cap * sizeof(**out));
			if (!*out) abort();
		}
		snprintf((*out)[n++], sizeof(**out), "%.*s", (int) (l - 5), e->d_name);
	}
	closedir(d);
	return n;
}

int store_hl_pending(const rk_store* s) { return hl_pending(s, false); }

static size_t du(const char* path)
{
	struct stat st;
	if (stat(path, &st)) return 0;
	if (!S_ISDIR(st.st_mode)) return (size_t) st.st_size;
	size_t total = 0;
	DIR*   d     = opendir(path);
	if (!d) return 0;
	struct dirent* e;
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.') continue;
		char p[1400];
		snprintf(p, sizeof(p), "%s/%s", path, e->d_name);
		total += du(p);
	}
	closedir(d);
	return total;
}

size_t store_measure(rk_store* s, rk_item* it)
{
	char p[1200];
	store_article_path(s, it->id, p, sizeof(p));
	size_t n = du(p);
	store_image_dir(s, it->id, p, sizeof(p));
	n += du(p);
	it->bytes = n;
	return n;
}

bool item_has_label(const rk_item* it, const char* label)
{
	for (int i = 0; i < it->nlabels; i++)
		if (!strcmp(it->labels[i], label)) return true;
	return false;
}

void item_set_labels(rk_item* it, const char* const* labels, int n)
{
	for (int i = 0; i < it->nlabels; i++) free(it->labels[i]);
	it->nlabels = 0;
	for (int i = 0; i < n && i < RK_MAX_LABELS; i++) it->labels[it->nlabels++] = strdup(labels[i]);
}

bool item_pending(const rk_item* it)
{
	return it->dirty || it->want_archive || it->want_mark || it->want_note || (it->add_labels && *it->add_labels) ||
	       (it->del_labels && *it->del_labels);
}

bool item_is_favourite(const rk_item* it) { return it->want_mark ? it->mark_value : it->server_marked; }

int store_lock(const char* dir, int wait_s)
{
	mkdir(dir, 0755);
	char p[1200];
	snprintf(p, sizeof(p), "%s/.lock", dir);
	int fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	if (fd < 0) return -2; /* can't lock (read-only?): carry on unlocked rather than refuse to run */
	for (int waited = 0;; waited++) {
		if (!flock(fd, LOCK_EX | LOCK_NB)) return fd;
		if (errno != EWOULDBLOCK && errno != EINTR) return fd; /* no flock on this filesystem */
		if (wait_s >= 0 && waited >= wait_s) break;
		sleep(1);
	}
	close(fd);
	return -1;
}

void store_unlock(int lock)
{
	if (lock >= 0) close(lock); /* closing the last descriptor releases the flock */
}

static bool is_part(const char* name)
{
	size_t n = strlen(name);
	return n > 5 && !strcmp(name + n - 5, ".part");
}

static void sweep_dir(const char* dir, bool recurse)
{
	DIR* d = opendir(dir);
	if (!d) return;
	struct dirent* e;
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.') continue;
		char p[1400];
		snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
		if (is_part(e->d_name) || !strcmp(e->d_name, "batch")) unlink(p);
		else if (recurse) {
			struct stat sb;
			if (!stat(p, &sb) && S_ISDIR(sb.st_mode)) sweep_dir(p, false);
		}
	}
	closedir(d);
}

void store_sweep_partial(rk_store* s)
{
	char p[1200];
	snprintf(p, sizeof(p), "%s/articles", s->dir);
	sweep_dir(p, false);
	snprintf(p, sizeof(p), "%s/img", s->dir);
	sweep_dir(p, true);
	/* up to v0.7.0 every article got a highlights file, mostly "[]" */
	char(*ids)[64];
	int    lock = hl_lock(s);
	size_t n    = store_hl_ids(s, &ids);
	for (size_t i = 0; i < n; i++) {
		struct stat sb;
		store_hl_path(s, ids[i], p, sizeof(p));
		if (!stat(p, &sb) && sb.st_size <= 4) unlink(p);
	}
	free(ids);
	hl_unlock(lock);
}

int store_open(rk_store* s, const char* dir)
{
	int rc = store_open_file(s, dir, "library.json");
	return rc == -2 ? 0 : rc;
}

static bool read_file_exists(const char* p) { return access(p, F_OK) == 0; }

int store_open_file(rk_store* s, const char* dir, const char* file)
{
	memset(s, 0, sizeof(*s));
	snprintf(s->dir, sizeof(s->dir), "%s", dir);
	mkdir(dir, 0755);
	char p[1200];
	const char* subs[] = { "articles", "img", "hl" };
	for (int i = 0; i < 3; i++) {
		snprintf(p, sizeof(p), "%s/%s", dir, subs[i]);
		mkdir(p, 0755);
	}
	snprintf(p, sizeof(p), "%s/%s", dir, file);
	char* txt = read_file(p, NULL);
	jval* root = txt ? json_parse(txt) : NULL;
	if (txt && !root) {
		/* unreadable (e.g. cut short by a hard restart): set it aside rather than let the next save
		 * overwrite it, and fall back to the copy the previous save kept */
		char bad[1300];
		snprintf(bad, sizeof(bad), "%s.bad", p);
		rename(p, bad);
		fprintf(stderr, "readeck: %s unreadable, kept as %s; trying the backup\n", file, bad);
	}
	if (!root) {
		char bak[1300];
		snprintf(bak, sizeof(bak), "%s.bak", p);
		free(txt);
		txt  = read_file(bak, NULL);
		root = txt ? json_parse(txt) : NULL;
		if (root) fprintf(stderr, "readeck: loaded %s.bak\n", file);
		else if (!txt && !read_file_exists(p)) { free(txt); return -2; }
	}
	free(txt);
	if (!root) return -1;
	const char* sv = json_str(root, "server_version", NULL);
	if (sv) s->server_version = strdup(sv);
	s->server_oauth = json_bool(root, "server_oauth", false);
	s->server_notes = json_bool(root, "server_notes", false);
	s->shuffle_seed = (long) json_num(root, "shuffle_seed", 0);
	s->shuffle_day  = (int) json_num(root, "shuffle_day", 0);
	snprintf(s->sync_since, sizeof(s->sync_since), "%s", json_str(root, "sync_since", ""));
	snprintf(s->rule_key, sizeof(s->rule_key), "%s", json_str(root, "rule_key", ""));
	snprintf(s->owner_server, sizeof(s->owner_server), "%s", json_str(root, "owner_server", ""));
	snprintf(s->owner_account, sizeof(s->owner_account), "%s", json_str(root, "owner_account", ""));
	s->full_sync_at = (long) json_num(root, "full_sync_at", 0);
	s->last_sync_at = (long) json_num(root, "last_sync_at", 0);
	s->incremental  = (int) json_num(root, "incremental", 0);
	jval* items     = json_get(root, "items");
	for (jval* j = items ? items->child : NULL; j; j = j->next) {
		const char* id = json_str(j, "id", NULL);
		if (!id) continue;
		rk_item* it = store_add(s, id);
		if (!it) break;
		item_set_str(&it->title, json_str(j, "title", ""));
		item_set_str(&it->site, json_str(j, "site", ""));
		item_set_str(&it->url, json_str(j, "url", ""));
		item_set_str(&it->authors, json_str(j, "authors", ""));
		snprintf(it->published, sizeof(it->published), "%s", json_str(j, "published", ""));
		snprintf(it->updated, sizeof(it->updated), "%s", json_str(j, "updated", ""));
		snprintf(it->created, sizeof(it->created), "%s", json_str(j, "created", ""));
		it->word_count       = (int) json_num(j, "word_count", 0);
		it->server_progress  = (int) json_num(j, "server_progress", 0);
		it->server_marked    = json_bool(j, "server_marked", false);
		it->has_article      = json_bool(j, "has_article", true);
		it->progress         = (int) json_num(j, "progress", 0);
		it->pos              = json_num(j, "pos", 0);
		it->dirty            = json_bool(j, "dirty", false);
		it->want_archive     = json_bool(j, "want_archive", false);
		it->archive_sent     = json_bool(j, "archive_sent", false);
		it->want_mark        = json_bool(j, "want_mark", false);
		it->mark_value       = json_bool(j, "mark_value", false);
		it->want_note        = json_bool(j, "want_note", false);
		item_set_str(&it->note, json_str(j, "note", ""));
		item_set_str(&it->picture, json_str(j, "picture", ""));
		item_set_str(&it->about, json_str(j, "about", ""));
		item_set_str(&it->note_base, json_str(j, "note_base", ""));
		it->changed_at       = (time_t) json_num(j, "changed_at", 0);
		it->downloaded       = json_bool(j, "downloaded", false);
		it->downloaded_words = (int) json_num(j, "downloaded_words", it->word_count);
		it->dl_failed        = json_bool(j, "dl_failed", false);
		it->images_done      = json_bool(j, "images_done", false); /* older libraries: check once */
		it->image_tries      = (int) json_num(j, "image_tries", 0);
		it->hl_stale         = json_bool(j, "hl_stale", false);
		it->pinned           = json_bool(j, "pinned", false);
		it->excluded         = json_bool(j, "excluded", false);
		it->in_rule          = json_bool(j, "in_rule", true);
		it->in_collection    = json_bool(j, "in_collection", false);
		it->bytes            = (size_t) json_num(j, "bytes", 0);
		const char* al       = json_str(j, "add_labels", NULL);
		const char* dl       = json_str(j, "del_labels", NULL);
		if (al && *al) it->add_labels = strdup(al);
		if (dl && *dl) it->del_labels = strdup(dl);
		jval* labs = json_get(j, "labels");
		for (jval* l = labs ? labs->child : NULL; l && it->nlabels < RK_MAX_LABELS; l = l->next)
			if (l->type == J_STR) it->labels[it->nlabels++] = strdup(l->str);
	}
	json_free(root);
	return 0;
}

#define JB(b) ((b) ? "true" : "false")

static pid_t saver = -1; /* store_save_behind's child */

/* Nothing else may write the library until this is done. In a child (a sync) the saver isn't ours to
 * wait for, and it's writing another file. */
static void saver_wait(void)
{
	while (saver > 0 && waitpid(saver, NULL, 0) < 0 && errno == EINTR) {}
	saver = -1;
}

/* Waiting for the flash can take from a tenth of a second to seconds while a sync is writing too.
 * A child gets a snapshot of the library and does the waiting. */
bool store_save_behind(rk_store* s)
{
	if (saver > 0 && !waitpid(saver, NULL, WNOHANG)) return false;
	saver = fork();
	if (saver < 0) return !store_save(s);
	if (!saver) _exit(store_save(s) ? 1 : 0);
	s->saved_len = 0; /* what's in the file is the child's doing now */
	return true;
}

int store_save(rk_store* s)
{
	saver_wait();
	sbuf b;
	sb_init(&b);
	sb_puts(&b, "{\"version\":2,\"server_version\":");
	sb_json_str(&b, s->server_version ? s->server_version : "");
	sb_printf(&b, ",\"server_oauth\":%s,\"server_notes\":%s,\"shuffle_seed\":%ld,\"shuffle_day\":%d", JB(s->server_oauth), JB(s->server_notes), s->shuffle_seed,
	          s->shuffle_day);
	sb_puts(&b, ",\"sync_since\":");
	sb_json_str(&b, s->sync_since);
	sb_puts(&b, ",\"rule_key\":");
	sb_json_str(&b, s->rule_key);
	sb_puts(&b, ",\"owner_server\":");
	sb_json_str(&b, s->owner_server);
	sb_puts(&b, ",\"owner_account\":");
	sb_json_str(&b, s->owner_account);
	sb_printf(&b, ",\"full_sync_at\":%ld,\"last_sync_at\":%ld,\"incremental\":%d,\"items\":[\n", s->full_sync_at,
	          s->last_sync_at, s->incremental);
	for (size_t i = 0; i < s->count; i++) {
		rk_item* it = &s->items[i];
		sb_puts(&b, i ? ",\n{" : "{");
		sb_puts(&b, "\"id\":"); sb_json_str(&b, it->id);
		sb_puts(&b, ",\"title\":"); sb_json_str(&b, it->title);
		sb_puts(&b, ",\"site\":"); sb_json_str(&b, it->site);
		sb_puts(&b, ",\"url\":"); sb_json_str(&b, it->url);
		sb_puts(&b, ",\"authors\":"); sb_json_str(&b, it->authors);
		sb_puts(&b, ",\"published\":"); sb_json_str(&b, it->published);
		sb_puts(&b, ",\"updated\":"); sb_json_str(&b, it->updated);
		sb_puts(&b, ",\"created\":"); sb_json_str(&b, it->created);
		sb_printf(&b, ",\"word_count\":%d,\"server_progress\":%d,\"server_marked\":%s,\"has_article\":%s",
		          it->word_count, it->server_progress, JB(it->server_marked), JB(it->has_article));
		sb_puts(&b, ",\"labels\":[");
		for (int l = 0; l < it->nlabels; l++) {
			if (l) sb_putc(&b, ',');
			sb_json_str(&b, it->labels[l]);
		}
		sb_putc(&b, ']');
		sb_printf(&b, ",\"progress\":%d,\"pos\":%.9f,\"dirty\":%s,\"want_archive\":%s,\"want_mark\":%s,\"mark_value\":%s",
		          it->progress, it->pos, JB(it->dirty), JB(it->want_archive), JB(it->want_mark), JB(it->mark_value));
		sb_printf(&b, ",\"changed_at\":%ld,\"downloaded\":%s,\"downloaded_words\":%d,\"pinned\":%s,\"excluded\":%s,\"in_rule\":%s,\"bytes\":%zu",
		          (long) it->changed_at, JB(it->downloaded), it->downloaded_words, JB(it->pinned), JB(it->excluded),
		          JB(it->in_rule), it->bytes);
		sb_printf(&b, ",\"in_collection\":%s,\"archive_sent\":%s,\"dl_failed\":%s,\"images_done\":%s,\"image_tries\":%d,\"hl_stale\":%s",
		          JB(it->in_collection), JB(it->archive_sent), JB(it->dl_failed), JB(it->images_done), it->image_tries,
		          JB(it->hl_stale));
		if (it->picture[0]) {
			sb_puts(&b, ",\"picture\":"); sb_json_str(&b, it->picture);
			sb_puts(&b, ",\"about\":"); sb_json_str(&b, it->about);
		}
		if (it->note[0]) { sb_puts(&b, ",\"note\":"); sb_json_str(&b, it->note); }
		if (it->want_note) { sb_puts(&b, ",\"want_note\":true,\"note_base\":"); sb_json_str(&b, it->note_base); }
		sb_puts(&b, ",\"add_labels\":"); sb_json_str(&b, it->add_labels ? it->add_labels : "");
		sb_puts(&b, ",\"del_labels\":"); sb_json_str(&b, it->del_labels ? it->del_labels : "");
		sb_putc(&b, '}');
	}
	sb_puts(&b, "\n]}\n");
	char p[1200];
	snprintf(p, sizeof(p), "%s/%s", s->dir, s->file[0] ? s->file : "library.json");
	/* A sync saves at every step, and most change nothing: the flash can be left alone then */
	uint64_t sum = 1469598103934665603ULL;
	for (size_t i = 0; i < b.len; i += 8) {
		uint64_t v = 0;
		memcpy(&v, b.s + i, b.len - i < 8 ? b.len - i : 8);
		sum = (sum ^ v) * 1099511628211ULL;
		sum ^= sum >> 32;
	}
	if (b.len == s->saved_len && sum == s->saved_sum && !strcmp(s->file, s->saved_file) && !access(p, F_OK)) {
		sb_free(&b);
		return 0;
	}
	/* keep the previous good copy: if a hard restart leaves the new file short, store_open falls
	 * back to it */
	char bak[1300];
	snprintf(bak, sizeof(bak), "%s.bak", p);
	bool moved = !access(p, F_OK) && !rename(p, bak);
	int  rc    = write_file_atomic(p, b.s, b.len);
	if (rc) {
		fprintf(stderr, "readeck: couldn't save %s: %s\n", p, strerror(errno));
		if (moved) rename(bak, p); /* the disk is full, say: the old one stays */
	}
	int dfd = open(s->dir, O_RDONLY);
	if (dfd >= 0) { fsync(dfd); close(dfd); } /* make the renames stick too */
	s->saved_len = rc ? 0 : b.len;
	s->saved_sum = sum;
	snprintf(s->saved_file, sizeof(s->saved_file), "%s", s->file);
	sb_free(&b);
	return rc;
}

void store_close(rk_store* s)
{
	for (size_t i = 0; i < s->count; i++) item_free(&s->items[i]);
	free(s->items);
	free(s->server_version);
	memset(s, 0, sizeof(*s));
}

void store_set_progress(rk_store* s, rk_item* it, double pos, int progress)
{
	(void) s;
	if (pos < 0) pos = 0;
	if (pos > 1) pos = 1;
	it->pos = pos;
	if (progress == it->progress) return;
	it->progress   = progress;
	it->dirty      = true;
	it->changed_at = time(NULL);
}

void store_mark_archive(rk_store* s, rk_item* it)
{
	(void) s;
	it->want_archive = true;
	it->archive_sent = false;
	it->changed_at   = time(NULL);
}

void store_set_note(rk_store* s, rk_item* it, const char* note)
{
	(void) s;
	if (!it->want_note) item_set_str(&it->note_base, it->note);
	while (*note == ' ' || *note == '\n') note++;
	char*  t = strdup(note);
	size_t n = strlen(t);
	while (n && (t[n - 1] == ' ' || t[n - 1] == '\n')) t[--n] = '\0';
	free(it->note);
	it->note      = t;
	it->want_note = strcmp(it->note, it->note_base) != 0;
}

void store_set_favourite(rk_store* s, rk_item* it, bool fav)
{
	(void) s;
	it->want_mark  = fav != it->server_marked;
	it->mark_value = fav;
}

/* comma-list helpers */
static bool list_has(const char* list, const char* v)
{
	if (!list) return false;
	size_t n = strlen(v);
	for (const char* p = list; *p;) {
		const char* e = strchr(p, ',');
		size_t      l = e ? (size_t) (e - p) : strlen(p);
		if (l == n && !strncmp(p, v, n)) return true;
		if (!e) break;
		p = e + 1;
	}
	return false;
}

static void list_del(char** list, const char* v)
{
	if (!*list) return;
	sbuf   b;
	sb_init(&b);
	size_t n = strlen(v);
	for (const char* p = *list; *p;) {
		const char* e = strchr(p, ',');
		size_t      l = e ? (size_t) (e - p) : strlen(p);
		if (!(l == n && !strncmp(p, v, n)) && l) {
			if (b.len) sb_putc(&b, ',');
			sb_putn(&b, p, l);
		}
		if (!e) break;
		p = e + 1;
	}
	free(*list);
	*list = b.s ? b.s : strdup("");
}

static void list_add(char** list, const char* v)
{
	if (list_has(*list, v)) return;
	sbuf b;
	sb_init(&b);
	if (*list && **list) { sb_puts(&b, *list); sb_putc(&b, ','); }
	sb_puts(&b, v);
	free(*list);
	*list = b.s;
}

void store_change_label(rk_store* s, rk_item* it, const char* label, bool add)
{
	(void) s;
	if (!label || !*label || strchr(label, ',')) return;
	if (add) {
		list_del(&it->del_labels, label);
		if (!item_has_label(it, label)) {
			list_add(&it->add_labels, label);
			if (it->nlabels < RK_MAX_LABELS) it->labels[it->nlabels++] = strdup(label);
		}
	} else {
		list_del(&it->add_labels, label);
		for (int i = 0; i < it->nlabels; i++) {
			if (strcmp(it->labels[i], label)) continue;
			free(it->labels[i]);
			memmove(&it->labels[i], &it->labels[i + 1], (size_t) (it->nlabels - i - 1) * sizeof(char*));
			it->nlabels--;
			list_add(&it->del_labels, label);
			break;
		}
	}
}

/* ---- highlights ---- */

rk_highlight* hl_add(rk_highlights* h)
{
	if (h->n == h->cap) {
		h->cap = h->cap ? h->cap * 2 : 8;
		rk_highlight* n = realloc(h->v, h->cap * sizeof(*n));
		if (!n) abort();
		h->v = n;
	}
	rk_highlight* x = &h->v[h->n++];
	memset(x, 0, sizeof(*x));
	snprintf(x->color, sizeof(x->color), "yellow");
	x->created = time(NULL);
	return x;
}

rk_highlight* hl_find(rk_highlights* h, const char* key)
{
	for (size_t i = 0; i < h->n; i++)
		if (!strcmp(h->v[i].key, key)) return &h->v[i];
	return NULL;
}

rk_highlight* hl_new(rk_highlights* h)
{
	rk_highlight* x = hl_add(h);
	unsigned      r[2] = { 0, 0 };
	static unsigned seq;
	int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (fd < 0 || read(fd, r, sizeof(r)) != (ssize_t) sizeof(r)) { r[0] = (unsigned) getpid(); r[1] = ++seq; }
	if (fd >= 0) close(fd);
	snprintf(x->key, sizeof(x->key), "k%lx-%08x%08x", (long) x->created, r[0], r[1]);
	return x;
}

/* Files written before highlights had keys: derive one that comes out the same on every load */
static void hl_old_key(rk_highlight* h)
{
	if (h->id[0]) { snprintf(h->key, sizeof(h->key), "%s", h->id); return; }
	char s[700];
	snprintf(s, sizeof(s), "%s|%d|%s|%d|%ld", h->start_sel, h->start_off, h->end_sel, h->end_off, (long) h->created);
	unsigned long long x = 1469598103934665603ULL;
	for (const char* p = s; *p; p++) x = (x ^ (unsigned char) *p) * 1099511628211ULL;
	snprintf(h->key, sizeof(h->key), "o%016llx", x);
}

int hl_lock(const rk_store* s)
{
	char p[1200];
	snprintf(p, sizeof(p), "%s/hl/.lock", s->dir);
	int fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	if (fd < 0) return -1; /* can't lock: carry on, as store_lock does */
	while (flock(fd, LOCK_EX) && errno == EINTR) {}
	return fd;
}

void hl_unlock(int lock)
{
	if (lock >= 0) close(lock);
}

static void hl_dup(rk_highlight* d, const rk_highlight* s)
{
	*d      = *s;
	d->text = strdup(s->text ? s->text : "");
	d->note = s->note ? strdup(s->note) : NULL;
}

int hl_put(const rk_store* s, const char* id, const rk_highlight* h, rk_highlights* now)
{
	rk_highlights hs;
	int           lock = hl_lock(s);
	hl_load(s, id, &hs);
	rk_highlight* d = hl_find(&hs, h->key);
	if (d) {
		snprintf(d->color, sizeof(d->color), "%s", h->color);
		char* note = h->note ? strdup(h->note) : NULL;
		free(d->note);
		d->note    = note;
		d->dirty   = true;
		d->deleted = h->deleted;
	} else if (!h->deleted) {
		d = hl_add(&hs);
		hl_dup(d, h);
		d->dirty = true;
	}
	int rc = hl_save(s, id, &hs);
	hl_unlock(lock);
	if (now) *now = hs;
	else hl_free(&hs);
	return rc;
}

int hl_settle(const rk_store* s, const char* id, const rk_highlight* sent)
{
	rk_highlights hs;
	int           lock = hl_lock(s), rc = 0;
	hl_load(s, id, &hs);
	rk_highlight* d = hl_find(&hs, sent->key);
	if (d) {
		if (sent->deleted) {
			free(d->text);
			free(d->note);
			memmove(d, d + 1, (hs.n - (size_t) (d - hs.v) - 1) * sizeof(*d));
			hs.n--;
		} else {
			snprintf(d->id, sizeof(d->id), "%s", sent->id);
			/* changed again while it was on its way: that change still has to go */
			if (!strcmp(d->color, sent->color) && !strcmp(d->note ? d->note : "", sent->note ? sent->note : "")) d->dirty = false;
		}
		rc = hl_save(s, id, &hs);
	}
	hl_unlock(lock);
	hl_free(&hs);
	return rc;
}

void hl_free(rk_highlights* h)
{
	for (size_t i = 0; i < h->n; i++) {
		free(h->v[i].text);
		free(h->v[i].note);
	}
	free(h->v);
	memset(h, 0, sizeof(*h));
}

int hl_load(const rk_store* s, const char* id, rk_highlights* out)
{
	memset(out, 0, sizeof(*out));
	char p[1200];
	store_hl_path(s, id, p, sizeof(p));
	char* txt = read_file(p, NULL);
	if (!txt) return 0;
	jval* root = json_parse(txt);
	free(txt);
	for (jval* j = root ? root->child : NULL; j; j = j->next) {
		rk_highlight* h = hl_add(out);
		snprintf(h->id, sizeof(h->id), "%s", json_str(j, "id", ""));
		snprintf(h->start_sel, sizeof(h->start_sel), "%s", json_str(j, "start_selector", ""));
		snprintf(h->end_sel, sizeof(h->end_sel), "%s", json_str(j, "end_selector", ""));
		h->start_off = (int) json_num(j, "start_offset", 0);
		h->end_off   = (int) json_num(j, "end_offset", 0);
		snprintf(h->color, sizeof(h->color), "%s", json_str(j, "color", "yellow"));
		h->text    = strdup(json_str(j, "text", ""));
		const char* note = json_str(j, "note", "");
		h->note    = *note ? strdup(note) : NULL;
		h->dirty   = json_bool(j, "dirty", false);
		h->deleted = json_bool(j, "deleted", false);
		h->created = (time_t) json_num(j, "created", 0);
		snprintf(h->key, sizeof(h->key), "%s", json_str(j, "key", ""));
		if (!h->key[0]) hl_old_key(h);
	}
	json_free(root);
	return 0;
}

int hl_save(const rk_store* s, const char* id, const rk_highlights* h)
{
	char p[1200];
	store_hl_path(s, id, p, sizeof(p));
	if (!h->n) return unlink(p) && errno != ENOENT ? -1 : 0; /* no file is no highlights */
	sbuf b;
	sb_init(&b);
	sb_puts(&b, "[");
	for (size_t i = 0; i < h->n; i++) {
		const rk_highlight* x = &h->v[i];
		sb_puts(&b, i ? ",\n{" : "\n{");
		sb_puts(&b, "\"key\":"); sb_json_str(&b, x->key);
		sb_puts(&b, ",\"id\":"); sb_json_str(&b, x->id);
		sb_puts(&b, ",\"start_selector\":"); sb_json_str(&b, x->start_sel);
		sb_printf(&b, ",\"start_offset\":%d", x->start_off);
		sb_puts(&b, ",\"end_selector\":"); sb_json_str(&b, x->end_sel);
		sb_printf(&b, ",\"end_offset\":%d", x->end_off);
		sb_puts(&b, ",\"color\":"); sb_json_str(&b, x->color);
		sb_puts(&b, ",\"text\":"); sb_json_str(&b, x->text ? x->text : "");
		sb_puts(&b, ",\"note\":"); sb_json_str(&b, x->note ? x->note : "");
		sb_printf(&b, ",\"dirty\":%s,\"deleted\":%s,\"created\":%ld}", JB(x->dirty), JB(x->deleted), (long) x->created);
	}
	sb_puts(&b, "\n]\n");
	int rc = write_file_atomic(p, b.s, b.len);
	sb_free(&b);
	return rc;
}

bool hl_any_pending(const rk_store* s, const char* id)
{
	rk_highlights h;
	hl_load(s, id, &h);
	bool any = false;
	for (size_t i = 0; i < h.n; i++) any |= h.v[i].dirty || h.v[i].deleted;
	hl_free(&h);
	return any;
}

/* ---- links to save ---- */

static char* links_read(const rk_store* s, char* p, size_t n)
{
	snprintf(p, n, "%s/links", s->dir);
	char* t = read_file(p, NULL);
	return t ? t : strdup("");
}

/* The line that says url, NULL if none does */
static char* links_line(char* t, const char* url)
{
	size_t n = strlen(url);
	for (char* l = t; *l;) {
		char* e = l + strcspn(l, "\n");
		if ((size_t) (e - l) == n && !strncmp(l, url, n)) return l;
		l = *e ? e + 1 : e;
	}
	return NULL;
}

int links_add(const rk_store* s, const char* url)
{
	char  p[1200];
	int   lock = hl_lock(s), rc = 0;
	char* t    = links_read(s, p, sizeof(p));
	if (!links_line(t, url)) {
		sbuf b;
		sb_init(&b);
		sb_puts(&b, t);
		sb_puts(&b, url);
		sb_putc(&b, '\n');
		rc = write_file_atomic(p, b.s, b.len) ? -1 : 1;
		sb_free(&b);
	}
	free(t);
	hl_unlock(lock);
	return rc;
}

int links_drop(const rk_store* s, const char* url)
{
	char  p[1200];
	int   lock = hl_lock(s), rc = 0;
	char* t    = links_read(s, p, sizeof(p));
	char* l    = links_line(t, url);
	if (l) {
		char* e = l + strlen(url);
		if (*e) e++;
		memmove(l, e, strlen(e) + 1);
		if (*t) rc = write_file_atomic(p, t, strlen(t));
		else unlink(p);
	}
	free(t);
	hl_unlock(lock);
	return rc;
}

int links_count(const rk_store* s)
{
	char  p[1200];
	int   n = 0;
	char* t = links_read(s, p, sizeof(p));
	for (char* c = t; *c; c++) n += *c == '\n';
	free(t);
	return n;
}

char* links_next(const rk_store* s, int skip)
{
	char  p[1200];
	char* t = links_read(s, p, sizeof(p));
	char* l = t;
	while (skip-- > 0 && *l) {
		l += strcspn(l, "\n");
		if (*l) l++;
	}
	l[strcspn(l, "\n")] = '\0';
	char* r = *l ? strdup(l) : NULL;
	free(t);
	return r;
}
