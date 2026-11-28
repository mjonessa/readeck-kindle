# Readeck for Kindle

A native [Readeck](https://readeck.org) client for jailbroken Kindles, built for the Oasis on FW 5.16.3+. It's a standalone KUAL app in C that draws straight to the e-ink screen with [FBInk](https://github.com/NiLuJe/FBInk). It doesn't use KOReader or the browser.

## What it does

### Sync
- **Collections**: pick one of your Readeck collections (saved searches) as the source. Its filters decide what's eligible, and you edit them in Readeck. Pick, how many and reshuffle still apply.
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
  - swappable page-button direction.
- **Reader menu**: Library, Contents (headings and highlights, plus go to 0/25/50/75 %/end), Text, Light, Finish, Archive, and a page slider.
- **Highlights**: hold a word and drag to select, pick one of Readeck's colours (four grey patterns, plus "Line" for Readeck's transparent highlight) and optionally add a note. Tap a highlight to change or remove it.
- **Light**: brightness and warmth (warmth only on Oasis models with an amber light), Off/Daytime/Bedtime presets. Swiping along the left edge changes brightness anywhere.
- **End-of-article screen**:
  - mark read + archive (the default; page-forward again takes it), mark read and keep, or leave as is;
  - favourite;
  - back to the last page;
  - "Archive & read next".
  - It can be switched off, in which case the default action happens straight away.
- **Clock and battery** in the reader footer and the library header.
- **Sleep screen** showing the current article and your progress. The app redraws on wake.

### Library and Browse
- **Filters**: All, In progress, Pinned, plus a Labels view (Favourites and each label, with on-Kindle / on-server counts).
- **Sort** (remembered): date added, reading time, progress, site, title, shuffle.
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
  - in-app updates from GitHub releases (release builds check the repo they were built from; `update_repo` in config.ini overrides it).
- **Errors** are shown on screen in plain words, with Retry, Details (the log) and Dismiss.

## Install

1. Build it (see below) or take `readeck-kindle.zip` from CI.
2. Unzip into `/mnt/us/extensions/` over USB, so you have `extensions/readeck/`.
3. KUAL → Readeck → **Open Readeck**. The first launch opens the Server screen.
4. Optional: KUAL → Readeck → **Add to library** puts a "Readeck" item in the Kindle library, so you can open the app without going through KUAL. It's a scriptlet (`documents/Readeck.sh`), so it needs the jailbreak hotfix's scriptlet support. **Remove from library** takes it away again.

`config.ini` is optional: see `config.ini.example`. Settings changed in the app are kept in `data/settings.json` and win over `config.ini`. The token lives in `data/token` (mode 0600).

## Build

You need [koxtoolchain](https://github.com/koreader/koxtoolchain)'s `kindlehf` toolchain on your `PATH` (FW 5.16.3+ is hard-float).

```sh
make dist      # fetches FBInk, cross-compiles, writes dist/readeck-kindle.zip
make test      # 16 sync scenarios against tools/mock_readeck.py (ASan/UBSan)
make ui-test   # runs the real app on a fake Oasis framebuffer (LD_PRELOAD shim), scripted taps,
               # checks highlights/sign-in/phone setup end to end, screenshots in build/shots/
make host      # desktop build of everything
```

`.github/workflows/build.yml` runs the tests and builds the zip on GitHub Actions.
Pushing a `v*` tag (e.g. `git tag v0.4.0 && git push --tags`) also publishes a GitHub release with the zip, which **Device settings → Check for update** installs.

### How the host tests work

- `tools/fakefb.c` is an `LD_PRELOAD` shim. It gives FBInk a 1264×1680, 8-bit framebuffer in memory, so the real rendering code runs on a desktop and can be screenshotted.
- `RK_SCRIPT=file` replays taps, holds, drags, swipes, page keys and sleep/wake instead of reading the touchscreen.
- `RK_FAKE_DEVICE=1` stands in for battery, light and network status.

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

## Needs checking on a real Kindle

The rendering, sync, sign-in and every screen run in the host tests. These depend on the device itself, so they haven't been tested:

- touch mapping (especially in landscape) and the page-key codes (104/109/191/193);
- pausing and resuming the stock UI (`framework_mode`), and the "where I came from" exit;
- power events (`lipc-wait-event com.lab126.powerd`) and the sleep screen;
- lipc property names for light (`flIntensity`), warmth (`currentAmberLevel`) and battery (`battLevel`);
- hardware dark mode;
- background sync's RTC wake (`rtcWakeup`), which is experimental;
- opening port 8080 for the phone page (`iptables`, as root).

Check `/tmp/readeck-kindle.log`, or KUAL → Readeck → Show last log.

## Licence

GPL-3.0-or-later; FBInk is statically linked. The bundled DejaVu fonts are under their own licence (see `kual/readeck/fonts/LICENSE-DejaVu.txt`), and the QR code generator is MIT (`third_party/qrcodegen`). The library icon (`kual/readeck/icon.png`) is the Readeck logo, © 2021 Olivier Meunier, AGPL-3.0-only, rendered in greyscale from Readeck's `web/media/logo-square.svg`.
