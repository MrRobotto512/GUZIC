<img src="docs/logo.png" width="96" alt="GuZic logo">

# GuZic

A music player for jailbroken PS5s. It plays MP3 and FLAC files mirrored from
a Google Drive folder or read from a folder on the console, with an interface
in the style of the Zune desktop software. It draws with the console's
graphics chip, through OpenGL. The same source also builds for Linux, which
is where most development and testing happens.

## What it does

- **Collection**: artists, albums and songs side by side, built from the
  files' tags (ID3v2/ID3v1 and FLAC comments) with embedded cover art.
- **Now playing**: eleven visualizers, each framed with the track details or
  filling the screen: a Zune-style drifting wall of album covers; Winamp-style
  spectrum, oscilloscope and fire; "warp", a feedback visualizer in the
  spirit of MilkDrop with its own presets; a radial spectrum around the album
  cover; the song's lyrics, scrolling in time; "milkdrop", which plays real
  MilkDrop preset files (see below); and three in the manner of the
  PlayStation 3's: "ribbon", "nebula" and "earth".
- **Lyrics**: from a `.lrc` file beside the song, from the song file itself,
  or, if switched on in settings, from [LRCLIB](https://lrclib.net), which is
  sent the song's title, artist, album and length.
- **Music source**: a Google Drive folder, downloaded once and kept in sync,
  or a folder on the console that is played in place.
- **Themes**: pink-to-orange by default, with more in settings.
- **Updates**: checks this repository's GitHub releases and installs a newer
  build from settings.

## MilkDrop presets

The "milkdrop" visualizer is a MilkDrop preset player written for GuZic. It
reads `.milk` files and follows MilkDrop's own steps and arithmetic: the
per-frame and per-vertex equations, the warp grid, custom shapes and waves,
the built-in waveforms, borders, motion vectors, video echo and gamma.

MilkDrop 2 and 3 presets also contain pixel shaders, written in HLSL.
`src/shader.c` reads that code and rewrites it in OpenGL's shading language,
and `src/milkgl.c` runs MilkDrop's drawing steps on the graphics chip: the
picture and the final step are both 1920 x 1080. The same
file can also run the shaders itself, on the processor, a batch of pixels at
a time; `tools/milktest.c` uses that, and it is how the engine was first
built. Presets whose shader is not in the preset file cannot be shown.

Put presets in `presets/` inside the app's data folder
(`/data/homebrew/GuZic/data/presets/` on the console) and any images they use
in `textures/` beside it. With no preset files there, three small presets
built into GuZic are shown. R3 skips to another preset; otherwise they change
every half minute or so, or on a strong beat. L3 keeps the current one until
L3 is pressed again.

No presets are included in this repository. The ones that come with
[MilkDrop3](https://github.com/milkdrop2077/MilkDrop3) are free for personal
use only, so they are for you to copy to your own console.

A preset that takes too long per frame on the console is noted in
`milk-slow.txt` in the data folder and not picked again; delete that file to
give them another chance.

`tools/milktest.c` runs the engine on its own: it lists which presets in a
folder load, renders one to a picture, or times it.

## How Google Drive works

GuZic starts with music in a folder on the console or a USB drive, which needs
no account and no setup. Google Drive is optional and hidden until it has been
set up: once a `config.json` is in place (see below), settings gains "music
source" and "google account" rows, and choosing Drive there shows the sign-in
screen. Without that file the app is a local music player and never mentions
Drive.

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

Only needed if you want Google Drive. Each person uses their own Google
client; none is shipped with the app.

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
| Left stick | Move through a list; push further, or hold it over, to go faster |
| Cross | Play the artist, album or song |
| Circle | Back |
| Square | Pause / resume |
| Triangle | Shuffle everything |
| L1 / R1 | Switch section: collection, search, now playing, settings |
| L2 / R2 | Previous / next track |
| Options | Settings |
| Touchpad | Next visualizer |
| R3 | Next preset (warp and milkdrop) |
| L3 | On now playing: keep the current milkdrop preset, or let them change again. Elsewhere: search |

In search, pick letters with the D-pad or left stick and Cross; Square deletes
a letter and Triangle adds a space. Results appear as you type: move right to
reach them, then Cross plays one and Triangle shows it in the collection.

On the now playing screen, left and right seek 10 seconds, up and down change
the visualizer, and Cross switches it between framed and full screen. In the folder picker, Triangle chooses the folder.

On Linux: arrows, Enter, Backspace, Space, `R`, `[` `]`, Tab, `O`, `V`, `N`, `K`, Esc.

## Building

PS5 app (needs the [ps5-payload-dev](https://github.com/ps5-payload-dev/pacbrew-repo)
toolchain in `/opt/ps5-payload-sdk`, the native-app kit from
[Forwarder Manager](https://github.com/heydemoura/ps5-forwarder-manager) in
`~/ps5-app-kit`, and the unpacked release archive of the
[ps5-opengl](https://github.com/BlackBearRevived/ps5-opengl) kit, whose
folder is `GL_SDK` in `Makefile.app`):

    export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
    make -f Makefile.app

Linux (needs `libsdl2-dev libsdl2-ttf-dev libcurl4-openssl-dev libgl-dev` and a
display with OpenGL 3.3):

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
replaces the program only; new fonts or other files in `assets/`, and changes
to `param.json`, still need a `make -f Makefile.app deploy`.

## Licence

GuZic is free software under the GNU General Public License, version 3 or
later; see `LICENSE`. The PS5 build links the ps5-opengl kit (Mesa adapted to
the PS5's graphics chip), which is under that licence.

## Third-party code

`vendor/` holds dr_mp3 and dr_flac (public domain / MIT-0), stb_image (public
domain / MIT), cJSON (MIT) and Nayuki's QR Code generator (MIT). `assets/`
holds Noto Sans (SIL Open Font License), the curl project's CA certificate
bundle, and `earth.jpg`, NASA's Blue Marble picture of the Earth (public
domain). `app/start.c` and `app/heap.c` are adapted from the FLEX PS5 client.

`src/milk.c` was written for GuZic by following the rendering steps and
arithmetic of MilkDrop 2 (Copyright 2005-2013 Nullsoft, Inc.) as carried in
MilkDrop3 and BeatDrop (Copyright 2018 Maxim Volskiy and contributors), which
are under the BSD 3-Clause licence; that licence is reproduced in
`vendor/MilkDrop-LICENSE.txt`. The logo and tile artwork in `art/` are
GuZic's own.
