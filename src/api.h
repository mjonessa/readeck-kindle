/* Readeck REST API wrappers */
#ifndef RK_API_H
#define RK_API_H

#include "config.h"
#include "http.h"
#include "json.h"

#include <stdbool.h>

typedef struct {
	const rk_config* cfg;
	http_ctx         http;
	char             tmp[512];
	http_resp        last; /* status/curl_exit of the last call (body freed) */
} api_ctx;

void api_init(api_ctx* a, const rk_config* cfg, const char* tmp_dir);

typedef struct {
	int         archived; /* -1 any, 0 no, 1 yes */
	bool        marked;   /* favourites only */
	const char* label;    /* NULL/"" any */
	bool        oldest;   /* sort by created ascending */
	int         limit, offset;
	const char* search;   /* full-text search, NULL/"" none */
	const char* const* ids; /* only these bookmarks (repeated id=) */
	int         nids;
	const char* extra;    /* raw extra query string, e.g. a collection's filters ("&labels=x&is_marked=true") */
} api_query;

/* Returns a J_ARR of bookmarks (caller frees) or NULL; *total gets Total-Count (or -1) */
jval* api_list(api_ctx* a, const api_query* q, long* total);
jval* api_get(api_ctx* a, const char* id);

/* Incremental sync (Readeck 0.20+): [{id, time, type: "update"|"delete"}] since an ISO time.
 * Returns NULL with a->last.status set (404/405 = not supported by this server). */
jval* api_sync_since(api_ctx* a, const char* since);

/* Collections (saved searches) */
jval* api_collections(api_ctx* a);                  /* J_ARR of {id, name, ...filters} */
jval* api_collection(api_ctx* a, const char* id);
/* Turn a collection's filters into list query parameters ("&k=v..."); caller frees */
char* api_collection_query(const jval* collection);
int   api_patch(api_ctx* a, const char* id, const char* json_body); /* returns HTTP status, 0 offline */
int   api_article(api_ctx* a, const char* id, const char* out_path);
/* Several articles in one answer, with their images if wanted (POST /api/bookmarks/sync, Readeck
 * 0.20+): multipart/mixed, written to out_path. Returns the HTTP status (404/405: not supported). */
int   api_batch(api_ctx* a, const char* const* ids, int n, bool images, const char* out_path);
/* Save a link to Readeck (POST /api/bookmarks). Returns the HTTP status (202 when accepted;
 * Readeck then extracts it in the background); id gets the new bookmark's id when the server says. */
int   api_save_link(api_ctx* a, const char* url, char* id, size_t n);
/* An image: url is a path on the server or a full address. The token goes along only to our server. */
int   api_download(api_ctx* a, const char* url, const char* out_path);
jval* api_info(api_ctx* a);    /* /api/info, NULL if absent (older Readeck) */
int   api_profile(api_ctx* a); /* HTTP status of GET /api/profile (token check) */

/* Same request; account gets the user name ("" if the server won't say) */
int   api_account(api_ctx* a, char* account, size_t n);

/* Annotations */
jval* api_annotations(api_ctx* a, const char* id);
int   api_annotation_create(api_ctx* a, const char* id, const char* json_body, char* new_id, size_t n);
int   api_annotation_update(api_ctx* a, const char* id, const char* ann_id, const char* json_body);
int   api_annotation_delete(api_ctx* a, const char* id, const char* ann_id);

/* OAuth device flow (Readeck 0.21+) */
typedef struct {
	char client_id[128];
	char device_code[256];
	char user_code[32];
	char verify_uri[512];
	char verify_uri_complete[640];
	int  interval;
	long expires_at;
} oauth_flow;

int oauth_start(api_ctx* a, const char* server, oauth_flow* f, char* err, size_t errn);
/* 1 = got token (written to token), 0 = still pending, -1 = failed/expired (err set) */
int oauth_poll(api_ctx* a, const char* server, oauth_flow* f, char* token, size_t tn, char* err, size_t errn);

#endif
