/* HTTP via the curl binary that ships with Kindle firmware.
 * Shelling out keeps TLS (and CA handling) out of our binary entirely.
 * Secrets go to curl on stdin (-K -), never on the command line. */
#ifndef RK_HTTP_H
#define RK_HTTP_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

typedef struct {
	const char* curl_path; /* default "curl" */
	const char* ca_bundle; /* optional */
	const char* tmp_dir;   /* for request bodies */
	const char* token;     /* Bearer token */
	int         timeout_s;
	int         stall_s;   /* give up when nothing arrives for this long (0 = only timeout_s counts) */
	const char* accept;    /* Accept header, NULL for JSON or HTML */
} http_ctx;

typedef struct {
	int    status; /* HTTP status, 0 on transport failure */
	char*  body;   /* NUL-terminated (malloc), may be NULL */
	size_t body_len;
	long   total_count; /* Readeck "Total-Count" header, -1 if absent */
	int    curl_exit;   /* curl's exit code (6 = DNS, 7 = connect, 28 = timeout, 60 = cert) */
	time_t date;        /* the server's clock ("Date" header), 0 if absent */
	char   bookmark_id[64]; /* Readeck "Bookmark-Id" header (after saving a link), "" if absent */
} http_resp;

/* Same scheme, host and port? (compared parsed, not as a prefix). Decides who gets the token. */
bool http_same_origin(const char* server, const char* url);

/* After a transport failure: is the server itself out of reach (DNS, connect, TLS), as opposed to
 * this one request going wrong (dropped connection, timeout)? */
bool http_unreachable(const http_resp* r);

/* The token follows redirects only within the same origin (or its http -> https upgrade).
 * method: "GET", "PATCH", ...; body may be NULL. If out_path is set, the body is
 * written there instead of into resp->body (used for article downloads). */
int  http_request(const http_ctx* ctx, const char* method, const char* url, const char* json_body,
                  const char* out_path, http_resp* resp);
void http_resp_free(http_resp* r);

/* Plain-language reason for a transport failure */
const char* http_error_text(const http_resp* r);

#endif
