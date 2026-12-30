#!/usr/bin/env python3
"""In-memory stand-in for the Readeck API endpoints the Kindle client uses.

GET    /api/info                                  version + features (oauth)
GET    /api/profile
GET    /api/bookmarks?is_archived=&is_marked=&labels=&sort=&limit=&offset=   (Total-Count header)
GET    /api/bookmarks/<id>
PATCH  /api/bookmarks/<id>      read_progress, is_archived, is_marked, add_labels, remove_labels
GET    /api/bookmarks/<id>/article                (HTML with an image)
GET    /img/<name>                                (PNG)
GET/POST /api/bookmarks/<id>/annotations, PATCH/DELETE .../annotations/<aid>
POST   /api/oauth/client, /api/oauth/device, /api/oauth/token  (device flow; /_approve approves)
POST   /api/bookmarks/sync {id, with_html, with_resources, resource_prefix}   multipart/mixed (0.20+)
POST   /api/bookmarks {url, labels}               202 + Bookmark-Id (saving a link)
Test helpers: GET /_state, POST /_set {id: fields|null}, POST /_approve, GET /_log,
              POST /_delay {"article": seconds, "annotation": seconds} (slow article downloads, for
              interrupting a sync; slow highlight creation, for highlighting during one)
              POST /_fail {"annotation": 500, "image": 503} (answer these with an error; 0 = work again)
              also "sync", "list" (bookmark lists) and "annotations" (reading an article's highlights)
              "batch" (POST /api/bookmarks/sync; "cut" drops the connection halfway, "short" ends the
              answer halfway as if it were complete)
              GET /_images: every image request, as [path, Authorization header or ""]
              Bookmark fields starting with _ change how its article is served: _article_status (an
              error code), _article_drop (close the connection), _html (its text)
              /img/redirect/<url> redirects there
Environment: MOCK_NO_SYNC=1 (no /api/bookmarks/sync), MOCK_USER (account name), MOCK_IDS (id prefix),
             MOCK_CLOCK (seconds the server's clock is ahead, or behind if negative)
"""
import base64
import datetime
import json
import os
import re
import socket
import struct
import sys
import time
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

TOKEN = "testtoken"
TOKENS = {TOKEN}
BOOKMARKS = {}
ANNOTATIONS = {}
LOG = []
OAUTH = {"approved": False, "device_code": "devcode123", "polls": 0}
DELETED = {}      # id -> time
COLLECTIONS = {
    "col1": {"id": "col1", "name": "Energy favourites", "labels": "energy", "is_marked": None, "is_archived": None},
    "col2": {"id": "col2", "name": "Starred", "is_marked": True},
}
NO_SYNC_ROUTE = os.environ.get("MOCK_NO_SYNC") == "1"
STATS = {"list_calls": 0, "sync_calls": 0, "batch_calls": 0}
DELAY = {"article": 0.0, "annotation": 0.0}
FAIL = {"annotation": 0, "image": 0, "sync": 0, "list": 0, "annotations": 0, "batch": 0}
IMAGES = []
USER = os.environ.get("MOCK_USER", "jonesy")
IDS = os.environ.get("MOCK_IDS", "bm")
CLOCK = float(os.environ.get("MOCK_CLOCK", "0"))


