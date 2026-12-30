#ifndef RK_SYNC_H
#define RK_SYNC_H

#include "config.h"
#include "store.h"

typedef void (*sync_status_cb)(void* user, const char* msg, int done, int total);

typedef struct {
	int  pushed;     /* changes sent */
	int  added;      /* new on the Kindle */
	int  removed;    /* taken off the Kindle (rule, archived or deleted elsewhere) */
	int  downloaded; /* articles fetched */
	int  highlights; /* highlights sent or received */
	int  errors;
	int  not_downloaded;  /* articles the server wouldn't hand over; the sync still counts as done */
	char dl_error[80];    /* why the first of them failed, e.g. "HTTP 502" */
	int  images_missing;  /* articles with images that didn't come; they're tried again */
	bool switched;   /* the library was for another server or account, and was emptied first */
	int  pending;    /* changes still waiting after this sync */
	char error[300]; /* plain-language summary of the first problem */
	char detail[1024]; /* short log for the Details view */
} sync_result;

/* Returns 0 on success, -1 when the server couldn't be reached (nothing lost), -2 on other errors */
int sync_run(const rk_config* cfg, rk_store* st, const char* tmp_dir, sync_status_cb cb, void* user, sync_result* res);

/* Decides what stays on the Kindle (sets in_rule); returns how many items are kept. Pure, testable. */
int sync_apply_rule(const rk_config* cfg, rk_store* st, long now);
bool sync_keep(const rk_item* it);

/* Does the library belong to cfg's server and account? 0 yes, 1 no, -1 couldn't tell. A sync empties
 * another account's library and starts over, but refuses while it holds unsent changes: ask the
 * reader, then store_reset(). */
int sync_check_library(const rk_config* cfg, rk_store* st, const char* tmp_dir);

/* Push only queued changes (used before exit) */
int sync_push_only(const rk_config* cfg, rk_store* st, const char* tmp_dir, sync_result* res);

/* Fetch one article now (Browse "Get"), with images and highlights. refresh: images we have are
 * fetched again too. A failure leaves the copy that was there. */
int sync_fetch_one(const rk_config* cfg, rk_store* st, const char* tmp_dir, const char* id, bool refresh, char* err, size_t errn);

#endif
