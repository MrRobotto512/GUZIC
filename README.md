# DriveTunes

A music player for jailbroken PS5s that mirrors the MP3 and FLAC files in your
Google Drive to the console and plays them. The same source also builds for
Linux, which is where most development and testing happens.

## How it works

1. **Sign-in.** The app shows a QR code. Scanning it with a phone on the same
   Wi-Fi opens Google's consent screen (read-only Drive access). Google
   redirects to the static page in `docs/`, which forwards the one-time code
   back to the app over the LAN.
2. **Sync.** The app lists every MP3 and FLAC file in the Drive, rebuilds the
   folder structure, and downloads whatever is missing to `data/music/`.
   Later syncs only fetch new files and remove files deleted from Drive.
3. **Play.** Everything plays from local storage, so it works offline.

## One-time setup

### 1. Host the redirect page

Push this project to a GitHub repository and turn on GitHub Pages for it
(repository Settings → Pages → Deploy from a branch → `main`, folder `/docs`).
The resulting address, for example `https://NAME.github.io/REPO/`, is your
**redirect URI**. The page is `docs/index.html`.

### 2. Create a Google OAuth client

1. In the Google Cloud console create a project and enable the
   **Google Drive API**.
2. Configure the OAuth consent screen as **External**, add the
   `.../auth/drive.readonly` scope, and set the publishing status to
   **In production** (in "Testing", sign-ins expire after 7 days).
3. Create credentials → OAuth client ID → **Web application**, and add the
   redirect URI from step 1 under "Authorized redirect URIs", exactly as
   written including the trailing slash.

Google shows an "unverified app" warning the first time you sign in. That is
expected for a personal project; choose Advanced → continue.

### 3. Write config.json

Copy `config.example.json` to `config.json` and fill in `client_id`,
`client_secret` and `redirect_uri`. Optionally set `root_folder` to a Drive
folder path such as `Music` to sync only that folder.

`config.json` holds a secret. It is in `.gitignore`; do not commit it.

## Install on the PS5

Copy these into `/data/homebrew/DriveTunes/` over FTP:

    drivetunes   homebrew.js   config.json   assets/

Then start it from the homebrew launcher (websrv). The app writes its token,
library index, log and music to `/data/homebrew/DriveTunes/data/`.

## Controls

| Button | Action |
|---|---|
| D-pad up / down | Move |
| D-pad left / right | Page up / down |
| Cross | Open folder / play from this track |
| Circle | Back |
| Square | Pause / resume |
| L1 / R1 | Previous / next track |
| L2 / R2 | Seek 10 seconds back / forward |
| Triangle | Sync with Drive now |
| Options | Shuffle everything |

On Linux: arrows, Enter, Backspace, Space, `[` `]`, Left/Right, `S`, `R`, Esc.

## Building

PS5 (needs the [ps5-payload-dev](https://github.com/ps5-payload-dev/pacbrew-repo)
toolchain in `/opt/ps5-payload-sdk`):

    /opt/ps5-payload-sdk/bin/prospero-cmake -S . -B build-ps5 -G Ninja
    ninja -C build-ps5

Linux (needs `libsdl2-dev libsdl2-ttf-dev libcurl4-openssl-dev`):

    cmake -S . -B build -G Ninja && ninja -C build
    ./build/drivetunes --windowed

To test sign-in on a PC, add `http://localhost:8765/cb` as a second
authorized redirect URI, set it as `redirect_uri`, set `"host": "localhost"`,
and open `http://localhost:8765/` in a browser.

## Third-party code

`vendor/` holds dr_mp3 and dr_flac (public domain / MIT-0), cJSON (MIT) and
Nayuki's QR Code generator (MIT). `assets/` holds DejaVu Sans and the curl
project's CA certificate bundle.
