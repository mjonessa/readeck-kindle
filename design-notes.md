# Readeck Kindle Native — design notes (v0.3 built, 2026-11-28)

Target: Kindle Oasis, FW 5.16.3+ (hard-float → koxtoolchain `kindlehf`). Standalone KUAL app in C (~8,400 lines), rendering with FBInk.

UX mockups (Design canvas, 17 screens): https://claude.ai/artifact/8HwSugfxHurGuxqh4D4ig5

## Architecture
- **Runtime:** standalone KUAL app. The stock UI is paused by SIGSTOPping its window manager, `awesome` (`framework_mode=pause`, as KOReader does on FW 5.x; stopping `cvm` instead makes powerd ignore the power button), or `stop`/`start lab126_gui` as a fallback.
- **HTTP:** fork/exec the device's curl, with config on stdin. It captures the `Total-Count` header and turns curl exit codes into plain-language errors.
- **Sync:**
  1. push: progress, archive, favourite, labels, highlights;
  2. collection (optional): read the chosen Readeck collection's filters and list its members;
  3. pull:
     - incremental via `GET /api/bookmarks/sync?since=` (updates fetched by id in chunks of 50, deletes applied);
     - full pull of all unarchived metadata when there's no `since`, the server lacks the route (404/405 → remembered), or the last full pull is over 7 days old;
  4. rule: keep = rule pick (from the collection's members if one is set) ∪ pinned ∪ in progress ∪ pending changes, minus anything excluded by hand;
  5. fetch: HTML, images and annotations.
  - Local changes win over older server values.
  - Sync on open runs only if the last sync is older than `sync_open_after_min` (default 60).
- **Typesetting:** our own, on top of FBInk.
  - Words are measured with `compute_only` and cached.
  - Greedy line breaking, justification, line spacing, 1–2 columns, keep-with-next for headings.
  - Every word's box is stored for hit-testing.
  - Text is drawn a run per line, or word by word when justified.
- **Highlights:** stored with Readeck selectors.
  - The HTML parser keeps the element path (`section/p[7]`) and the DOM text offset (UTF-16 units) for each byte, so selections map to `start_selector`/`start_offset`.
  - Matching treats `p` and `p[1]` as equal.
  - Colours are yellow/red/blue/green as grey patterns, plus "Line" (Readeck's `none`), which is drawn as an underline only.
- **Auth:** OAuth device flow, all with JSON bodies, as harbour-readeck does:
  - `POST /api/oauth/client` (grant type `device_code`);
  - `POST /api/oauth/device` (scope `bookmarks:read bookmarks:write profile:read`);
  - poll `POST /api/oauth/token` until 201.
  - API-token fallback is checked against `/api/profile`.
  - The phone setup page (:8080) requires a 4-digit PIN shown on the Kindle; a wrong PIN gets 403 and changes nothing.
- **Settings:** `config.ini` (optional) plus `data/settings.json`, which the app writes and which wins. The token is in `data/token` (0600).
- **Fonts:** DejaVu Serif and Sans, plus DejaVu Sans Mono for code. The Serif face lacks ★☆✓⌫, so the UI draws those with the mono face.
- **Battery:** read through lipc, cached for 60 s and refreshed on wake.

## Readeck API used
- `GET /api/info`, `GET /api/profile`
- `GET /api/bookmarks?is_archived=&is_marked=&labels=&sort=±created&limit=&offset=&id=…&search=` (plus collection filter keys)
- `GET /api/bookmarks/sync?since=ISO` → `[{id, time, type: update|delete}]` (behaviour taken from the Android client)
- `GET /api/bookmarks/collections`, `GET /api/bookmarks/collections/{id}`. Filter fields (search, title, author, site, type, labels, is_marked, is_archived, range_start, range_end, read_status) are passed on to the list query, whether at the top level or under `filters`.
- `GET/PATCH /api/bookmarks/{id}`; PATCH fields: `read_progress`, `is_archived`, `is_marked`, `add_labels`, `remove_labels`
- `GET /api/bookmarks/{id}/article`; images come from the article's `<img src>`
- `GET/POST /api/bookmarks/{id}/annotations`, `PATCH/DELETE /api/bookmarks/{id}/annotations/{aid}`

## Testing
- `make test`: 16 sync scenarios against a Python mock, under ASan/UBSan:
  - rules (newest, oldest, random reshuffle, favourites, label);
  - pinning and exclusion;
  - progress, archive, favourites and labels;
  - offline queueing and conflicts;
  - highlights push, pull and delete;
  - Browse "Get" of an archived article;
  - OAuth;
  - a bad token;
  - incremental sync (no re-listing), fallback when the sync route is missing, and collections.
- `make ui-test`: the real app on a fake 1264×1680 framebuffer (`tools/fakefb.c`, an LD_PRELOAD shim), driven by `RK_SCRIPT`. It takes 20 screenshots, and checks that:
  - a highlight reaches the server;
  - the approval sign-in stores a token;
  - the phone setup page rejects a wrong PIN and accepts the right one;
  - a collection pick is saved.

## Still needs a real device
- Touch mapping (landscape especially) and page-key codes.
- Framework pause/resume and the "where I came from" exit.
- Power events and the sleep screen.
- lipc names: `flIntensity`, `currentAmberLevel`, `battLevel`, `rtcWakeup`.
- Hardware night mode.
- `iptables` for port 8080.
- Background sync is experimental.
- Collections and `/api/bookmarks/sync` are only tested against the mock, not a real Readeck.

## Next ideas (not started)
- Test against a real Readeck server in Docker.
- Search in Browse, saving links, picture bookmarks.
- Auto-rotate (the accelerometer isn't read).
