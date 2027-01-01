# Readeck for Kindle

A native [Readeck](https://readeck.org) client for jailbroken Kindles, built for the Oasis on FW 5.16.3+. It's a standalone KUAL app in C that draws straight to the e-ink screen with [FBInk](https://github.com/NiLuJe/FBInk). It doesn't use KOReader or the browser.

Tested on a Kindle Oasis 3 (2019) on FW 5.17.1. Other Kindles on FW 5.16.3+ should work, but haven't been tried: see [What's been tested](#whats-been-tested).

## What it does

### Sync
- **Collections**: pick one of your Readeck collections (saved searches) as the source. Its filters decide what's eligible, and you edit them in Readeck. Pick, how many and reshuffle still apply.
- **In the background**: a sync never blocks the app. Keep reading, turning pages and highlighting while it runs; progress shows in the library's status line. Anything you change meanwhile is kept when the sync finishes.
- **One writer at a time**: the app and the background-sync helper never write the library at the same time. A background sync skips while Readeck is open, and opening Readeck mid-sync waits for that sync to finish ("Waiting for the background sync to finish…").
- **Incremental sync**: after the first full sync, the app asks Readeck only for what changed (`/api/bookmarks/sync`). It falls back to a full pull on servers without that route, and does a full pull at least weekly.
- **Sync rule** — decides what's kept on the Kindle out of your whole library:
  - newest, oldest or random *N*, or all (up to a limit you set, 300 to start with);
  - from unread, unread + in progress, or all unarchived;
  - optionally only one label, or only favourites;
  - for random: reshuffle every sync, daily or never.
- **Always kept**, whatever the rule says:
  - articles you pinned (from Browse or the article actions);
  - articles you've started;
  - anything with changes that haven't been sent yet.
- **Removing an article** from the Kindle by hand keeps it off: sync won't bring it back.
- **Two-way sync**: reading progress, read/archived, favourites, labels, and highlights (Readeck annotations, with colours and notes). If Readeck refuses a highlight, the article stays on the Kindle, even once archived, until the highlight is sent or you remove it.
- **Offline**: changes are queued and sent at the next sync. A change made on the Kindle wins over the older server value.
- **One bad article doesn't fail the sync**: if Readeck (or a proxy in front of it) won't send an article, the library's status line says "· N not downloaded" and it's retried next sync. See [Troubleshooting](#troubleshooting).
- **A dropped connection doesn't fail the sync either**: the other articles still download, and the one that failed is retried next sync. The sync only stops if the server really can't be reached.
- **On wake**: if the last sync is older than the "Sync on open" time, Readeck syncs in the background when the Kindle wakes. If there's no connection it just says "offline" in the library's status line, and waits at least 15 minutes before it tries on a wake again.
- **Articles come in batches** of 10 with their images (Readeck 0.20 or newer), so a first sync doesn't need a request for each article and image. What a batch lacks is asked for by itself.
- **Images** are downloaded with the text (optional). Ones that fail are retried at later syncs ("images missing in N" in the status line), and Readeck stops trying after 10 syncs, or 3 if the server says they don't exist. Re-downloading the article tries again.
- **Changing server or account** starts a fresh library. If some changes haven't been sent yet, Readeck asks first: keep the old server, or switch and lose them. Signing in again to the same account keeps everything, and so does a new address for the same Readeck.
- **Updated articles**: if Readeck re-extracts an article, it gets an "updated in Readeck" badge and can be re-downloaded without losing your place. The old copy stays until the new one has arrived.

### Reading
- **Own typesetter**, which handles:
  - inline bold, italic, links and code;
  - code blocks in DejaVu Sans Mono;
  - images with captions;
  - justified text;
  - line spacing and margins;
  - **fonts**: DejaVu Serif or Sans, your own (`fonts/own/`), or the Kindle's own reading fonts (Bookerly, Caecilia, Palatino, Baskerville, Helvetica, Futura, Amazon Ember, OpenDyslexic) under Text → Font → More. The Kindle's fonts are loaded from the device (`/usr/java/lib/fonts`), never copied or shipped. The font is for article text; menus and buttons stay in DejaVu, which has every symbol they use;
  - dark theme;
  - landscape with one or two columns;
  - **auto-rotate** (Text → Orientation → Auto): follows the Oasis's accelerometer, including upside down for the other hand;
  - swappable page-button direction (set for portrait; in landscape the buttons keep that order on the turned device).
- **Reader menu**: Library, Contents (headings and highlights, plus go to 0/25/50/75 %/end), Text, Light, Finish, Archive, and a page slider.
- **Highlights**: hold a word and drag to select, pick one of Readeck's colours (four grey patterns, plus "Line" for Readeck's transparent highlight) and optionally add a note. Tap a highlight to change or remove it.
- **Light**: brightness and warmth (warmth only on Oasis models with an amber light), Off/Daytime/Bedtime presets.
- **End-of-article screen**:
  - mark read + archive (the default; page-forward again takes it), mark read and keep (pins it, so it stays on the Kindle), or leave as is (keeps your place, still in progress);
  - favourite;
  - back to the last page;
  - "Archive & read next".
  - It can be switched off, in which case the default action happens straight away.
- **Clock and battery** in the reader footer and the library header. The footer also shows the page, how far you are and about how many minutes are left, at the 200 words a minute the library uses.
- **Search** in the library looks through the articles on the Kindle: titles, text, sites, authors, labels and your notes, on highlights and on whole articles. It needs no Wi-Fi, and case and accents don't matter. Open a result, then Contents, to see every place it's in; **Find** there works in any article.
- **Author and publication date** are shown under the title with the site, when Readeck knows them.
- **A note on the whole article** (Readeck 0.23 or newer): Contents → Highlights, or hold the article in the library. If it was changed in Readeck as well before the next sync, both texts are kept.
- **Bookmarked pictures** come down too, with Readeck's description as the caption, and even when images in articles are switched off. They can't be highlighted. Videos stay in Readeck.
- **Dictionary**: hold a word, then **Look up**. It uses StarDict dictionaries, which you add yourself: copy each one's `.ifo`, `.idx`, `.dict` or `.dict.dz` (and `.syn`) files into `readeck/data/dict/`. Dictionaries you installed for KOReader (`koreader/data/dict/`) are found as well, and `dict_dir` in config.ini adds another folder. The Kindle's own dictionaries are in Amazon's format, which Readeck can't read.
- **Links** are underlined. Tap one to save that page to Readeck: it goes up with the next sync, so it works without Wi-Fi, and the article comes down pinned once Readeck has fetched it. If the linked article is on the Kindle already, you can open it instead.
- **Tables** are laid out in columns, with the header repeated on the next page. One that's too wide for the page is shown cell by cell.
- **Formulas** (MathML, which Readeck 0.21.4 and newer keep) read as a line of text: `x = (−b ± √(b² − 4ac))/(2a)`.
- **Sleep screen** showing the current article and your progress. The app redraws on wake, and taps keep the Kindle's idle timer from sending it to sleep mid-article.

### Library and Browse
- **Filters**: All, In progress, Pinned, plus a Labels view (Favourites and each label, with on-Kindle / on-server counts).
- **Sort** (remembered): date added, reading time, progress, site, title, shuffle.
- Long titles wrap to two lines and end in "…" at a word.
- **Article actions** (hold an article in the library): open, favourite, mark read/unread, pin, labels, re-download, archive, remove from Kindle.
- **Browse server**, live over Wi-Fi:
  - Reading list / Archived / All;
  - newest or oldest first, label and favourites filters;
  - **Search** your whole Readeck (titles, text, sites, labels);
  - **Get** pins one article to the Kindle; **Get whole page** pins the whole page, and says how many downloaded and how many didn't;
  - **Save a link**: type a web address and Readeck saves it; once Readeck has fetched the page, the Kindle downloads and pins it (if Readeck is still busy, the next sync brings it down).

### Device and setup
- **Server setup inside the app**:
  - type the address on the on-screen keyboard;
  - sign in by approving the Kindle in Readeck, by scanning a QR code or entering a short code on your phone (Readeck 0.21+);
  - or use an API token;
  - or fill in both from your phone at `http://<kindle-ip>:8080` while the Server screen is open (it asks for the 4-digit code shown on the Kindle).
- **Settings** is a menu that shows what's set now, with a page for each subject:
  - **Articles to keep**: where articles are chosen from, how many, and whether images come along, with a count of what that keeps;
  - **Syncing**: on open, on exit, while the Kindle sleeps, and Wi-Fi;
  - **Reading**: text, page and what happens at the end of an article (the text and page settings are also under **Aa Text** in an article);
  - **This Kindle**: storage, where Exit goes, updates and the log;
  - **Server**: what you're signed in to, signing out, or changing it.
- A few of those in more detail:
  - storage shows text vs images, with clear images / clear all (each asks for a second tap);
  - background sync while the Kindle sleeps (experimental). The Kindle is kept awake until the sync is done, and a sync that fails is tried again after 10, 30 and 60 minutes. Switching it on also starts the helper whenever the Kindle boots (an upstart job, `/etc/upstart/readeck-sync.conf`); switching it Off removes that job;
  - Wi-Fi off after a sync, or after leaving Browse, if Readeck was what turned it on;
  - where Exit takes you;
  - **Check for update**: installs the latest [GitHub release](https://github.com/mjonessa/readeck-kindle/releases) over Wi-Fi, keeping your library and settings. Once it's installed the button becomes **Relaunch**, which restarts Readeck on the new version. Release builds check the repo they were built from; `update_repo` in config.ini overrides it.
    - it only installs a newer version, and only if the zip matches the release's `readeck-kindle.sha256`;
    - files the new version no longer ships are removed, and if copying fails halfway the previous version is put back;
    - the version it replaced is kept: **KUAL → Readeck → Undo last update** goes back to it.
- **Errors** are shown on screen in plain words, with Retry, Details (the log) and Dismiss.

## Install

You need a jailbroken Kindle on FW 5.16.3+ with KUAL (see [Kindle Modding](https://kindlemodding.org/)).

1. Download `readeck-kindle.zip` from the [latest release](https://github.com/mjonessa/readeck-kindle/releases/latest) (or build it, see below).
2. Unzip into `/mnt/us/extensions/` over USB, so you have `extensions/readeck/`. No cable? See [Installing without USB](#installing-without-usb).
3. KUAL → Readeck → **Open Readeck**. The first launch opens the Server screen.
4. Optional: KUAL → Readeck → **Add to library** puts a "Readeck" item in the Kindle library, so you can open the app without going through KUAL. It's a scriptlet (`documents/Readeck.sh`), so it needs the jailbreak hotfix's scriptlet support. **Remove from library** takes it away again.

To update later: **Settings → This Kindle → Check for update**, then **Relaunch**. (Coming from v0.4.4 or older, which have no Relaunch button, Exit and reopen once instead.)

`config.ini` is optional: see `config.ini.example`. Settings changed in the app are kept in `data/settings.json` and win over `config.ini`. The token lives in `data/token` (mode 0600). Your library is `data/library.json`; each save keeps the previous copy as `library.json.bak`.

### Installing without USB

If the Kindle has Wi-Fi and kterm, serve the zip from a computer on the same network and fetch it on the Kindle:

```sh
# on the computer, in the folder with readeck-kindle.zip
python3 -m http.server 8000
```

```sh
# in kterm on the Kindle (use the computer's IP)
cd /mnt/us/extensions && wget http://192.168.1.10:8000/readeck-kindle.zip && unzip -o readeck-kindle.zip && rm readeck-kindle.zip
```

## Build

You need [koxtoolchain](https://github.com/koreader/koxtoolchain)'s `kindlehf` toolchain on your `PATH` (FW 5.16.3+ is hard-float).

```sh
make dist      # fetches FBInk, cross-compiles, writes dist/readeck-kindle.zip
make test      # sync scenarios against tools/mock_readeck.py (ASan/UBSan), plus the updater and boot-job scripts
make real-test # the main sync scenarios against a real Readeck in Docker (READECK_IMAGE=... for another version)
make ui-test   # Linux only: checks our text against FBInk's, then runs the real app on a fake Oasis framebuffer (LD_PRELOAD shim), scripted taps,
               # checks highlights/sign-in/phone setup end to end, screenshots in build/shots/
make host      # desktop build of everything
```

`.github/workflows/build.yml` runs the tests and builds the zip on GitHub Actions. It also runs `make real-test` against the latest Readeck image on every push and weekly, so a Readeck release that changes the API shows up before it reaches a Kindle.
Pushing a `v*` tag (e.g. `git tag v0.4.6 && git push origin v0.4.6`) also publishes a GitHub release with the zip and its `readeck-kindle.sha256`, which **Settings → This Kindle → Check for update** installs. (The checksum file's name mustn't contain ".zip": v0.5.0 and older take any asset with ".zip" in its name for the zip.) Release builds get their version from the tag (`RK_VERSION`); other builds report "dev".

### How the host tests work

- `tools/fakefb.c` is an `LD_PRELOAD` shim. It gives FBInk a 1264×1680, 8-bit framebuffer in memory, so the real rendering code runs on a desktop and can be screenshotted.
- `RK_SCRIPT=file` replays taps, holds, drags, swipes, page keys and sleep/wake instead of reading the touchscreen.
- `RK_FAKE_DEVICE=1` stands in for battery, light and network status; the script's `turn 0-3` stands in for the accelerometer.
- Scripted runs wait for each background sync to finish, so they stay deterministic.

## Layout

```
src/json.*        JSON parser/writer          src/typeset.*     line layout, justify, columns, hit-testing
src/http.*        curl subprocess (TLS-free)  src/gfx.*         FBInk drawing, fonts, images, refresh, rotation
src/api.*         Readeck API + OAuth device  src/input.*       touch gestures, page keys, power events, scripts
src/store.*       library + highlights        src/device.*      lipc: Wi-Fi, battery, light, RTC, firewall
src/sync.*        push / pull / rule / fetch  src/setupd.*      phone setup web page
src/html.*        HTML -> styled blocks       src/ui.*          widgets, hit boxes, QR codes
src/config.*      config.ini + settings.json  src/screens_*.c   every screen; src/main.c event loop
src/sha256.*      update checksums             src/glyph.*       fast text: keeps letter shapes
kual/readeck/     KUAL extension: launcher, background-sync helper and boot job, updater/undo, fonts, config example
tools/            CLI, mock Readeck, fake framebuffer, tests (mock, real Readeck, UI)
```

## What's been tested

On a **Kindle Oasis 3 (2019), FW 5.17.1**:

- touch, in portrait and landscape, and the page buttons (keys 104/109) in both;
- pausing the stock UI while Readeck runs and restoring it on exit. On FW 5.x Readeck pauses the window manager (`awesome`) and stops the `statusbar` job, as KOReader does; pausing the framework (`cvm`) instead makes the Kindle ignore the power button;
- the power button, the sleep screen and waking up;
- battery level in the headers;
- light and warmth (`flIntensity`, `currentAmberLevel`) and hardware dark mode;
- the phone setup page on port 8080;
- Exit to Kindle home, including when Readeck was opened from the library shortcut;
- sync (full, incremental and in the background), sign-in, and in-app updates;
- the Kindle's own fonts (Bookerly) for article text;
- auto-rotate in all four positions, with taps and page buttons following (the motion sensor is grabbed, so the paused stock UI no longer turns its own toolbar over Readeck);
- the library lock (a background sync skips while Readeck is open);
- the boot job for background sync: installed and removed with the root filesystem left read-only, and upstart keeps the helper running;
- installing a build with `apply-update.sh` (stale files removed, data kept) and **Undo last update** back to v0.5.0.

Not tried on a real Kindle yet:

- sync on wake, with Wi-Fi reconnecting and with Wi-Fi off;
- Wi-Fi going off again after Browse, a saved link, or KUAL's "Sync in background";
- a sync that finishes while the sleep screen is up (it no longer draws over it);
- touch events that arrive together while the screen repaints (tested on the desktop);
- the warning when you change server with unsent changes;
- images that redirect to another address, with the Kindle's own curl;
- background sync while the Kindle sleeps (`rtcWakeup`), which is experimental, and the boot job across an actual reboot;
- the in-app download path with the checksum (needs a release that has `readeck-kindle.sha256`);
- Search and Save a link in Browse (tested against a real Readeck, not from the Kindle);
- the phone setup page with an idle connection (tested on the desktop);
- auto-rotate on other models: the codes were measured on an Oasis 3; the log shows each one as "accelerometer code N -> turn T";
- "Where I came from" as the Exit target;
- other models, including the 191/193 page-key codes.

If something misbehaves, check `/tmp/readeck-kindle.log` (or KUAL → Readeck → Show last log). `RK_TOUCH_LOG=1` logs where every touch lands, for checking touch on a new model.

## Troubleshooting

- **"unsent changes in N articles for …"**: Readeck now points at another server or account, for example after editing `config.ini`, and won't sync until you choose. Go back to the old server to send the changes, or sign in to the new one under Settings → Server → **Change server or sign in again** and confirm the switch.
- **"N not downloaded" in the library, every sync**: Readeck or a proxy in front of it refused those articles; the log shows each one with its HTTP code. An instant `HTTP 502` from nginx on long, link-heavy articles is usually nginx's response header buffer being too small for Readeck's headers (nginx logs "upstream sent too big header"). Raising it in the Readeck `location` block fixes it:
  ```nginx
  proxy_buffer_size 32k;
  proxy_buffers 8 32k;
  proxy_busy_buffers_size 64k;
  ```
- **"Waiting for the background sync to finish…" when opening Readeck**: the background-sync helper is mid-sync. It finishes on its own (it has network timeouts); Readeck opens as soon as it's done.
- **An update went wrong**: KUAL → Readeck → **Undo last update** puts the previous version back (your library and settings stay).
- **"library.json unreadable" in the log**: the file was cut short, typically by a hard restart. Readeck keeps it as `data/library.json.bad` and loads `library.json.bak` instead.

## Licence

GPL-3.0-or-later; FBInk is statically linked. The bundled DejaVu fonts are under their own licence (see `kual/readeck/fonts/LICENSE-DejaVu.txt`), and the QR code generator is MIT (`third_party/qrcodegen`). The library icon (`kual/readeck/icon.png`) is the Readeck logo, © 2021 Olivier Meunier, AGPL-3.0-only, rendered in greyscale from Readeck's `web/media/logo-square.svg`.
