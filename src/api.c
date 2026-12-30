#include "api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void api_init(api_ctx* a, const rk_config* cfg, const char* tmp_dir)
{
	memset(a, 0, sizeof(*a));
	a->cfg = cfg;
	snprintf(a->tmp, sizeof(a->tmp), "%s", tmp_dir);
	a->http.curl_path = cfg->curl;
	a->http.ca_bundle = cfg->ca_bundle;
	a->http.tmp_dir   = a->tmp;
	a->http.token     = cfg->token;
	a->http.timeout_s = 60;
}

static void urlenc(sbuf* b, const char* s)
{
	for (; *s; s++) {
		unsigned char c = (unsigned char) *s;
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
		    c == '.' || c == '~')
			sb_putc(b, (char) c);
		else
			sb_printf(b, "%%%02X", c);
	}
}

static int call(api_ctx* a, const char* method, const char* path, const char* body, const char* out, char** resp_body,
                long* total)
{
	sbuf url; /* 50 ids or a long search: no fixed size */
	sb_init(&url);
	sb_puts(&url, a->cfg->server);
	sb_puts(&url, path);
	http_resp r;
	int       rc = http_request(&a->http, method, url.s, body, out, &r);
	sb_free(&url);
	a->last      = r;
	a->last.body = NULL;
	if (total) *total = r.total_count;
	if (resp_body) *resp_body = r.body, r.body = NULL;
	http_resp_free(&r);
	if (rc) return 0;
	return r.status;
}

static jval* call_json(api_ctx* a, const char* method, const char* path, const char* body, int want, long* total)
{
	char* txt = NULL;
	int   st  = call(a, method, path, body, NULL, &txt, total);
	jval* v   = (st == want) ? json_parse(txt) : NULL;
	free(txt);
	return v;
}

jval* api_list(api_ctx* a, const api_query* q, long* total)
{
	sbuf p;
	sb_init(&p);
	sb_printf(&p, "/api/bookmarks?limit=%d&offset=%d&sort=%s", q->limit > 0 ? q->limit : 50, q->offset,
	          q->oldest ? "created" : "-created");
	if (q->archived >= 0) sb_printf(&p, "&is_archived=%s", q->archived ? "true" : "false");
	if (q->marked) sb_puts(&p, "&is_marked=true");
	if (q->label && *q->label) {
		sb_puts(&p, "&labels=");
		urlenc(&p, q->label);
	}
	if (q->search && *q->search) {
		sb_puts(&p, "&search=");
		urlenc(&p, q->search);
	}
	for (int i = 0; i < q->nids; i++) {
		sb_puts(&p, "&id=");
		urlenc(&p, q->ids[i]);
	}
	if (q->extra) sb_puts(&p, q->extra);
	jval* v = call_json(a, "GET", p.s, NULL, 200, total);
	sb_free(&p);
	if (v && v->type != J_ARR) { json_free(v); v = NULL; }
	return v;
}

jval* api_get(api_ctx* a, const char* id)
{
	char p[200];
	snprintf(p, sizeof(p), "/api/bookmarks/%s", id);
	return call_json(a, "GET", p, NULL, 200, NULL);
}

jval* api_sync_since(api_ctx* a, const char* since)
{
	sbuf p;
	sb_init(&p);
	sb_puts(&p, "/api/bookmarks/sync");
	if (since && *since) {
		sb_puts(&p, "?since=");
		urlenc(&p, since);
	}
	jval* v = call_json(a, "GET", p.s, NULL, 200, NULL);
	sb_free(&p);
	if (v && v->type != J_ARR) { json_free(v); v = NULL; }
	return v;
}

jval* api_collections(api_ctx* a)
{
	jval* v = call_json(a, "GET", "/api/bookmarks/collections?limit=100", NULL, 200, NULL);
	if (v && v->type != J_ARR) { json_free(v); v = NULL; }
	return v;
}

