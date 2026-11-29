#include "http.h"

#include "json.h"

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

int http_request(const http_ctx* ctx, const char* method, const char* url, const char* json_body,
                 const char* out_path, http_resp* resp)
{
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

	if (json_body) {
		snprintf(body_path, sizeof(body_path), "%s/body.%d", ctx->tmp_dir, (int) getpid());
		if (write_file_atomic(body_path, json_body, strlen(json_body))) return -1;
	}

	sbuf cfg;
	sb_init(&cfg);
	cfg_line(&cfg, "url", url);
	cfg_line(&cfg, "request", method);
	cfg_line(&cfg, "output", dest_tmp);
	cfg_line(&cfg, "write-out", "%{http_code}");
	cfg_line(&cfg, "dump-header", hdr_path);
	cfg_line(&cfg, "header", "Accept: application/json, text/html");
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

	int in_pipe[2], out_pipe[2];
	if (pipe(in_pipe) || pipe(out_pipe)) { sb_free(&cfg); return -1; }

	pid_t pid = fork();
	if (pid < 0) { sb_free(&cfg); return -1; }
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
		execlp(curl, curl, "-sS", "-L", "-K", "-", (char*) NULL);
		_exit(127);
	}
	close(in_pipe[0]);
	close(out_pipe[1]);
	signal(SIGPIPE, SIG_IGN);
	ssize_t w = write(in_pipe[1], cfg.s, cfg.len);
	(void) w;
	close(in_pipe[1]);
	sb_free(&cfg);

	char    code[16] = { 0 };
	ssize_t n        = 0, r;
	while ((r = read(out_pipe[0], code + n, sizeof(code) - 1 - (size_t) n)) > 0) n += r;
	close(out_pipe[0]);
	int st;
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
	if (*body_path) unlink(body_path);

	resp->status    = atoi(code);
	resp->curl_exit = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
	char* hdrs      = read_file(hdr_path, NULL);
	unlink(hdr_path);
	if (hdrs) {
		for (char* l = hdrs; l && *l;) {
			char* nl = strchr(l, '\n');
			if (!strncasecmp(l, "total-count:", 12)) resp->total_count = atol(l + 12);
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

const char* http_error_text(const http_resp* r)
{
	switch (r->curl_exit) {
	case 6: return "the server name couldn't be found (DNS)";
	case 7: return "the server refused the connection or is down";
	case 28: return "the server didn't answer in time";
	case 35:
	case 51:
	case 58:
	case 60: return "its certificate isn't trusted (set ca_bundle in config.ini)";
	case 127: return "curl isn't available on this device";
	default: return "the connection failed";
	}
}
