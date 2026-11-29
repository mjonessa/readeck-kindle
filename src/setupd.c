#define _GNU_SOURCE
#include "setupd.h"

#include "json.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static int lfd = -1;

int setupd_start(int port)
{
	if (lfd >= 0) return lfd;
	lfd = socket(AF_INET, SOCK_STREAM, 0);
	if (lfd < 0) return -1;
	int one = 1;
	setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	struct sockaddr_in a;
	memset(&a, 0, sizeof(a));
	a.sin_family      = AF_INET;
	a.sin_port        = htons((uint16_t) port);
	a.sin_addr.s_addr = htonl(INADDR_ANY);
	if (bind(lfd, (struct sockaddr*) &a, sizeof(a)) || listen(lfd, 4)) {
		close(lfd);
		lfd = -1;
		return -1;
	}
	fcntl(lfd, F_SETFL, O_NONBLOCK);
	return lfd;
}

static void conn_drop(void);

void setupd_stop(void)
{
	conn_drop();
	if (lfd >= 0) close(lfd);
	lfd = -1;
}


static void html_esc(sbuf* b, const char* s)
{
	for (; *s; s++) {
		if (*s == '<') sb_puts(b, "&lt;");
		else if (*s == '>') sb_puts(b, "&gt;");
		else if (*s == '&') sb_puts(b, "&amp;");
		else if (*s == '"') sb_puts(b, "&quot;");
		else sb_putc(b, *s);
	}
}

static void form_get(const char* body, const char* key, char* out, size_t n)
{
	out[0]    = '\0';
	size_t kl = strlen(key);
	for (const char* p = body; p && *p;) {
		if (!strncmp(p, key, kl) && p[kl] == '=') {
			p += kl + 1;
			size_t j = 0;
			while (*p && *p != '&' && j + 1 < n) {
				if (*p == '+') { out[j++] = ' '; p++; }
				else if (*p == '%' && isxdigit((unsigned char) p[1]) && isxdigit((unsigned char) p[2])) {
					char h[3] = { p[1], p[2], 0 };
					out[j++]  = (char) strtol(h, NULL, 16);
					p += 3;
				} else out[j++] = *p++;
			}
			out[j] = '\0';
			return;
		}
		p = strchr(p, '&');
		if (p) p++;
	}
}

static void reply(int fd, const char* status, const char* html)
{
	char hdr[256];
	int  n = snprintf(hdr, sizeof(hdr),
	                  "HTTP/1.0 %s\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
	                  status, strlen(html));
	if (write(fd, hdr, (size_t) n) < 0) return;
	if (write(fd, html, strlen(html)) < 0) return;
}

static const char* CSS =
	"<meta name=viewport content='width=device-width,initial-scale=1'><style>body{font:17px Georgia,serif;max-width:30em;"
	"margin:2em auto;padding:0 1em}input{width:100%;font:inherit;padding:.5em;margin:.3em 0 1em;box-sizing:border-box;"
	"border:2px solid #000}button{font:inherit;padding:.6em 1.4em;background:#000;color:#fff;border:0}"
	"small{color:#555}</style>";

/* One connection at a time, read as it arrives: the app's loop calls us whenever the socket is
 * readable, so a slow (or idle) phone never holds up the screen. */
static int    cfd = -1;
static sbuf   creq;
static time_t cdeadline;

static void conn_drop(void)
{
	if (cfd >= 0) close(cfd);
	cfd = -1;
	sb_free(&creq);
}

int setupd_fd(void) { return cfd >= 0 ? cfd : lfd; }

void setupd_tick(void)
{
	if (cfd >= 0 && time(NULL) > cdeadline) conn_drop(); /* 5 s to send a request */
}

/* has the whole request (headers + Content-Length body, 16 KB at most) arrived? */
static bool request_complete(const sbuf* r)
{
	if (r->len >= 16384) return true;
	char* he = r->s ? strstr(r->s, "\r\n\r\n") : NULL;
	if (!he) return false;
	char*  cl   = strcasestr(r->s, "\r\ncontent-length:");
	size_t want = (size_t) (he + 4 - r->s) + (cl && cl < he ? (size_t) atol(cl + 17) : 0);
	return r->len >= want;
}

