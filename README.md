# Readeck for Kindle

A native [Readeck](https://readeck.org) client for jailbroken Kindles, built for the Oasis on FW 5.16.3+. It's a standalone KUAL app in C that draws straight to the e-ink screen with [FBInk](https://github.com/NiLuJe/FBInk). It doesn't use KOReader or the browser.

Tested on a Kindle Oasis 3 (2019) on FW 5.17.1. Other Kindles on FW 5.16.3+ should work, but haven't been tried: see [What's been tested](#whats-been-tested).

## What it does

### Sync
- **Collections**: pick one of your Readeck collections (saved searches) as the source. Its filters decide what's eligible, and you edit them in Readeck. Pick, how many and reshuffle still apply.
- **In the background**: a sync never blocks the app. Keep reading, turning pages and highlighting while it runs; progress shows in the library's status line. Anything you change meanwhile is kept when the sync finishes.
- **Incremental sync**: after the first full sync, the app asks Readeck only for what changed (`/api/bookmarks/sync`). It falls back to a full pull on servers without that route, and does a full pull at least weekly.
- **Sync rule** — decides what's kept on the Kindle out of your whole library:
  - newest, oldest or random *N*, or all;
  - from unread, unread + in progress, or all unarchived;
  - optionally only one label, or only favourites;
  - for random: reshuffle every sync, daily or never.
- **Always kept**, whatever the rule says:
  - articles you pinned (from Browse or the article actions);
  - articles you've started;
  - anything with changes that haven't been sent yet.
- **Removing an article** from the Kindle by hand keeps it off: sync won't bring it back.
- **Two-way sync**: reading progress, read/archived, favourites, labels, and highlights (Readeck annotations, with colours and notes).
- **Offline**: changes are queued and sent at the next sync. A change made on the Kindle wins over the older server value.
- **One bad article doesn't fail the sync**: if Readeck (or a proxy in front of it) won't send an article, the library's status line says "· N not downloaded" and it's retried next sync. See [Troubleshooting](#troubleshooting).
- **Images** are downloaded with the text (optional).
- **Updated articles**: if Readeck re-extracts an article, it gets an "updated in Readeck" badge and can be re-downloaded without losing your place.

### Reading
- **Own typesetter**, which handles:
  - inline bold, italic, links and code;
  - code blocks in DejaVu Sans Mono;
  - images with captions;
  - justified text;
  - line spacing, margins, and serif, sans or your own fonts;
  - dark theme;
  - landscape with one or two columns;
  - swappable page-button direction (set for portrait; in landscape the buttons keep that order on the turned device).
- **Reader menu**: Library, Contents (headings and highlights, plus go to 0/25/50/75 %/end), Text, Light, Finish, Archive, and a page slider.
- **Highlights**: hold a word and drag to select, pick one of Readeck's colours (four grey patterns, plus "Line" for Readeck's transparent highlight) and optionally add a note. Tap a highlight to change or remove it.
- **Light**: brightness and warmth (warmth only on Oasis models with an amber light), Off/Daytime/Bedtime presets.
- **End-of-article screen**:
  - mark read + archive (the default; page-forward again takes it), mark read and keep, or leave as is;
  - favourite;
  - back to the last page;
  - "Archive & read next".
  - It can be switched off, in which case the default action happens straight away.
- **Clock and battery** in the reader footer and the library header.
- **Sleep screen** showing the current article and your progress. The app redraws on wake, and taps keep the Kindle's idle timer from sending it to sleep mid-article.

### Library and Browse
- **Filters**: All, In progress, Pinned, plus a Labels view (Favourites and each label, with on-Kindle / on-server counts).
- **Sort** (remembered): date added, reading time, progress, site, title, shuffle.
- Long titles wrap to two lines and end in "…" at a word.
- **Article actions** (hold an article in the library): open, favourite, mark read/unread, pin, labels, re-download, archive, remove from Kindle.
- **Browse server**, live over Wi-Fi:
  - Reading list / Archived / All;
  - newest or oldest first, label and favourites filters;
  - **Get** pins one article to the Kindle; **Get whole page** pins the whole page.

### Device and setup
- **Server setup inside the app**:
  - type the address on the on-screen keyboard;
  - sign in by approving the Kindle in Readeck, by scanning a QR code or entering a short code on your phone (Readeck 0.21+);
  - or use an API token;
  - or fill in both from your phone at `http://<kindle-ip>:8080` while the Server screen is open (it asks for the 4-digit code shown on the Kindle).
- **Device settings**:
  - server status;
  - storage (text vs images), with clear images / clear all;
  - background sync while the Kindle sleeps (experimental);
  - Wi-Fi off after a sync;
  - where Exit takes you;
  - **Check for update**: installs the latest [GitHub release](https://github.com/mjonessa/readeck-kindle/releases) over Wi-Fi, keeping your library and settings. Once it's installed the button becomes **Relaunch**, which restarts Readeck on the new version. Release builds check the repo they were built from; `update_repo` in config.ini overrides it.
- **Errors** are shown on screen in plain words, with Retry, Details (the log) and Dismiss.

## Install

You need a jailbroken Kindle on FW 5.16.3+ with KUAL (see [Kindle Modding](https://kindlemodding.org/)).

1. Download `readeck-kindle.zip` from the [latest release](https://github.com/mjonessa/readeck-kindle/releases/latest) (or build it, see below).
2. Unzip into `/mnt/us/extensions/` over USB, so you have `extensions/readeck/`. No cable? See [Installing without USB](#installing-without-usb).
3. KUAL → Readeck → **Open Readeck**. The first launch opens the Server screen.
4. Optional: KUAL → Readeck → **Add to library** puts a "Readeck" item in the Kindle library, so you can open the app without going through KUAL. It's a scriptlet (`documents/Readeck.sh`), so it needs the jailbreak hotfix's scriptlet support. **Remove from library** takes it away again.

To update later: **Settings → Device → Check for update**, then **Relaunch**. (Coming from v0.4.4 or older, which have no Relaunch button, Exit and reopen once instead.)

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
make test      # 18 sync scenarios against tools/mock_readeck.py (ASan/UBSan)
make ui-test   # Linux only: runs the real app on a fake Oasis framebuffer (LD_PRELOAD shim), scripted taps,
               # checks highlights/sign-in/phone setup end to end, screenshots in build/shots/
make host      # desktop build of everything
```

`.github/workflows/build.yml` runs the tests and builds the zip on GitHub Actions.
Pushing a `v*` tag (e.g. `git tag v0.4.6 && git push origin v0.4.6`) also publishes a GitHub release with the zip, which **Device settings → Check for update** installs. Release builds get their version from the tag (`RK_VERSION`); other builds report "dev".

### How the host tests work

- `tools/fakefb.c` is an `LD_PRELOAD` shim. It gives FBInk a 1264×1680, 8-bit framebuffer in memory, so the real rendering code runs on a desktop and can be screenshotted.
- `RK_SCRIPT=file` replays taps, holds, drags, swipes, page keys and sleep/wake instead of reading the touchscreen.
- `RK_FAKE_DEVICE=1` stands in for battery, light and network status.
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
kual/readeck/     KUAL extension: launcher, background-sync helper, fonts, config example
tools/            CLI, mock Readeck, fake framebuffer, tests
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
- sync (full, incremental and in the background), sign-in, and in-app updates.

Not tried on a real Kindle yet:

- background sync while the Kindle sleeps (`rtcWakeup`), which is experimental;
- "Where I came from" as the Exit target;
- other models, including the 191/193 page-key codes.

If something misbehaves, check `/tmp/readeck-kindle.log` (or KUAL → Readeck → Show last log). `RK_TOUCH_LOG=1` logs where every touch lands, for checking touch on a new model.

## Troubleshooting

- **"N not downloaded" in the library, every sync**: Readeck or a proxy in front of it refused those articles; the log shows each one with its HTTP code. An instant `HTTP 502` from nginx on long, link-heavy articles is usually nginx's response header buffer being too small for Readeck's headers (nginx logs "upstream sent too big header"). Raising it in the Readeck `location` block fixes it:
  ```nginx
  proxy_buffer_size 32k;
  proxy_buffers 8 32k;
  proxy_busy_buffers_size 64k;
  ```
- **"library.json unreadable" in the log**: the file was cut short, typically by a hard restart. Readeck keeps it as `data/library.json.bad` and loads `library.json.bak` instead.

## Licence

GPL-3.0-or-later; FBInk is statically linked. The bundled DejaVu fonts are under their own licence (see `kual/readeck/fonts/LICENSE-DejaVu.txt`), and the QR code generator is MIT (`third_party/qrcodegen`). The library icon (`kual/readeck/icon.png`) is the Readeck logo, © 2021 Olivier Meunier, AGPL-3.0-only, rendered in greyscale from Readeck's `web/media/logo-square.svg`.
