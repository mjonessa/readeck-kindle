/* Local library: metadata in data/library.json, article HTML in data/articles/<id>.html,
 * images in data/img/<id>/, highlights in data/hl/<id>.json */
#ifndef RK_STORE_H
#define RK_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define RK_MAX_LABELS 16

typedef struct {
	char   id[64];
	char*  title;
	char*  site;
	char*  url;
	char*  authors;          /* "A, B" */
	char   published[12];    /* 2026-03-31, "" when Readeck doesn't know */
	char   updated[40];
	char   created[40];
	int    word_count;
	int    server_progress;
	bool   server_marked;
	bool   has_article;      /* there's something to read here, a picture included */
	char*  picture;          /* a bookmarked picture's address, "" for articles */
	char*  about;            /* what Readeck says about that picture */
	char*  labels[RK_MAX_LABELS];
	int    nlabels;

	/* local state */
	int    progress;     /* 0-100 */
	double pos;          /* fraction 0..1 */
	time_t changed_at;
	bool   downloaded;
	int    downloaded_words; /* word_count when downloaded, to spot re-extracted articles */
	bool   dl_failed;    /* the last download went wrong: others go first next time */
	bool   images_done;  /* every image is here, or given up on */
	int    image_tries;  /* syncs that tried and still have some missing */
	bool   hl_stale;     /* changed in Readeck, and its highlights haven't been fetched since */
	bool   pinned;       /* keep regardless of the sync rule */
	bool   excluded;     /* removed from the Kindle by hand: sync won't bring it back */
	bool   in_rule;      /* matched the sync rule at the last sync */
	bool   in_collection; /* member of the rule's Readeck collection at the last sync */
	size_t bytes;        /* on-disk size of text + images */

	/* queued for the server */
	bool   dirty;        /* progress */
	bool   want_archive;
	bool   archive_sent; /* archived in Readeck; only an unsent highlight still keeps it here */
	bool   want_mark;    /* favourite change pending */
	bool   mark_value;
	bool   want_note;
	char*  note;         /* on the whole article: Readeck's, or ours when want_note */
	char*  note_base;    /* want_note: what Readeck had when we changed it */
	char*  add_labels;   /* comma-separated, pending */
	char*  del_labels;
} rk_item;

typedef struct {
	char     dir[1024];
	rk_item* items;
	size_t   count, cap;
	size_t   at;            /* where store_find looks first */
	long     shuffle_seed;
	int      shuffle_day;   /* days since epoch of the last reshuffle */
	char*    server_version;
	char     sync_since[40]; /* ISO time for /api/bookmarks/sync?since=, "" = do a full pull */
	long     full_sync_at;   /* epoch of the last full pull */
	long     last_sync_at;   /* epoch of the last successful sync */
	int      incremental;    /* -1 unsupported by the server, 0 unknown, 1 works */
	char     rule_key[300];  /* rule the cached state was built for; a change forces a full pull */
	bool     server_notes;  /* it keeps a note for an article (Readeck 0.23+) */
	bool     server_oauth;  /* server advertises OAuth */
	char     owner_server[512];  /* the server and account this library belongs to, "" = not known yet */
	char     owner_account[128];
	char     file[32];      /* metadata file in dir; "" = library.json (a background sync uses its own) */
	size_t   saved_len;     /* what store_save last wrote, to tell when there's nothing new; 0: not known */
	uint64_t saved_sum;
	char     saved_file[32];
} rk_store;

/* One writer at a time for a library: the app holds this lock while it runs, and rk-cli while it
 * works (background sync, KUAL "Sync in background"), so they never save over each other.
 * wait_s: 0 = don't wait, <0 = forever. Returns a lock handle (>= 0), or -1 if someone else holds it. */
int      store_lock(const char* dir, int wait_s);
void     store_unlock(int lock);
int      store_open(rk_store* s, const char* dir);
int      store_open_file(rk_store* s, const char* dir, const char* file); /* -2: file missing */
int      store_save(rk_store* s);
bool     store_save_behind(rk_store* s); /* the same without waiting for the disk; false: one is still being written */
int      store_hl_pending(const rk_store* s); /* articles with highlights not sent yet */
size_t   store_hl_ids(const rk_store* s, char (**out)[64]); /* articles with a highlights file; free(*out) */
void     store_close(rk_store* s);
rk_item* store_find(rk_store* s, const char* id);
rk_item* store_add(rk_store* s, const char* id);
void     store_remove(rk_store* s, const char* id);      /* drops metadata + files */
bool     store_remove_sent(rk_store* s, const char* id); /* store_remove, unless it is on screen or a highlight is unsent (false) */
void     store_reset(rk_store* s);                      /* empty the library: it's for another server or account now */
int      store_unsent(const rk_store* s);               /* articles with changes or highlights not sent yet, and links */
void     store_delete_files(rk_store* s, rk_item* it);  /* files only */
void     store_delete_images(rk_store* s, rk_item* it);
/* The article on screen (NULL: none). A background sync leaves its files be until it's closed. */
void     store_set_open(rk_store* s, const char* id);
bool     store_is_open(const rk_store* s, const char* id);
void     store_sweep_partial(rk_store* s);              /* drop *.part downloads a killed sync left, and empty highlights files */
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
void store_set_note(rk_store* s, rk_item* it, const char* note);
void store_change_label(rk_store* s, rk_item* it, const char* label, bool add);
bool item_is_favourite(const rk_item* it);

/* Links tapped in an article, waiting to be saved to Readeck: data/links, one on each line. Like
 * highlights, changed on disk under the short lock, as the reader and a sync both do it. */
int   links_add(const rk_store* s, const char* url);  /* 1: added, 0: was there already, -1: couldn't write */
int   links_drop(const rk_store* s, const char* url); /* Readeck has it */
int   links_count(const rk_store* s);
char* links_next(const rk_store* s, int skip);        /* the skip-th one, NULL if there's none; free it */

/* Highlights (Readeck annotations) */
typedef struct {
	char  key[64];         /* this highlight's name on the Kindle: never changes, unlike its place in the list */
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

/* The reader and a background sync (another process) both change an article's highlights file, so
 * nobody writes back a list they loaded earlier. A change is applied to what's on disk, under a
 * short lock (never held during network calls). */
int  hl_put(const rk_store* s, const char* id, const rk_highlight* h, rk_highlights* now); /* a local add, edit or
                                       * delete; now (optional) gets the file's new contents */
int  hl_settle(const rk_store* s, const char* id, const rk_highlight* sent); /* the server took sent, as it was then */
int  hl_lock(const rk_store* s);
void hl_unlock(int lock);

int  hl_load(const rk_store* s, const char* id, rk_highlights* out);
int  hl_save(const rk_store* s, const char* id, const rk_highlights* h);
void hl_free(rk_highlights* h);
rk_highlight* hl_add(rk_highlights* h);
rk_highlight* hl_find(rk_highlights* h, const char* key);
rk_highlight* hl_new(rk_highlights* h); /* hl_add with a fresh key */
bool hl_any_pending(const rk_store* s, const char* id);

#endif
