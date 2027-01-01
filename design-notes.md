# Readeck for Kindle — design notes

How it works inside, for whoever changes it next. What it does, how to install and build it, and what's been tested on a real Kindle are in the [README](README.md); this file doesn't repeat them.

Target: Kindle Oasis, FW 5.16.3+ (hard-float → koxtoolchain `kindlehf`). Standalone KUAL app in C, rendering with FBInk.

## Runtime
- **Launcher** (`bin/readeck.sh`): detaches from KUAL, then pauses the stock UI. By default it SIGSTOPs the window manager, `awesome`, as KOReader does on FW 5.x. It doesn't pause the framework (`cvm`): powerd asks it before sleeping, so a stopped `cvm` makes the Kindle ignore the power button. It also stops the `statusbar` job (FW 5.16+ draws the clock over us otherwise) and records that in a file, so whichever launcher exits last restarts it, even across a Relaunch into a newer launcher. `framework_mode = stop` stops and restarts `lab126_gui` instead.
- **Input**: the touchscreen and page keys are grabbed. A device with `KEY_POWER` is never grabbed: grabbing it hides the power button from powerd. Sleep and wake come from `lipc-wait-event com.lab126.powerd`. The accelerometer (Oasis 3: `bma_interrupt`) is grabbed too: EV_ABS/ABS_PRESSURE carries an orientation code, measured on the device as 15 upright (page buttons on the right), 17 buttons at the bottom, 16 upside down, 18 buttons at the top. Without the grab, the paused stock UI's Xorg still reads it and turns and repaints its own toolbar (the search bar) over ours.
- **Touch events are queued**: one `read()` can hold several gestures' worth of events when the screen was busy repainting. `input_wait` returns one gesture at a time and keeps the rest, joins drags, and turns repeated taps from one read into a single tap.
- **While the sleep screen is up** (`A.asleep`) nothing else draws. A sync that ends then shows on waking.
- **Wi-Fi**: `app_wifi()` remembers if it was us who turned it on, and `app_wifi_done()` turns it off again (if that's the setting) on leaving Browse or the Server screen, after a sync, and at exit.
- **Rotation**: `gfx_set_turn()` asks FBInk for a quarter turn, reads back the rotation the driver reports, and tries the other quarters until the reported turn matches the one wanted (drivers number them differently). Touch mapping and the page-key order follow the reported turn. Fixed landscape keeps the original behaviour: portrait + 3 in the driver's numbering.
- **Fonts**: the interface is always DejaVu (Sans when that's the font choice, else Serif), plus DejaVu Sans Mono for code; Serif lacks ★☆✓⌫, so the UI draws those with the mono face. Article text (`TX_BODY`, set by the typesetter on everything but code) uses a separate FBInk font set: the chosen DejaVu face, "My fonts", or one of the Kindle's families from `/usr/java/lib/fonts`, loaded in place and never shipped. They stay out of the interface because they lack symbols it draws (none has ⇧⌫; Palatino, Baskerville and OpenDyslexic lack ▾★☆✓).
- **Runs vs boxes**: the layout adds up whole-pixel word widths, but an unjustified line is drawn one run (same-style words) at a time, each as one string at the font's exact sub-pixel advances. Left alone, a run ends a few pixels from where its boxes say and squeezes or widens the gap before the next run (an italic word, a link). So on lines with more than one run, the typesetter measures each run as drawn and moves what follows to match, spreading the boxes inside the run so highlights and taps stay under their words (`align_runs`). One-style lines need no extra measuring. The same rounding can still let a long line run a few pixels into the right margin.
- **Battery**: read through lipc, once a minute at most and after drawing, so the number can be a page old. After waking it's read first.

## Speed
- **The screen first**: a page turn draws and refreshes, and nothing else. What waits for the flash or another process (saving the library, reading the battery) is done by `idle_run` once nothing has happened for 1.5 s. Someone leafing through without a pause is saved every 15 s.
- **Saving without waiting**: `store_save_behind` forks, and the child writes its snapshot of the library. `store_save` waits for that child before it writes, so the two never overlap. Going to sleep, leaving the app and starting a sync still save there and then. A hard restart can lose the last second or two of page turns.
- **Letters are kept** (`glyph.c`): FBInk works out every letter's outline again each time it's drawn, which was most of the time of a page turn. We keep the shapes (up to 4 MB) and write to the 8-bit framebuffer directly. Measuring and placing follow `fbink_print_ot` exactly, and `make ui-test` checks that the two look the same pixel for pixel. Wrapped or centred boxes, line breaks and other framebuffers still go to FBInk. `RK_FBINK_TEXT=1` sends it everything.
- **Pictures are kept** as drawn (6 of them, up to 6 MB), and the next page's are decoded while the screen is idle. FBInk can only draw on the screen, so that's done there and what was under it is put back. The panel isn't asked to refresh, so it doesn't show.
- **A sync gives way**: its process and the curl it starts run at a lower CPU and disk priority, and its progress line is repainted once a second at most.
- **Only what changed**: a sync saves the library after every step, and `store_save` leaves the file alone when it would come out the same. Settings are saved when the screen is idle (the sign-in straight away), fonts are loaded again only when another one is picked, and dark pages or other page buttons don't lay the article out again. A letter typed redraws only its field, and a tap in Settings only the rows it changed. Those use the quick black-and-white refresh (`app_refresh_part`); once the screen is idle the same lines are refreshed again with greys, which smooths the letters.
- **Long words**: `split_long` cuts a word wider than the line by trying lengths that end on a whole character. Chinese and Japanese paragraphs are one such word. Up to v0.7.0 the search could stop moving inside a character, which froze the app.

## HTTP
- The device's curl does the HTTP, with its config on stdin: the token never appears in the process list. TLS and CA handling stay out of our binary.
- Each request writes to `<dest>.part` and renames it on success, so a failed download never replaces a good article. On Linux, curl gets `PR_SET_PDEATHSIG`: if we're killed mid-download, curl dies too instead of finishing into a file nobody owns. A sync also deletes leftover `*.part` files when it starts.
- Captured headers: `Total-Count` (paging), `Bookmark-Id` (saving a link) and `Date` (the server's clock, for `since`). Curl exit codes become plain-language errors.
- **The token goes only to the server's own origin** (scheme, host and port, parsed; an address that doesn't parse cleanly never matches). Requests with the token don't use curl's `-L`: `http_request` follows up to 5 redirects itself and drops the token when one leaves the origin. The exception is http on port 80 redirecting to https on 443 on the same host. Only GETs are followed to another origin.
- `http_unreachable()` separates "the server can't be reached" from "this one request died" (timeout, dropped connection).

## Library and locking
- `data/library.json` holds metadata and local state; articles are in `data/articles/<id>.html`, images in `data/img/<id>/`, highlights in `data/hl/<id>.json`. An article without highlights has no such file; a sync removes the empty ones older versions made.
- Saves are atomic (temp file, fsync, rename) and keep the previous copy as `library.json.bak`. An unreadable library (cut short by a hard restart) is set aside as `.bad` and the backup is loaded. If a save fails (disk full), the previous file goes back in place. `data/token` is written only when it changes, also atomically.
- **The article on screen** is named in `data/.open`. A sync leaves its files alone, and keeps it for one more sync if it was archived elsewhere (`archive_sent`). If it was deleted in Readeck, its files go when it's closed.
- **One writer at a time**: `store_lock()` takes `flock` on `data/.lock`. The app holds it for its whole run. `rk-cli` (KUAL "Sync in background", the background-sync helper) takes it for each command: `sync` skips if it can't (`rc=-3 busy`), other commands wait up to 30 s. The app waits for a running `rk-cli` sync at startup (up to 10 min, with a message) rather than load a library that's about to be replaced. The app's own background sync is a forked child, so it shares the app's lock.
- **Highlight files have their own short lock**, `data/hl/.lock`, because the reader and the sync child both write them. Each highlight has a local `key`, and every change is applied to the file on disk by key (`hl_put`, `hl_settle`) instead of writing back a copy held in memory. Files from older versions get keys when they're read. The reader reloads its copy when a background sync ends.
- **Owner**: `library.json` records the server and account it belongs to (`owner_server`, `owner_account`). Before anything is pushed or pulled, `check_library` compares them. If only the address or the name changed, it asks the server for up to 50 of our article ids: if they're there, it's the same Readeck and the library is kept. Otherwise the library is reset and pulled in full, unless it has unsent changes: then the sync refuses (`rc=-2`) until the switch is confirmed on the Server screen. Libraries from older versions are adopted the same way.

## Sync
1. push: progress, archive, favourite, labels, highlights;
2. collection (optional): read the chosen Readeck collection's filters and list its members;
3. pull:
   - incremental via `GET /api/bookmarks/sync?since=` (updates fetched by id in chunks of 50, deletes applied). `since` is the server's own time (its `Date` header) less 2 minutes, so a wrong Kindle clock doesn't miss changes;
   - full pull of all unarchived metadata when there's no `since`, the server lacks the route (404/405 → remembered), the route failed this once (any other error, not remembered), or the last full pull is over 7 days old;
4. rule: keep = rule pick (from the collection's members if one is set) ∪ pinned ∪ in progress ∪ pending changes, minus anything excluded by hand;
5. fetch: HTML, images and annotations.
   - Ten articles at a time through `POST /api/bookmarks/sync` with `with_html` and `with_resources`, a multipart answer saved to `data/articles/batch` and split by `each_part`. An empty `resource_prefix` keeps the image addresses the same as in `GET …/article`, so both ways give the same file names. A part that's cut off or empty doesn't count; what's missing is asked for by itself. The HTML there has bare `<rd-annotation>` tags, so only articles that have one are asked for their highlights. An HTTP error (older Readeck), or two bad batches, switches to one request per article for the rest of that sync.
   - A dropped connection fails only that article. After 3 in a row the sync asks `/api/info` whether the server is still there and stops if it isn't; after 10 in one sync the rest wait for the next. Articles that failed last time go last.
   - Highlights of articles that changed in Readeck are marked `hl_stale` until they've been fetched, so a failure is made up at the next sync.
   - Missing images are counted per article (`images_done`, `image_tries`) and retried for 10 syncs, or 3 if every one was a 4xx.

- Local changes win over older server values.
- A highlight is saved as sent as soon as Readeck accepts it, so a sync that dies later doesn't send it twice. An archived article with an unsent highlight is archived in Readeck but kept here (`archive_sent`) until the highlight goes. A bookmark deleted in Readeck is still dropped, with its highlights.
- Sync on open runs only if the last sync is older than `sync_open_after_min` (default 60). Sync on wake (`app_sync_auto`) uses the same rule, after the page is redrawn. When it can't reach the server it leaves a status note, no banner, and the next try on wake waits for `sync_open_after_min` or 15 minutes, whichever is longer.
- Re-download (`sync_fetch_one` with `refresh`) replaces the article only once the new copy has arrived, and removes images it no longer uses.
- **In the app**, a full sync runs in a forked child with a copy of the library. The child saves `library.sync.json` and reports progress down a pipe. The parent then loads that, re-applies whatever the reader changed meanwhile (field by field, compared against a snapshot taken at fork), and swaps it in.

## Typesetting
- Our own, on top of FBInk.
- Words are measured with `compute_only` and cached.
- Greedy line breaking, justification, line spacing, 1–2 columns, keep-with-next for headings.
- Every word's box is stored for hit-testing.
- **Tables** (`layout_table`): the parser marks each block with its table, row, column and span (`cell_info`). Column widths lie between the longest word and the longest line. Every row is laid out by itself first, then placed whole, so a row never breaks over a page. A table that doesn't fit, has a row taller than a page, or has only one row or column is set cell by cell. A table holding another table is taken for page layout: only the inner one counts.
- **Formulas**: MathML becomes text while it's parsed (`math_*` in `html.c`). Superscripts and subscripts use the Unicode characters where all of it has them, else `^(…)` and `_(…)`. That goes for `<sup>` and `<sub>` too, except that words (1st) stay as they are. These runs are `S_MATH` and drawn in the interface font (DejaVu), because a reading font may lack the characters. Text we add takes the DOM offset of what it stands next to.
- **No WebP**: Readeck converts WebP to JPEG or PNG when it saves a page (`internal/bookmarks/archive.go`), so an article never has any.
- Text is drawn a run per line, or word by word when justified.

## Links in articles
- A run of text on a link carries the link's number in `doc.links`; only http and https addresses count. A tap has to be on the word itself, since a tap anywhere else turns the page.
- Tapped links wait in `data/links` (one on each line, changed under the short lock) and are sent first in a sync. 400 and 422 drop the link and say so; anything else keeps it for next time. They count as unsent changes, so switching server asks first.

## Notes on an article
- `note` is a bookmark field since Readeck 0.23. `server_notes` is set once an answer has the field; without it the app doesn't offer notes, since an older server would ignore them without a word.
- A changed note keeps what Readeck had (`note_base`). Before sending it, push reads the bookmark: if the note there is neither that nor ours, both are kept, theirs first.

## Bookmarked pictures
- Readeck has no article for a bookmark of type `photo`. `apply_remote` keeps the picture's address and description, and `picture_article` writes a small page with them, so everything else treats it as an article. These aren't asked for in batches: the answer has no text for them.
- `rule_key` ends in a number to raise when `apply_remote` starts keeping something new. The next sync then reads every bookmark again once.

## Dictionary
- `dict.c` reads StarDict files directly, with its own small inflate for `.dict.dz`, so there's no new library to ship. An index is read from start to end for each word; not measured on a Kindle yet.
- The best form of the word that a dictionary has wins: the word itself, then without its English ending. A `.syn` file covers other languages' forms.
- What it finds becomes a `doc` laid out by the typesetter, so HTML and XDXF entries keep their bold and italics. Sounds and pictures are left out.

## Search on the Kindle
- `search.c` has no index: it parses every downloaded article (`html_to_doc`) and looks for the words in folded text (lower case, no accents, raised and lowered digits as digits). An article has to have every word, anywhere in its text, title, site, address, authors, labels or notes. `fold` keeps where each byte came from, for the snippet and to find the page.
- Not measured on a Kindle yet. The time grows with the number of articles.

## Highlights
- Stored with Readeck selectors. The HTML parser keeps the element path (`section/p[7]`) and the DOM text offset (UTF-16 units) for each byte, so a selection maps to `start_selector`/`start_offset`.
- Matching treats `p` and `p[1]` as equal.
- Soft hyphens and zero-width characters aren't drawn but still count in the offset. List markers are drawn but don't count. A collapsed space has the offset of the first whitespace character, so a highlight ends with its last word.
- Colours are yellow/red/blue/green as grey patterns, plus "Line" (Readeck's `none`), which is drawn as an underline only.

## Sign-in and the phone setup page
- OAuth device flow, all with JSON bodies, as harbour-readeck does:
  - `POST /api/oauth/client` (grant type `device_code`);
  - `POST /api/oauth/device` (scope `bookmarks:read bookmarks:write profile:read`);
  - poll `POST /api/oauth/token` until 201.
- The API-token fallback is checked against `/api/profile`. The token is in `data/token` (0600).
- The phone setup page (`:8080`, only while the Server screen is open) requires the 4-digit code shown on the Kindle; a wrong code gets 403 and changes nothing. It serves one connection at a time, reading whatever has arrived each time the socket is readable, so a slow or idle phone never holds up the screen. A connection that hasn't sent its request within 5 s is dropped.

## Settings
- `config.ini` (optional) plus `data/settings.json`, which the app writes and which wins.
- The pages are made of rows (`form_*` in `screens_settings.c`): a label, and its choices in one column. A row that doesn't apply says why instead of going away, so nothing moves. Each row keeps a checksum of what it showed, and `form_redraw` refreshes only the rows whose checksum changed.
- The reading rows come from `reading_row`/`reading_set`, which the **Aa Text** sheet uses too.

## Updates
- **Check for update** reads the repo's latest GitHub release. It only installs a newer version (numeric compare; "dev" builds take any release). It needs both `readeck-kindle.zip` and `readeck-kindle.sha256`, and installs only if the SHA-256 matches. The checksum file's name mustn't contain ".zip": v0.5.0 and older install the last asset whose name does.
- `bin/apply-update.sh` unpacks to a staging folder and checks it's a Readeck build. It copies the current version to `.previous/` and removes files the new version doesn't ship, then copies the new one in. `data/`, `config.ini` and `fonts/own/` are never touched. The running binary and launcher are staged as `*.new`, which the launcher swaps in on exit or on **Relaunch**. If the copy fails, `.previous/` is put back; if making `.previous/` fails, it's removed and nothing is installed.
- KUAL **Undo last update** (`bin/rollback.sh`) restores `.previous/`. It runs from a copy in `/tmp`, because it replaces itself.

## Background sync (experimental)
- `bin/scheduler.sh` asks powerd to wake the Kindle at the next slot (nightly 03:00, or every 6 h) with `rtcWakeup`. On that wake it turns Wi-Fi on, runs `rk-cli sync` and turns Wi-Fi off again. It skips while the app is open.
- **Kept awake** (`bin/awake.sh`, also used by the KUAL "Sync in background"): a wake by `rtcWakeup` goes back to sleep within a minute or so. `preventScreenSaver 1` holds powerd in Active, and `deferSuspend` is repeated every 3 s because powerd only listens to it in "Ready to Suspend". The loop ends by itself if the script it works for is killed. In the app, sync progress resets the idle timer instead (`dev_poke_idle`).
- **A failed sync** is tried again after 10, 30 and 60 minutes, if that's before the next slot. "The library is in use" (exit 3) isn't a failure.
- The launcher starts it when the app exits. While it's switched on, `bin/bootjob.sh` also installs `/etc/upstart/readeck-sync.conf` (`start on started lab126_gui`), which starts it at boot. The helper is the job's main process (`exec`): upstart (0.6.6 on FW 5.17) kills whatever a finished task leaves running. Installing remounts the root filesystem read-write for the one file (`mntroot rw`/`ro`). Switching background sync Off removes the job. The job checks that the extension and the setting are still there, so a leftover job after deleting the extension does nothing.

## Readeck API used
- `GET /api/info`, `GET /api/profile`
- `GET /api/bookmarks?is_archived=&is_marked=&labels=&sort=±created&limit=&offset=&id=…&search=` (plus collection filter keys)
- `POST /api/bookmarks {url}` → 202 with `Bookmark-Id`; the bookmark's `state` is 2 while Readeck is still fetching it
- `GET /api/bookmarks/sync?since=ISO` → `[{id, time, type: update|delete}]`
- `GET /api/bookmarks/collections`, `GET /api/bookmarks/collections/{id}`. Filter fields (search, title, author, site, type, labels, is_marked, is_archived, range_start, range_end, read_status) are passed on to the list query, whether at the top level or under `filters`.
- `GET/PATCH /api/bookmarks/{id}`; PATCH fields: `read_progress`, `is_archived`, `is_marked`, `add_labels`, `remove_labels`
- `GET /api/bookmarks/{id}/article`; images come from the article's `<img src>`
- `GET/POST /api/bookmarks/{id}/annotations`, `PATCH/DELETE /api/bookmarks/{id}/annotations/{aid}`

## Testing
- `make test`: sync scenarios against `tools/mock_readeck.py`, under ASan/UBSan. They cover:
  - rules, pinning and exclusion;
  - two-way state and highlights;
  - offline queueing and conflicts;
  - incremental sync and its fallback;
  - collections, OAuth and bad tokens;
  - a broken `library.json`;
  - the library lock;
  - a sync killed halfway;
  - passing server errors, long ids, clocks that disagree, a library that can't be saved, and the article on screen;
  - the token staying on the server's origin, redirects included;
  - an article whose connection drops, and images that fail and come back;
  - highlights made during a sync, and ones Readeck refuses;
  - another server or account, and the same one at a new address;
  - re-downloading, with the server up and down;
  - saving links and searching;
  - the updater and undo scripts;
  - the boot-job script.
- `make real-test`: the main scenarios against a real Readeck in Docker (`tools/test_readeck.sh`). It covers saving links, a first sync with images, pushing every kind of change (highlight included), incremental pull, server deletes, a collection as the source, and OAuth approved through Readeck's own web page. CI runs it on every push and weekly against the latest image.
- `make ui-test`: first `tools/text_test.sh` compares our text with FBInk's. Then the real app on a fake 1264×1680 framebuffer (`tools/fakefb.c`, an LD_PRELOAD shim), driven by `RK_SCRIPT`, with screenshots in `build/shots/`.

## Ideas not started
- Picture bookmarks.
- Searching the library on the Kindle (offline).