def now_iso():
    return datetime.datetime.fromtimestamp(time.time() + CLOCK, datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.%fZ")


def parse_iso(t):
    return datetime.datetime.fromisoformat(t.replace("Z", "+00:00"))


def png(w, h):
    raw = b"".join(b"\x00" + bytes((x * 255 // max(1, w - 1)) for x in range(w)) for _ in range(h))
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0)) + \
        chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")


PNG = png(400, 240)
LABELS = ["homelab", "energy", "linux", "e-ink", "longreads"]


def seed(n):
    for i in range(n):
        bid = f"{IDS}{i:03d}"
        BOOKMARKS[bid] = {
            "id": bid,
            "title": f"Test article {i}",
            "site_name": ["lwn.net", "example.org", "selfh.st"][i % 3],
            "url": f"https://example.org/{i}",
            "created": f"2026-{1 + i // 28 % 12:02d}-{1 + i % 28:02d}T10:00:00Z",
            "updated": "2026-11-01T00:00:00.000000Z",
            "read_progress": 0,
            "is_archived": False,
            "is_marked": i % 10 == 0,
            "labels": [LABELS[i % len(LABELS)]] if i % 2 == 0 else [],
            "has_article": True,
            "state": 0,
            "word_count": 400 + (i * 37) % 6000,
            **({} if NO_SYNC_ROUTE else {"note": ""}),  # 0.23+
            "authors": [["Jane Doe", "José Núñez"], ["Jane Doe"], []][i % 3],
            **({"published": f"2025-{1 + i % 12:02d}-{1 + i % 28:02d}T08:30:00Z"} if i % 2 == 0 else {}),
        }


ARTICLE = """<section><h2>Heading &amp; more</h2><p>First paragraph with <em>emphasis</em>, <strong>bold text</strong>,
a <a href="#">link</a>, <code>inline_code()</code> and an entity &mdash; plus &#8220;quotes&#8221;.</p>
<ul><li>One</li><li>Two</li></ul><blockquote><p>A quote.</p></blockquote>
<figure><img src="/img/pic1.png" alt="A gradient"><figcaption>Caption under the image</figcaption></figure>
<pre>code
  block</pre><h3>Second section</h3>""" + "".join(
    f"<p>Filler paragraph {k}. " + "Lorem ipsum dolor sit amet, consectetur adipiscing elit. " * 6 + "</p>" for k in range(30)
) + "</section>"


class H(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def date_time_string(self, timestamp=None):  # the Date header
        return super().date_time_string(time.time() + CLOCK if timestamp is None else timestamp)

    def _body(self):
        n = int(self.headers.get("Content-Length", 0))
        raw = self.rfile.read(n) if n else b""
        LOG.append(f"{self.command} {self.path} {raw[:200].decode(errors='replace')}")
        try:
            return json.loads(raw or b"{}")
        except Exception:
            return {}

    def _auth(self):
        h = self.headers.get("Authorization", "")
        if not h.startswith("Bearer ") or h[7:] not in TOKENS:
            self._send(401, {"status": 401, "message": "Unauthorized"})
            return False
        return True

    def _send(self, code, obj, ctype="application/json", headers=None):
        body = obj if isinstance(obj, bytes) else json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        u = urlparse(self.path)
        p = u.path.strip("/").split("/")
        LOG.append(f"GET {self.path}")
        if u.path == "/_state":
            return self._send(200, {"bookmarks": BOOKMARKS, "annotations": ANNOTATIONS})
        if u.path == "/_log":
            return self._send(200, LOG)
        if u.path == "/_stats":
            return self._send(200, STATS)
        if u.path == "/_images":
            return self._send(200, IMAGES)
        if p[0] == "img":
            IMAGES.append([self.path, self.headers.get("Authorization", "")])
            if FAIL["image"]:
                return self._send(FAIL["image"], b"no image", "text/plain")
            if self.path.startswith("/img/redirect/"):
                return self._send(302, b"", "text/plain", {"Location": self.path[len("/img/redirect/"):]})
            return self._send(200, PNG, "image/png")
        if u.path == "/api/info":
            return self._send(200, {"version": {"canonical": "0.22.1"}, "features": ["oauth", "email"]})
        if not self._auth():
            return
        if u.path == "/api/profile":
            return self._send(200, {"user": {"username": USER}})
        if u.path == "/api/bookmarks/sync":
            if NO_SYNC_ROUTE:
                return self._send(404, {"status": 404})
            STATS["sync_calls"] += 1
            if FAIL["sync"]:
                return self._send(FAIL["sync"], {"status": FAIL["sync"]})
            q = parse_qs(u.query)
            since = parse_iso(q["since"][0]) if "since" in q else None
            out = []
            for b in BOOKMARKS.values():
                if since is None or parse_iso(b["updated"]) >= since:
                    out.append({"id": b["id"], "time": b["updated"], "type": "update"})
            if since is not None:
                for bid, t in DELETED.items():
                    if parse_iso(t) >= since:
                        out.append({"id": bid, "time": t, "type": "delete"})
            out.sort(key=lambda e: e["time"])
            return self._send(200, out)
        if u.path == "/api/bookmarks/collections":
            return self._send(200, list(COLLECTIONS.values()))
        if p[:3] == ["api", "bookmarks", "collections"] and len(p) == 4:
            c = COLLECTIONS.get(p[3])
            return self._send(200, c) if c else self._send(404, {"status": 404})
        if p[:2] == ["api", "bookmarks"] and len(p) == 2:
            q = parse_qs(u.query)
            if "id" not in q:
                STATS["list_calls"] += 1
            if FAIL["list"]:
                return self._send(FAIL["list"], {"status": FAIL["list"]})
            items = list(BOOKMARKS.values())
            if "id" in q:
                items = [b for b in items if b["id"] in q["id"]]
            if "search" in q:
                items = [b for b in items if q["search"][0].lower() in b["title"].lower()]
            if "is_archived" in q:
                want = q["is_archived"][0] == "true"
                items = [b for b in items if b["is_archived"] == want]
            if q.get("is_marked") == ["true"]:
                items = [b for b in items if b["is_marked"]]
            if "labels" in q:
                items = [b for b in items if q["labels"][0] in b["labels"]]
            sort = q.get("sort", ["-created"])[0]
            items.sort(key=lambda b: (b["created"], b["id"]), reverse=sort.startswith("-"))
            off = int(q.get("offset", ["0"])[0])
            lim = int(q.get("limit", ["20"])[0])
            return self._send(200, items[off:off + lim], headers={"Total-Count": str(len(items))})
        if p[:2] == ["api", "bookmarks"] and len(p) >= 3:
            b = BOOKMARKS.get(p[2])
            if not b:
                return self._send(404, {"status": 404})
            if len(p) == 3:
                return self._send(200, b)
            if p[3] == "article":
                if b.get("_article_status"):  # test hook: a proxy that won't pass this article on
                    return self._send(b["_article_status"], b"<html>Bad Gateway</html>", "text/html")
                if b.get("_article_drop"):  # test hook: the connection dies before any answer
                    self.close_connection = True
                    self.connection.shutdown(socket.SHUT_RDWR)
                    return
                if DELAY["article"]:
                    time.sleep(DELAY["article"])
                return self._send(200, b.get("_html", ARTICLE).encode(), "text/html; charset=utf-8")
            if p[3] == "annotations":
                if FAIL["annotations"]:
                    return self._send(FAIL["annotations"], {"status": FAIL["annotations"]})
                return self._send(200, list(ANNOTATIONS.get(p[2], {}).values()))
        self._send(404, {"status": 404})

    def do_PATCH(self):
        data = self._body()
        if not self._auth():
            return
        p = urlparse(self.path).path.strip("/").split("/")
        if p[:2] != ["api", "bookmarks"] or len(p) < 3 or p[2] not in BOOKMARKS:
            return self._send(404, {"status": 404})
        b = BOOKMARKS[p[2]]
        if len(p) == 5 and p[3] == "annotations":
            a = ANNOTATIONS.get(p[2], {}).get(p[4])
            if not a:
                return self._send(404, {"status": 404})
            a.update({k: v for k, v in data.items() if k in ("color", "note")})
            return self._send(200, a)
        for k in ("read_progress", "is_archived", "is_marked") + (() if NO_SYNC_ROUTE else ("note",)):
            if k in data:
                b[k] = data[k]
        for l in data.get("add_labels", []):
            if l not in b["labels"]:
                b["labels"].append(l)
        for l in data.get("remove_labels", []):
            if l in b["labels"]:
                b["labels"].remove(l)
        b["updated"] = now_iso()
        self._send(200, {"id": b["id"], "updated": b["updated"]})

    def do_DELETE(self):
        self._body()
        if not self._auth():
            return
        p = urlparse(self.path).path.strip("/").split("/")
        if len(p) == 5 and p[3] == "annotations" and p[4] in ANNOTATIONS.get(p[2], {}):
            del ANNOTATIONS[p[2]][p[4]]
            return self._send(204, b"")
        self._send(404, {"status": 404})

    def _batch(self, data):
        """As Readeck's SyncExporter does it: streamed, one html part per article, then its resources.
        An article that can't be served on its own (_article_status, _article_drop) isn't in here either."""
        if NO_SYNC_ROUTE:
            return self._send(405, {"status": 405})
        STATS["batch_calls"] += 1
        if isinstance(FAIL["batch"], int) and FAIL["batch"]:
            return self._send(FAIL["batch"], {"status": FAIL["batch"]})
        parts = []
        for bid in data.get("id", []):
            b = BOOKMARKS.get(bid)
            if not b or b.get("_article_status") or b.get("_article_drop") or not b.get("has_article"):
                continue
            html = b.get("_html", ARTICLE)
            if ANNOTATIONS.get(bid):  # without its id: the converter gives the tag no attributes here
                html = html.replace("First", "<rd-annotation>First</rd-annotation>", 1)
            parts.append((bid, "html", f"/api/bookmarks/{bid}/article", html.encode(), None))
            if data.get("with_resources") and not FAIL["image"]:
                parts.append((bid, "resource", f"/img/{bid}-thumbnail.png", PNG, "thumbnail"))
                for src in re.findall(r'<img src="(/img/[^"]+)"', html):
                    if "/redirect/" not in src:
                        parts.append((bid, "resource", src, PNG, "embedded"))
        assert data.get("resource_prefix") == ""  # else the addresses in the html would be others
        sep = "0a1b2c3d4e5f"
        self.send_response(200)
        self.send_header("Content-Type", f'multipart/mixed; boundary="{sep}"')
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()

        def chunk(d):
            self.wfile.write(b"%x\r\n%s\r\n" % (len(d), d))
            self.wfile.flush()
        for i, (bid, kind, loc, body, group) in enumerate(parts):
            h = f"--{sep}\r\nBookmark-Id: {bid}\r\nLocation: {loc}\r\nType: {kind}\r\n"
            h += f"Group: {group}\r\nContent-Length: {len(body)}\r\n" if group else "Content-Type: text/html\r\n"
            if kind == "html" and DELAY["article"]:
                time.sleep(DELAY["article"])
            if FAIL["batch"] in ("cut", "short") and i == len(parts) // 2:
                chunk((("\r\n" if i else "") + h + "\r\n").encode() + body[:len(body) // 2])
                if FAIL["batch"] == "short":
                    break
                self.close_connection = True
                self.connection.shutdown(socket.SHUT_RDWR)
                return
            chunk((("\r\n" if i else "") + h + "\r\n").encode() + body)
        else:
            chunk(f"\r\n--{sep}--\r\n".encode())
        self.wfile.write(b"0\r\n\r\n")

    def do_POST(self):
        u = urlparse(self.path)
        data = self._body()
        p = u.path.strip("/").split("/")
        if u.path == "/_set":
            for bid, fields in data.items():
                if fields is None:
                    if BOOKMARKS.pop(bid, None):
                        DELETED[bid] = now_iso()
                else:
                    BOOKMARKS.setdefault(bid, {}).update(fields)
                    if "updated" not in fields:
                        BOOKMARKS[bid]["updated"] = now_iso()
            return self._send(200, {"ok": True})
        if u.path == "/_delay":
            DELAY.update(data)
            return self._send(200, {"ok": True})
        if u.path == "/_fail":
            FAIL.update(data)
            return self._send(200, {"ok": True})
        if u.path == "/_approve":
            OAUTH["approved"] = True
            return self._send(200, {"ok": True})
        if u.path == "/_annotate":
            for bid, a in data.items():
                ANNOTATIONS.setdefault(bid, {})[a["id"]] = a
            return self._send(200, {"ok": True})
        if u.path == "/api/oauth/client":
            if data.get("grant_types") != ["urn:ietf:params:oauth:grant-type:device_code"]:
                return self._send(400, {"error": "invalid_client_metadata"})
            return self._send(201, {"client_id": "client-xyz"})
        if u.path == "/api/oauth/device":
            if data.get("client_id") != "client-xyz":
                return self._send(400, {"error": "invalid_client"})
            OAUTH["approved"] = False
            return self._send(200, {"device_code": OAUTH["device_code"], "user_code": "WDJB-MJHT",
                                    "verification_uri": "http://127.0.0.1/device",
                                    "verification_uri_complete": "http://127.0.0.1/device?user_code=WDJB-MJHT",
                                    "expires_in": 300, "interval": 1})
        if u.path == "/api/oauth/token":
            OAUTH["polls"] += 1
            if data.get("device_code") != OAUTH["device_code"]:
                return self._send(400, {"error": "invalid_grant"})
            if not OAUTH["approved"]:
                return self._send(400, {"error": "authorization_pending"})
            TOKENS.add("oauth-token-1")
            return self._send(201, {"access_token": "oauth-token-1", "token_type": "Bearer"})
        if not self._auth():
            return
        if p == ["api", "bookmarks", "sync"]:
            return self._batch(data)
        if p == ["api", "bookmarks"]:
            url = data.get("url", "")
            if FAIL.get("save"):
                return self._send(FAIL["save"], {"status": FAIL["save"]})
            if not url.startswith(("http://", "https://")):
                return self._send(422, {"status": 422, "errors": {"url": ["invalid URL"]}})
            bid = f"saved{len(BOOKMARKS):03d}"
            BOOKMARKS[bid] = {"id": bid, "title": f"Saved: {url}", "site_name": "saved.example", "url": url,
                              "created": now_iso(), "updated": now_iso(), "read_progress": 0, "is_archived": False,
                              "is_marked": False, "labels": data.get("labels", []), "has_article": True, "state": 0,
                              "word_count": 500}
            return self._send(202, {"status": 202, "message": "Link submited"},
                              headers={"Bookmark-Id": bid, "Location": f"/api/bookmarks/{bid}"})
        if p[:2] == ["api", "bookmarks"] and len(p) == 4 and p[3] == "annotations":
            if p[2] not in BOOKMARKS:
                return self._send(404, {"status": 404})
            for k in ("start_selector", "start_offset", "end_selector", "end_offset", "color"):
                if k not in data:
                    return self._send(422, {"status": 422, "missing": k})
            if FAIL["annotation"]:
                return self._send(FAIL["annotation"], {"status": FAIL["annotation"]})
            anns = ANNOTATIONS.setdefault(p[2], {})
            aid = f"an{len(anns) + 1}"
            anns[aid] = {"id": aid, **data}
            time.sleep(DELAY["annotation"])  # created, but the answer takes a while
            return self._send(201, anns[aid])
        self._send(404, {"status": 404})


if __name__ == "__main__":
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8765
    seed(int(sys.argv[2]) if len(sys.argv) > 2 else 120)
    class Server(ThreadingHTTPServer):
        def handle_error(self, request, client_address):
            if isinstance(sys.exc_info()[1], (BrokenPipeError, ConnectionResetError)):
                return  # a client killed mid-request (the interrupted-sync test)
            super().handle_error(request, client_address)
    Server(("127.0.0.1", port), H).serve_forever()
