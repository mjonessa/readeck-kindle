#include "http.h"

#include "json.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* curl config files take "quoted" values with backslash escapes */
static void cfg_line(sbuf* b, const char* key, const char* val)
{
	sb_puts(b, key);
	sb_puts(b, " = \"");
	for (const char* p = val; *p; p++) {
		if (*p == '"' || *p == '\\') sb_putc(b, '\\');
		if (*p == '\n' || *p == '\r') continue;
		sb_putc(b, *p);
	}
	sb_puts(b, "\"\n");
}

void http_resp_free(http_resp* r)
{
	free(r->body);
	r->body     = NULL;
	r->body_len = 0;
}

/* ---- origins: who may see the token ---- */

typedef struct {
	bool https;
	char host[256];
	int  port;
} origin;

/* Strict on purpose: anything curl might read differently than we do (user@host, backslashes,
 * escapes) isn't an origin, so the token stays home. */
static bool parse_origin(const char* url, bool allow_user, origin* o)
{
	if (!strncasecmp(url, "https://", 8)) { o->https = true; url += 8; }
	else if (!strncasecmp(url, "http://", 7)) { o->https = false; url += 7; }
	else return false;
	size_t n = strcspn(url, "/?#");
	if (allow_user) /* the server address itself may carry a proxy's user:password@ */
		for (size_t i = n; i > 0; i--)
			if (url[i - 1] == '@') { url += i; n -= i; break; }
	for (size_t i = 0; i < n; i++)
		if ((unsigned char) url[i] <= ' ' || strchr("\\@%{}", url[i])) return false;
	size_t h = 0;
	if (n && url[0] == '[') { /* IPv6 */
		while (h < n && url[h] != ']') h++;
		if (h++ == n) return false;
	} else {
		while (h < n && url[h] != ':') h++;
	}
	if (!h || h >= sizeof(o->host)) return false;
	for (size_t i = 0; i < h; i++) o->host[i] = (char) tolower((unsigned char) url[i]);
	o->host[h] = '\0';
	o->port    = o->https ? 443 : 80;
	if (h == n) return true;
	if (url[h] != ':') return false;
	if (h + 1 == n) return true; /* "host:" */
	int port = 0;
	for (size_t i = h + 1; i < n; i++) {
		if (url[i] < '0' || url[i] > '9' || port > 65535) return false;
		port = port * 10 + (url[i] - '0');
	}
	o->port = port;
	return true;
}

bool http_same_origin(const char* server, const char* url)
{
	origin a, b;
	return parse_origin(server, true, &a) && parse_origin(url, false, &b) && a.https == b.https && a.port == b.port &&
	       !strcmp(a.host, b.host);
}

/* http://host -> https://host, both on their standard ports: a proxy insisting on TLS */
static bool tls_upgrade(const char* from, const char* to)
{
	origin a, b;
	return parse_origin(from, true, &a) && parse_origin(to, false, &b) && !a.https && a.port == 80 && b.https &&
	       b.port == 443 && !strcmp(a.host, b.host);
}

