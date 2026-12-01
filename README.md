<img src="docs/logo.png" width="96" alt="GuZic logo">

# GuZic

A music player for jailbroken PS5s. It plays the MP3 and FLAC files in a
folder on the console or on a USB drive, with an interface in the style of the
Zune desktop software, a search, lyrics and eleven visualizers. It draws with
the console's graphics chip, through OpenGL. The same source also builds for
Linux, which is where most development and testing happens, and for Android
tablets, where it is worked by touch.

![The collection: artists, albums and songs](docs/screens/collection.png)

| | | |
|---|---|---|
| ![Search](docs/screens/search.png) | ![Now playing](docs/screens/now-playing.png) | ![Settings](docs/screens/settings.png) |
| ![MilkDrop](docs/screens/milkdrop.png) | ![Warp](docs/screens/warp.png) | ![Spectrum](docs/screens/spectrum.png) |
| ![Ribbon](docs/screens/ribbon.png) | ![Nebula](docs/screens/nebula.png) | ![Earth](docs/screens/earth.png) |

## Install

GuZic is a native PS5 app with its own home-screen tile. It needs a jailbroken
console running etaHEN (or another loader) with Shadow Mount+, which is what
turns app folders into tiles.

- **From ProsperoStore:** find GuZic under Music & audio and install it.
- **By hand:** download `PPSA84851.zip` from the
  [latest release](https://github.com/MrRobotto512/GUZIC/releases/latest),
  unzip it, and copy the `PPSA84851` folder to `/data/homebrew/` on the
  console (over FTP, or from a USB drive with a file manager). The tile
  appears the next time the console is on its home screen.

## Android

The Android version plays the MP3 and FLAC files on the tablet. Everything
is pressed where it is: the section names along the top, artists, albums and
songs (press a selected artist or album again to play it), the buttons in the
bar at the bottom ("shuffle all" plays every song in a random order), and
the row of buttons along the top of now playing.
Lists are dragged. Touching the visualizer makes it fill the screen; touching
it again brings the buttons back, and once more returns to the framed view.

To install it, copy the `.apk` to the tablet and open it there; Android asks
you to allow installing from that source. The first start takes a few seconds
while the presets are unpacked, then Android asks whether GuZic may read your
music, and you pick the folder it is in (usually `Music`).

What it leaves out, for now: online lyrics, the in-app update and Google
Drive (it is built without the internet), cover pictures and `.lrc` files
that sit beside the songs (Android only lets the app see the music files
themselves; covers inside the files still show), and playing with the screen
off or while another app is in front. The tablet's own volume buttons work as
usual; the app's volume and equalizer are in settings.

## Getting started

1. Put your music on the console (anywhere under `/data`) or on a USB drive.
   MP3 and FLAC files are played; folders can be nested however you like.
2. Start GuZic. The first screen is a folder list: `/data` is the console's
   own storage and `/mnt/usb0` is the first USB drive. Open folders with
   Cross until you are in the one that holds your music, then press Triangle.
3. GuZic reads the files' tags and builds the collection. Pick an artist,
   album or song and press Cross to play.
4. L1 / R1 move between collection, search, now playing and settings. On now
   playing, up and down change the visualizer and Cross makes it fill the
   screen.

To use a different folder later, or to rescan after adding music, open
settings (Options). Album covers come from the pictures inside the files, or
from a `cover.jpg` beside them. Lyrics come from a `.lrc` file beside a song.

## What it does

- **Collection**: artists, albums and songs side by side, built from the
  files' tags (ID3v2/ID3v1 and FLAC comments) with embedded cover art. The
  left stick runs through long lists quickly and shows the letter reached.
- **Search**: an on-screen keyboard that finds artists, albums and songs as
  you type; several words narrow it down, and accents are ignored.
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
- **Music source**: a folder on the console or a USB drive, played in place.
  Optionally, for people who set it up themselves, a Google Drive folder that
  is downloaded once and kept in sync (see below).
- **Equalizer**: ten bands with presets (bass boost, rock, vocal and so on)
  or your own setting, under settings.
- **Volume**: the right stick turns the app's own volume up and down from any
  screen.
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

GuZic comes with 8,346 presets, in `assets/presets`: those of the 9,795 in
the "Cream of the Crop" collection (curated by ISOSCELES, published by
[projectM](https://github.com/projectM-visualizer/presets-cream-of-the-crop))
that load in GuZic and draw a proper picture, plus three small ones of its
own. `assets/presets/README.md` says where they come from and on what terms;
they are not under GuZic's licence, and an author who wants a preset removed
only has to ask.

To add your own, put `.milk` files in `presets/` inside the app's data folder
(`/data/homebrew/GuZic/data/presets/` on the console) and any images they use
in `textures/` beside it. R3 skips to another preset; otherwise they change
every half minute or so, or on a strong beat. L3 keeps the current one until
L3 is pressed again.

The presets that come with [MilkDrop3](https://github.com/milkdrop2077/MilkDrop3)
are free for personal use only, so they are not included; copy them to your
own console if you want them.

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

## Where things are kept

The app itself is in `/data/homebrew/PPSA84851/`. Its settings, library
index, artwork cache, logs and (for Google Drive) sign-in and downloaded music
are in `/data/homebrew/GuZic/`, which is also where `config.json` goes.
Deleting the app leaves that folder; delete it too for a clean start.

When building from source,

    make -f Makefile.app deploy PS5_HOST=<console address>

uploads the app folder to the console.

## Controls

| Button | Action |
|---|---|
| D-pad | Move; left and right change column |
| Left stick | Move through a list; push further, or hold it over, to go faster |
| Right stick | Up and down: volume |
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

In the equalizer (settings, then "equalizer"), left and right pick a band, up
and down set its level, Cross steps through the presets and Triangle goes
back to flat. Changing a band makes the setting "custom", which is kept.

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

`-DGUZIC_GLES=ON` makes the Linux build draw with OpenGL ES 3.0, as the
Android version does, and `GUZIC_TOUCH=1 ./build/guzic --windowed` shows the
touch controls, worked with the mouse. Between them most of the Android
version can be tried on a PC.

Android (needs the Android SDK with platform 35, NDK 27.2.12479018 and CMake
3.22.1, and a JDK 17). The sources of SDL2 and SDL2_ttf go in `android/deps`:

    cd android && mkdir -p deps && cd deps
    curl -L https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-2.32.10.tar.gz | tar xz
    curl -L https://github.com/libsdl-org/SDL_ttf/releases/download/release-2.24.0/SDL2_ttf-2.24.0.tar.gz | tar xz
    mv SDL2-2.32.10 SDL2 && mv SDL2_ttf-2.24.0 SDL2_ttf
    cd .. && ./gradlew assembleRelease

The APK is `android/app/build/outputs/apk/release/app-release.apk`, for 64-bit
and 32-bit ARM and for x86-64 (the emulator). It is signed with the debug
key, which is enough to install it by hand. On Windows, build from a folder
with a short path. `android/local.properties` needs a line
`sdk.dir=` with where the SDK is, unless `ANDROID_HOME` says so.

## Releasing an update

1. Raise `APP_VERSION` in `src/app.h` and `contentVersion` in
   `app/sce_sys/param.json`.
2. Build with `make -f Makefile.app package` and publish a GitHub release
   tagged `v<version>` with two files attached: `PPSA84851.zip` (the whole app
   folder, which stores and new installs use) and `PPSA84851/eboot.bin` under
   the name `eboot.bin` (which the app's own updater uses).

Consoles see the new version in settings under "software update". The update
replaces the program only; new fonts, presets or other files in `assets/`,
and changes to `param.json`, come with the `.zip` (a store update, or copying
the folder again).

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

The MilkDrop presets in `assets/presets` and the images in `assets/textures`
are the work of their many authors; see `assets/presets/README.md`.

`src/milk.c` was written for GuZic by following the rendering steps and
arithmetic of MilkDrop 2 (Copyright 2005-2013 Nullsoft, Inc.) as carried in
MilkDrop3 and BeatDrop (Copyright 2018 Maxim Volskiy and contributors), which
are under the BSD 3-Clause licence; that licence is reproduced in
`vendor/MilkDrop-LICENSE.txt`. The logo and tile artwork in `art/` are
GuZic's own.