jval* api_collection(api_ctx* a, const char* id)
{
	char p[200];
	snprintf(p, sizeof(p), "/api/bookmarks/collections/%s", id);
	return call_json(a, "GET", p, NULL, 200, NULL);
}

/* Readeck stores a collection as a saved search: copy its filter fields to the list query.
 * Fields may sit at the top level or under "filters"; unknown keys are skipped. */
static void add_filter(sbuf* b, const char* key, const jval* v)
{
	static const char* const KEYS[] = { "search", "title", "author", "site", "type", "labels", "is_marked", "is_archived",
		                                "range_start", "range_end", "read_status", "is_loaded", "has_errors", "has_labels", NULL };
	bool ok = false;
	for (int i = 0; KEYS[i]; i++)
		if (!strcmp(KEYS[i], key)) ok = true;
	if (!ok || !v) return;
	switch (v->type) {
	case J_STR:
		if (!*v->str) return;
		sb_printf(b, "&%s=", key);
		urlenc(b, v->str);
		break;
	case J_BOOL: sb_printf(b, "&%s=%s", key, v->b ? "true" : "false"); break;
	case J_NUM: sb_printf(b, "&%s=%g", key, v->num); break;
	case J_ARR:
		for (jval* x = v->child; x; x = x->next)
			if (x->type == J_STR && *x->str) {
				sb_printf(b, "&%s=", key);
				urlenc(b, x->str);
			}
		break;
	default: break;
	}
}

char* api_collection_query(const jval* c)
{
	sbuf b;
	sb_init(&b);
	sb_puts(&b, "");
	for (jval* f = c ? c->child : NULL; f; f = f->next)
		if (f->key) add_filter(&b, f->key, f);
	jval* nested = json_get(c, "filters");
	for (jval* f = nested ? nested->child : NULL; f; f = f->next)
		if (f->key) add_filter(&b, f->key, f);
	return b.s ? b.s : strdup("");
}

int api_patch(api_ctx* a, const char* id, const char* body)
{
	char p[200];
	snprintf(p, sizeof(p), "/api/bookmarks/%s", id);
	return call(a, "PATCH", p, body, NULL, NULL, NULL);
}

int api_save_link(api_ctx* a, const char* url, char* id, size_t n)
{
	sbuf b;
	sb_init(&b);
	sb_puts(&b, "{\"url\":");
	sb_json_str(&b, url);
	sb_puts(&b, "}");
	int st = call(a, "POST", "/api/bookmarks", b.s, NULL, NULL, NULL);
	sb_free(&b);
	if (id && n) snprintf(id, n, "%s", a->last.bookmark_id);
	return st;
}

int api_article(api_ctx* a, const char* id, const char* out)
{
	char p[200];
	snprintf(p, sizeof(p), "/api/bookmarks/%s/article", id);
	return call(a, "GET", p, NULL, out, NULL, NULL);
}

int api_batch(api_ctx* a, const char* const* ids, int n, bool images, const char* out)
{
	sbuf b;
	sb_init(&b);
	sb_puts(&b, "{\"id\":[");
	for (int i = 0; i < n; i++) {
		if (i) sb_putc(&b, ',');
		sb_json_str(&b, ids[i]);
	}
	/* an empty prefix: image addresses stay as they are in GET .../article */
	sb_printf(&b, "],\"with_html\":true,\"with_resources\":%s,\"resource_prefix\":\"\"}", images ? "true" : "false");
	http_ctx was      = a->http;
	a->http.timeout_s = 900;
	a->http.stall_s   = 60;
	a->http.accept    = "multipart/mixed, application/json, */*";
	int st = call(a, "POST", "/api/bookmarks/sync", b.s, out, NULL, NULL);
	a->http = was;
	sb_free(&b);
	return st;
}