/* "Date: Wed, 30 Dec 2026 09:40:37 GMT" -> epoch, 0 if it isn't one */
static time_t parse_date(const char* v)
{
	static const char MON[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
	char              mon[4] = "";
	int               d, y, h, m, s;
	while (*v == ' ' || *v == '\t') v++;
	if (sscanf(v, "%*3s, %d %3s %d %d:%d:%d", &d, mon, &y, &h, &m, &s) != 6 || strlen(mon) != 3) return 0;
	const char* at = strstr(MON, mon);
	if (!at || (at - MON) % 3 || y < 2000 || y > 2200) return 0;
	struct tm tm = { .tm_year = y - 1900, .tm_mon = (int) (at - MON) / 3, .tm_mday = d, .tm_hour = h, .tm_min = m, .tm_sec = s };
	time_t    t  = timegm(&tm);
	return t > 0 ? t : 0;
}

/* One curl run. With a token, curl doesn't follow redirects itself (older versions pass our
 * Authorization header on to any host): redirect gets the next address instead. */
static int request_once(const http_ctx* ctx, const char* method, const char* url, const char* json_body,
                        const char* out_path, http_resp* resp, char* redirect, size_t rn)
{
	redirect[0] = '\0';
	bool follow = !(ctx->token && *ctx->token);
	memset(resp, 0, sizeof(*resp));

	char body_path[1024] = "";
	char resp_path[1024], hdr_path[1024];
	static int seq;
	seq++;
	snprintf(resp_path, sizeof(resp_path), "%s/resp.%d.%d", ctx->tmp_dir, (int) getpid(), seq);
	snprintf(hdr_path, sizeof(hdr_path), "%s/hdr.%d.%d", ctx->tmp_dir, (int) getpid(), seq);
	resp->total_count = -1;
	const char* dest = out_path ? out_path : resp_path;
	char        dest_tmp[1100];
	snprintf(dest_tmp, sizeof(dest_tmp), "%s.part", dest);

	resp->curl_exit = -1; /* until curl has run */
	if (json_body) {
		snprintf(body_path, sizeof(body_path), "%s/body.%d", ctx->tmp_dir, (int) getpid());
		if (write_file_atomic(body_path, json_body, strlen(json_body))) return -1;
	}

	sbuf cfg;
	sb_init(&cfg);
	cfg_line(&cfg, "url", url);
	cfg_line(&cfg, "request", method);
	cfg_line(&cfg, "output", dest_tmp);
	cfg_line(&cfg, "write-out", "%{http_code} %{redirect_url}");
	cfg_line(&cfg, "dump-header", hdr_path);
	char acc[200];
	snprintf(acc, sizeof(acc), "Accept: %s", ctx->accept ? ctx->accept : "application/json, text/html");
	cfg_line(&cfg, "header", acc);
	if (ctx->token && *ctx->token) {
		char h[2048];
		snprintf(h, sizeof(h), "Authorization: Bearer %s", ctx->token);
		cfg_line(&cfg, "header", h);
	}
	if (json_body) {
		char d[1100];
		cfg_line(&cfg, "header", "Content-Type: application/json");
		snprintf(d, sizeof(d), "@%s", body_path);
		cfg_line(&cfg, "data-binary", d);
	}
	if (ctx->ca_bundle && *ctx->ca_bundle) cfg_line(&cfg, "cacert", ctx->ca_bundle);
	char t[32];
	snprintf(t, sizeof(t), "%d", ctx->timeout_s > 0 ? ctx->timeout_s : 60);
	cfg_line(&cfg, "max-time", t);
	cfg_line(&cfg, "connect-timeout", "15");
	if (ctx->stall_s > 0) {
		snprintf(t, sizeof(t), "%d", ctx->stall_s);
		cfg_line(&cfg, "speed-time", t);
		cfg_line(&cfg, "speed-limit", "1");
	}

	int in_pipe[2], out_pipe[2];
	if (pipe(in_pipe)) { sb_free(&cfg); return -1; }
	if (pipe(out_pipe)) { close(in_pipe[0]); close(in_pipe[1]); sb_free(&cfg); return -1; }

	pid_t pid = fork();
	if (pid < 0) {
		close(in_pipe[0]); close(in_pipe[1]);
		close(out_pipe[0]); close(out_pipe[1]);
		sb_free(&cfg);
		return -1;
	}
	if (pid == 0) {
#ifdef __linux__
		/* if we're killed mid-download, curl goes too, instead of finishing into a file nobody owns */
		prctl(PR_SET_PDEATHSIG, SIGKILL);
		if (getppid() == 1) _exit(127);
#endif
		dup2(in_pipe[0], 0);
		dup2(out_pipe[1], 1);
		int devnull = open("/dev/null", O_WRONLY);
		if (devnull >= 0) dup2(devnull, 2);
		close(in_pipe[1]);
		close(out_pipe[0]);
		const char* curl = ctx->curl_path ? ctx->curl_path : "curl";
		/* -g: brackets and braces in an address are just characters */
		if (follow) execlp(curl, curl, "-sS", "-g", "-L", "-K", "-", (char*) NULL);
		else execlp(curl, curl, "-sS", "-g", "-K", "-", (char*) NULL);
		_exit(127);
	}
	close(in_pipe[0]);
	close(out_pipe[1]);
	signal(SIGPIPE, SIG_IGN);
	ssize_t w = write(in_pipe[1], cfg.s, cfg.len);
	(void) w;
	close(in_pipe[1]);
	sb_free(&cfg);

	char    code[4096] = { 0 };
	ssize_t n        = 0, r;
	while ((r = read(out_pipe[0], code + n, sizeof(code) - 1 - (size_t) n)) > 0) n += r;
	close(out_pipe[0]);
	int st;
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
	if (*body_path) unlink(body_path);

	resp->status    = atoi(code);
	const char* next = strchr(code, ' ');
	if (!follow && next && next[1] && strlen(next + 1) < rn && (size_t) n < sizeof(code) - 1 && resp->status >= 300 &&
	    resp->status < 400)
		snprintf(redirect, rn, "%s", next + 1);
	resp->curl_exit = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
	char* hdrs      = read_file(hdr_path, NULL);
	unlink(hdr_path);
	if (hdrs) {
		for (char* l = hdrs; l && *l;) {
			char* nl = strchr(l, '\n');
			if (!strncasecmp(l, "total-count:", 12)) resp->total_count = atol(l + 12);
			else if (!strncasecmp(l, "date:", 5)) resp->date = parse_date(l + 5);
			else if (!strncasecmp(l, "bookmark-id:", 12)) {
				const char* v = l + 12;
				while (*v == ' ' || *v == '\t') v++;
				size_t n = strcspn(v, "\r\n");
				if (n >= sizeof(resp->bookmark_id)) n = sizeof(resp->bookmark_id) - 1;
				memcpy(resp->bookmark_id, v, n);
				resp->bookmark_id[n] = '\0';
			}
			l = nl ? nl + 1 : NULL;
		}
		free(hdrs);
	}
	if (!WIFEXITED(st) || WEXITSTATUS(st) != 0 || resp->status == 0) {
		unlink(dest_tmp);
		resp->status = 0;
		return -1;
	}
	if (out_path && (resp->status < 200 || resp->status >= 300)) {
		/* keep error body in memory, don't clobber an existing article */
		resp->body = read_file(dest_tmp, &resp->body_len);
		unlink(dest_tmp);
		return 0;
	}
	if (rename(dest_tmp, dest)) {
		/* curl doesn't create the output file for an empty body (e.g. 204) */
		if (errno != ENOENT) return -1;
		if (out_path) write_file_atomic(dest, "", 0);
		return 0;
	}
	if (!out_path) {
		resp->body = read_file(resp_path, &resp->body_len);
		unlink(resp_path);
	}
	return 0;
}

int http_request(const http_ctx* ctx, const char* method, const char* url, const char* json_body,
                 const char* out_path, http_resp* resp)
{
	http_ctx c = *ctx;
	char     at[8192], next[4096];
	if ((size_t) snprintf(at, sizeof(at), "%s", url) >= sizeof(at)) { /* never ask for half an address */
		memset(resp, 0, sizeof(*resp));
		resp->total_count = -1;
		resp->curl_exit   = 3; /* as curl says it: malformed URL */
		return -1;
	}
	for (int hop = 0;; hop++) {
		int rc = request_once(&c, method, at, json_body, out_path, resp, next, sizeof(next));
		if (rc || !next[0] || hop >= 5) return rc;
		if (strncasecmp(next, "http://", 7) && strncasecmp(next, "https://", 8)) return rc;
		bool home = http_same_origin(at, next) || tls_upgrade(at, next);
		if (!home && strcmp(method, "GET")) return rc; /* never hand a change to another server */
		if (!home) c.token = NULL;
		if (resp->status == 303) { method = "GET"; json_body = NULL; }
		http_resp_free(resp);
		snprintf(at, sizeof(at), "%s", next);
	}
}

bool http_unreachable(const http_resp* r)
{
	switch (r->curl_exit) {
	case 5:   /* proxy name */
	case 6:   /* DNS */
	case 7:   /* connect */
	case 35:  /* TLS and certificates: the same for every request */
	case 51:
	case 58:
	case 60:
	case 77:
	case 127: /* no curl */
	case -1: return true;
	default: return false;
	}
}

const char* http_error_text(const http_resp* r)
{
	switch (r->curl_exit) {
	case 6: return "the server name couldn't be found (DNS)";
	case 7: return "the server refused the connection or is down";
	case 28: return "the server didn't answer in time";
	case 18:
	case 52:
	case 56: return "the server dropped the connection";
	case 35:
	case 51:
	case 58:
	case 60: return "its certificate isn't trusted (set ca_bundle in config.ini)";
	case 127: return "curl isn't available on this device";
	default: return "the connection failed";
	}
}