bool setupd_serve(const char* current, const char* pin, char* server, size_t sn, char* token, size_t tn)
{
	if (lfd < 0) return false;
	if (cfd < 0) {
		cfd = accept(lfd, NULL, NULL);
		if (cfd < 0) return false;
		fcntl(cfd, F_SETFL, fcntl(cfd, F_GETFL) | O_NONBLOCK);
		fcntl(cfd, F_SETFD, FD_CLOEXEC);
		sb_init(&creq);
		cdeadline = time(NULL) + 5;
	}
	char buf[2048];
	for (;;) {
		ssize_t n = read(cfd, buf, sizeof(buf));
		if (n > 0) { sb_putn(&creq, buf, (size_t) n); if (creq.len >= 16384) break; continue; }
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
		if (n < 0 && errno == EINTR) continue;
		break; /* closed */
	}
	if (!request_complete(&creq) && time(NULL) <= cdeadline) {
		/* wait for the rest, unless the phone hung up */
		struct pollfd q = { cfd, POLLIN, 0 };
		if (!(poll(&q, 1, 0) > 0 && (q.revents & (POLLHUP | POLLERR)))) return false;
	}
	int  fd  = cfd;
	sbuf req = creq;
	cfd      = -1;
	sb_init(&creq);
	/* replies are small: let them go out in one blocking write */
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
	struct timeval tv = { 2, 0 };
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	bool got = false;
	if (req.s && !strncmp(req.s, "POST /save", 10)) {
		char* body = strstr(req.s, "\r\n\r\n");
		body       = body ? body + 4 : (char*) "";
		char got_pin[16];
		form_get(body, "pin", got_pin, sizeof(got_pin));
		if (!pin || strcmp(got_pin, pin)) {
			server[0] = token[0] = '\0';
			reply(fd, "403 Forbidden",
			      "<!doctype html><meta name=viewport content='width=device-width'><body style='font:18px Georgia;margin:2em'>"
			      "<h2>Wrong code</h2><p>Type the 4-digit code shown on the Kindle's screen.</p><p><a href='/'>Try again</a></p>");
			sb_free(&req);
			close(fd);
			return false;
		}
		form_get(body, "server", server, sn);
		form_get(body, "token", token, tn);
		got = server[0] != '\0';
		reply(fd, "200 OK",
		      got ? "<!doctype html><meta name=viewport content='width=device-width'><body style='font:18px Georgia;margin:2em'>"
		            "<h2>Sent to your Kindle</h2><p>Check the Kindle's screen to finish connecting.</p>"
		          : "<!doctype html><body><p>Please enter a server address.</p><p><a href='/'>Back</a></p>");
	} else if (req.s && !strncmp(req.s, "GET / ", 6)) {
		sbuf h;
		sb_init(&h);
		sb_puts(&h, "<!doctype html><title>Readeck for Kindle</title>");
		sb_puts(&h, CSS);
		sb_puts(&h, "<h2>Readeck for Kindle</h2><form method=post action=/save><label>Code shown on the Kindle<input name=pin "
		            "inputmode=numeric autocomplete=off maxlength=4 required></label><label>Server address<input name=server "
		            "autocapitalize=off autocorrect=off placeholder='https://readeck.example.com' value=\"");
		html_esc(&h, current ? current : "");
		sb_puts(&h, "\"></label><label>API token <small>(optional: leave empty to approve the Kindle in Readeck instead)"
		            "</small><input name=token autocapitalize=off autocorrect=off autocomplete=off></label>"
		            "<button>Send to Kindle</button></form><p><small>This page only works while the Kindle's Server screen is "
		            "open.</small></p>");
		reply(fd, "200 OK", h.s);
		sb_free(&h);
	} else {
		reply(fd, "404 Not Found", "<!doctype html><p>Not here.</p>");
	}
	sb_free(&req);
	close(fd);
	return got;
}
