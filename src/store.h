/* Local library: metadata in data/library.json, article HTML in data/articles/<id>.html,
 * images in data/img/<id>/, highlights in data/hl/<id>.json */
#ifndef RK_STORE_H
#define RK_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

#define RK_MAX_LABELS 16

typedef struct {
	char   id[64];
	char*  title;
	char*  site;
	char*  url;
	char   updated[40];
	char   created[40];
	int    word_count;
	int    server_progress;
	bool   server_marked;
	bool   has_article;
	char*  labels[RK_MAX_LABELS];
	int    nlabels;

	/* local state */
	int    progress;     /* 0-100 */
	double pos;          /* fraction 0..1 */
	time_t changed_at;
	bool   downloaded;
	int    downloaded_words; /* word_count when downloaded, to spot re-extracted articles */
	bool   pinned;       /* keep regardless of the sync rule */
	bool   excluded;     /* removed from the Kindle by hand: sync won't bring it back */
	bool   in_rule;      /* matched the sync rule at the last sync */
	bool   in_collection; /* member of the rule's Readeck collection at the last sync */
	size_t bytes;        /* on-disk size of text + images */

	/* queued for the server */
	bool   dirty;        /* progress */
	bool   want_archive;
	bool   want_mark;    /* favourite change pending */
	bool   mark_value;
	char*  add_labels;   /* comma-separated, pending */
	char*  del_labels;
} rk_item;

typedef struct {
	char     dir[1024];
	rk_item* items;
	size_t   count, cap;
	char*    last_sync;     /* human-readable */
	long     shuffle_seed;
	int      shuffle_day;   /* days since epoch of the last reshuffle */
	char*    server_version;
	char     sync_since[40]; /* ISO time for /api/bookmarks/sync?since=, "" = do a full pull */
	long     full_sync_at;   /* epoch of the last full pull */
	long     last_sync_at;   /* epoch of the last successful sync */
	int      incremental;    /* -1 unsupported by the server, 0 unknown, 1 works */
	char     rule_key[300];  /* rule the cached state was built for; a change forces a full pull */
	bool     server_oauth;  /* server advertises OAuth */
	char     file[32];      /* metadata file in dir; "" = library.json (a background sync uses its own) */
} rk_store;

/* One writer at a time for a library: the app holds this lock while it runs, and rk-cli while it
 * works (background sync, KUAL "Sync in background"), so they never save over each other.
 * wait_s: 0 = don't wait, <0 = forever. Returns a lock handle (>= 0), or -1 if someone else holds it. */
int      store_lock(const char* dir, int wait_s);
void     store_unlock(int lock);
int      store_open(rk_store* s, const char* dir);
int      store_open_file(rk_store* s, const char* dir, const char* file); /* -2: file missing */
int      store_save(rk_store* s);
void     store_close(rk_store* s);
rk_item* store_find(rk_store* s, const char* id);
rk_item* store_add(rk_store* s, const char* id);
void     store_remove(rk_store* s, const char* id);      /* drops metadata + files */
void     store_delete_files(rk_store* s, rk_item* it);  /* files only */
void     store_sweep_partial(rk_store* s);              /* drop *.part downloads a killed sync left */
void     store_article_path(const rk_store* s, const char* id, char* out, size_t n);
void     store_image_dir(const rk_store* s, const char* id, char* out, size_t n);
void     store_hl_path(const rk_store* s, const char* id, char* out, size_t n);
size_t   store_measure(rk_store* s, rk_item* it);       /* updates it->bytes */
void     item_set_str(char** dst, const char* src);
bool     item_has_label(const rk_item* it, const char* label);
void     item_set_labels(rk_item* it, const char* const* labels, int n);
bool     item_pending(const rk_item* it);

/* Local changes, queued for the next sync */
void store_set_progress(rk_store* s, rk_item* it, double pos, int progress);
void store_mark_archive(rk_store* s, rk_item* it);
void store_set_favourite(rk_store* s, rk_item* it, bool fav);
void store_change_label(rk_store* s, rk_item* it, const char* label, bool add);
bool item_is_favourite(const rk_item* it);

/* Highlights (Readeck annotations) */
typedef struct {
	char  id[64];          /* remote id, "" until pushed */
	char  start_sel[256];
	int   start_off;
	char  end_sel[256];
	int   end_off;
	char  color[16];       /* yellow red blue green */
	char* text;
	char* note;
	bool  dirty;           /* create/update pending */
	bool  deleted;         /* delete pending */
	time_t created;
} rk_highlight;

typedef struct {
	rk_highlight* v;
	size_t        n, cap;
} rk_highlights;

int  hl_load(const rk_store* s, const char* id, rk_highlights* out);
int  hl_save(const rk_store* s, const char* id, const rk_highlights* h);
void hl_free(rk_highlights* h);
rk_highlight* hl_add(rk_highlights* h);
bool hl_any_pending(const rk_store* s, const char* id);

#endif