int api_download(api_ctx* a, const char* url, const char* out)
{
	http_resp r;
	char      full[4096];
	http_ctx  h = a->http;
	if (url[0] == '/') snprintf(full, sizeof(full), "%s%s", a->cfg->server, url);
	else {
		snprintf(full, sizeof(full), "%s", url);
		if (!http_same_origin(a->cfg->server, full)) h.token = NULL; /* someone else's website */
	}
	int rc = http_request(&h, "GET", full, NULL, out, &r);
	int st = rc ? 0 : r.status;
	http_resp_free(&r);
	a->last = r;
	return st;
}

jval* api_info(api_ctx* a) { return call_json(a, "GET", "/api/info", NULL, 200, NULL); }

int api_profile(api_ctx* a) { return call(a, "GET", "/api/profile", NULL, NULL, NULL, NULL); }

int api_account(api_ctx* a, char* account, size_t n)
{
	char* txt = NULL;
	int   st  = call(a, "GET", "/api/profile", NULL, NULL, &txt, NULL);
	jval* v   = st == 200 ? json_parse(txt) : NULL;
	free(txt);
	snprintf(account, n, "%s", json_str(json_get(v, "user"), "username", ""));
	json_free(v);
	return st;
}

jval* api_annotations(api_ctx* a, const char* id)
{
	char p[200];
	snprintf(p, sizeof(p), "/api/bookmarks/%s/annotations", id);
	jval* v = call_json(a, "GET", p, NULL, 200, NULL);
	if (v && v->type != J_ARR) { json_free(v); v = NULL; }
	return v;
}

int api_annotation_create(api_ctx* a, const char* id, const char* body, char* new_id, size_t n)
{
	char p[200];
	snprintf(p, sizeof(p), "/api/bookmarks/%s/annotations", id);
	char* txt = NULL;
	int   st  = call(a, "POST", p, body, NULL, &txt, NULL);
	if (st >= 200 && st < 300) {
		jval* v = json_parse(txt);
		snprintf(new_id, n, "%s", json_str(v, "id", ""));
		json_free(v);
	}
	free(txt);
	return st;
}

int api_annotation_update(api_ctx* a, const char* id, const char* ann, const char* body)
{
	char p[300];
	snprintf(p, sizeof(p), "/api/bookmarks/%s/annotations/%s", id, ann);
	return call(a, "PATCH", p, body, NULL, NULL, NULL);
}

int api_annotation_delete(api_ctx* a, const char* id, const char* ann)
{
	char p[300];
	snprintf(p, sizeof(p), "/api/bookmarks/%s/annotations/%s", id, ann);
	return call(a, "DELETE", p, NULL, NULL, NULL, NULL);
}

/* ---- OAuth device flow ----
 * POST /api/oauth/client  {client_name, client_uri, software_id, software_version, grant_types}
 * POST /api/oauth/device  {client_id, scope}
 * POST /api/oauth/token   {grant_type: device_code, device_code, client_id} -> 201 {access_token}
 */
static int oauth_post(api_ctx* a, const char* server, const char* path, const char* body, char** out)
{
	http_ctx h  = a->http;
	h.token     = NULL; /* these endpoints are unauthenticated */
	char url[1200];
	snprintf(url, sizeof(url), "%s%s", server, path);
	http_resp r;
	int       rc = http_request(&h, "POST", url, body, NULL, &r);
	a->last      = r;
	a->last.body = NULL;
	*out         = r.body;
	r.body       = NULL;
	return rc ? 0 : r.status;
}

