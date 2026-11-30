# GuZic

A music player for jailbroken PS5s. It plays MP3 and FLAC files mirrored from
a Google Drive folder or read from a folder on the console, with an interface
in the style of the Zune desktop software. The same source also builds for
Linux, which is where most development and testing happens.

## What it does

- **Collection**: artists, albums and songs side by side, built from the
  files' tags (ID3v2/ID3v1 and FLAC comments) with embedded cover art.
- **Now playing**: seven visualizers, each framed with the track details or
  filling the screen: a Zune-style drifting wall of album covers; Winamp-style
  spectrum, oscilloscope and fire; "warp", a feedback visualizer in the
  spirit of MilkDrop with its own presets that change with the music; a
  radial spectrum around the album cover; and the song's lyrics, scrolling in
  time.
- **Lyrics**: from a `.lrc` file beside the song, from the song file itself,
  or, if switched on in settings, from [LRCLIB](https://lrclib.net), which is
  sent the song's title, artist, album and length.
- **Music source**: a Google Drive folder, downloaded once and kept in sync,
  or a folder on the console that is played in place.
- **Themes**: pink-to-orange by default, with more in settings.
- **Updates**: checks this repository's GitHub releases and installs a newer
  build from settings.

## How Google Drive works

1. **Sign-in.** The app shows a QR code. Scanning it with a phone on the same
   Wi-Fi opens Google's consent screen (read-only Drive access). Google
   redirects to the static page in `docs/`, which forwards the one-time code
   back to the app over the LAN.
2. **Folder.** The app lists your Drive folders so you can pick the one that
   holds your music.
3. **Sync.** MP3 and FLAC files in that folder and its subfolders are
   downloaded to the console. Later syncs fetch new files and remove ones
   deleted from Drive.

## One-time setup for Google Drive

1. Turn on GitHub Pages for this repository (`main` branch, `/docs` folder).
   The resulting address, for example `https://NAME.github.io/REPO/`, is the
   **redirect URI**.
2. In the Google Cloud console create a project, enable the **Google Drive
   API**, and set up the OAuth consent screen as **External** with publishing
   status **In production** (in "Testing", only listed test users can sign in
   and sign-ins expire after 7 days). Publishing needs a home page and
   privacy policy link on the Branding page.
3. Create an OAuth client ID of type **Web application** with the redirect
   URI from step 1, exactly as written including the trailing slash.
4. Copy `config.example.json` to `config.json` and fill in `client_id`,
   `client_secret` and `redirect_uri`.

`config.json` holds a secret. It is in `.gitignore`; do not commit it.

Google shows an "unverified app" warning at sign-in. That is expected for a
personal project; choose Advanced and continue.

## Install on the PS5

GuZic runs as its own app with a home-screen tile:

    make -f Makefile.app deploy PS5_HOST=<console address>

uploads the app folder to `/data/homebrew/PPSA84851/`, where Shadow Mount+
picks it up and adds the tile. Put `config.json` in `/data/homebrew/GuZic/`;
the app keeps its sign-in, library index, downloaded music, artwork cache and
logs in that folder too.

## Controls

| Button | Action |
|---|---|
| D-pad | Move; left and right change column |
| Cross | Play the artist, album or song |
| Circle | Back |
| Square | Pause / resume |
| Triangle | Shuffle everything |
| L1 / R1 | Switch section: collection, now playing, settings |
| L2 / R2 | Previous / next track |
| Options | Settings |
| Touchpad | Next visualizer |

On the now playing screen, left and right seek 10 seconds, up and down change
the visualizer, and Cross switches it between framed and full screen. In the folder picker, Triangle chooses the folder.

On Linux: arrows, Enter, Backspace, Space, `R`, `[` `]`, Tab, `O`, `V`, Esc.

## Building

PS5 app (needs the [ps5-payload-dev](https://github.com/ps5-payload-dev/pacbrew-repo)
toolchain in `/opt/ps5-payload-sdk` and the native-app kit from
[Forwarder Manager](https://github.com/heydemoura/ps5-forwarder-manager) in
`~/ps5-app-kit`):

    export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
    make -f Makefile.app

Linux (needs `libsdl2-dev libsdl2-ttf-dev libcurl4-openssl-dev`):

    cmake -S . -B build -G Ninja && ninja -C build
    ./build/guzic --windowed

The CMake build with `prospero-cmake` also produces a payload for websrv's
Homebrew Launcher (`homebrew.js`).

## Releasing an update

1. Raise `APP_VERSION` in `src/app.h` and `contentVersion` in
   `app/sce_sys/param.json`.
2. Build the PS5 app and publish a GitHub release tagged `v<version>` with
   `build-app/PPSA84851/eboot.bin` attached under the name `eboot.bin`.

Consoles see the new version in settings under "software update". The update
replaces the program only; new fonts or other files in `assets/` still need a
`make -f Makefile.app deploy`.

## Third-party code

`vendor/` holds dr_mp3 and dr_flac (public domain / MIT-0), stb_image (public
domain / MIT), cJSON (MIT) and Nayuki's QR Code generator (MIT). `assets/`
holds Noto Sans (SIL Open Font License) and the curl project's CA certificate
bundle. `app/start.c` and `app/heap.c` are adapted from the FLEX PS5 client.