int oauth_start(api_ctx* a, const char* server, oauth_flow* f, char* err, size_t errn)
{
	memset(f, 0, sizeof(*f));
	char sw[40];
	srand((unsigned) time(NULL) ^ (unsigned) (size_t) f);
	snprintf(sw, sizeof(sw), "%08x-%04x-4%03x-a%03x-%08x%04x", rand(), rand() & 0xffff, rand() & 0xfff, rand() & 0xfff,
	         rand(), rand() & 0xffff);
	sbuf b;
	sb_init(&b);
	sb_puts(&b, "{\"client_name\":\"Readeck for Kindle\",\"client_uri\":\"https://github.com/\",\"software_id\":");
	sb_json_str(&b, sw);
	sb_puts(&b, ",\"software_version\":\"0.2.0\",\"grant_types\":[\"urn:ietf:params:oauth:grant-type:device_code\"]}");
	char* out = NULL;
	int   st  = oauth_post(a, server, "/api/oauth/client", b.s, &out);
	sb_free(&b);
	jval* v = (st >= 200 && st < 300) ? json_parse(out) : NULL;
	free(out);
	if (!v || !json_str(v, "client_id", NULL)) {
		json_free(v);
		if (!st) snprintf(err, errn, "Couldn't reach the server: %s.", http_error_text(&a->last));
		else snprintf(err, errn, "This server doesn't offer sign-in approval (needs Readeck 0.21 or newer). Use an API token.");
		return -1;
	}
	snprintf(f->client_id, sizeof(f->client_id), "%s", json_str(v, "client_id", ""));
	json_free(v);

	sb_init(&b);
	sb_puts(&b, "{\"client_id\":");
	sb_json_str(&b, f->client_id);
	sb_puts(&b, ",\"scope\":\"bookmarks:read bookmarks:write profile:read\"}");
	st = oauth_post(a, server, "/api/oauth/device", b.s, &out);
	sb_free(&b);
	v = (st >= 200 && st < 300) ? json_parse(out) : NULL;
	free(out);
	if (!v || !json_str(v, "device_code", NULL)) {
		json_free(v);
		snprintf(err, errn, "The server didn't hand out an approval code (HTTP %d).", st);
		return -1;
	}
	snprintf(f->device_code, sizeof(f->device_code), "%s", json_str(v, "device_code", ""));
	snprintf(f->user_code, sizeof(f->user_code), "%s", json_str(v, "user_code", ""));
	snprintf(f->verify_uri, sizeof(f->verify_uri), "%s", json_str(v, "verification_uri", ""));
	snprintf(f->verify_uri_complete, sizeof(f->verify_uri_complete), "%s",
	         json_str(v, "verification_uri_complete", f->verify_uri));
	if (!f->verify_uri[0]) snprintf(f->verify_uri, sizeof(f->verify_uri), "%s/device", server);
	f->interval   = (int) json_num(v, "interval", 5);
	if (f->interval < 1) f->interval = 5;
	f->expires_at = time(NULL) + (long) json_num(v, "expires_in", 300);
	json_free(v);
	return 0;
}

int oauth_poll(api_ctx* a, const char* server, oauth_flow* f, char* token, size_t tn, char* err, size_t errn)
{
	if (time(NULL) > f->expires_at) {
		snprintf(err, errn, "The approval code expired. Tap Connect to get a new one.");
		return -1;
	}
	sbuf b;
	sb_init(&b);
	sb_puts(&b, "{\"grant_type\":\"urn:ietf:params:oauth:grant-type:device_code\",\"device_code\":");
	sb_json_str(&b, f->device_code);
	sb_puts(&b, ",\"client_id\":");
	sb_json_str(&b, f->client_id);
	sb_puts(&b, "}");
	char* out = NULL;
	int   st  = oauth_post(a, server, "/api/oauth/token", b.s, &out);
	sb_free(&b);
	jval* v = json_parse(out);
	free(out);
	if (!st) { json_free(v); return 0; } /* transient network blip: keep waiting */
	if (st >= 200 && st < 300 && json_str(v, "access_token", NULL)) {
		snprintf(token, tn, "%s", json_str(v, "access_token", ""));
		json_free(v);
		return 1;
	}
	const char* e = json_str(v, "error", "");
	int         r = 0;
	if (!strcmp(e, "slow_down")) f->interval += 5;
	else if (strcmp(e, "authorization_pending")) {
		snprintf(err, errn, !strcmp(e, "access_denied") ? "Approval was declined in Readeck." : "Sign-in failed (%s).",
		         *e ? e : "unexpected answer");
		r = -1;
	}
	json_free(v);
	return r;
}
