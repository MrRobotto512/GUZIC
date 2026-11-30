#define SDL_MAIN_HANDLED
#include "app.h"

#include <ctype.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include <SDL.h>
#include <SDL_ttf.h>

#include "qrcodegen.h"

#define W 1920
#define H 1080
#define MARGIN 80
#define LIST_TOP 262
#define LIST_BOTTOM 900
#define BAR_TOP 920

static SDL_Renderer *g_ren;
static uint32_t      g_frame;

/* ------------------------------------------------------------------ themes */

typedef struct {
  const char *name;
  SDL_Color   bg, panel, text, dim, a, b; /* a -> b is the accent gradient */
} Theme;

static const Theme g_themes[] = {
    {"sunset", {12, 12, 14, 255}, {30, 30, 36, 255}, {240, 240, 244, 255}, {120, 120, 132, 255},
     {236, 31, 143, 255}, {247, 148, 29, 255}},
    {"ocean", {8, 12, 18, 255}, {24, 32, 44, 255}, {236, 242, 248, 255}, {110, 124, 142, 255},
     {45, 127, 249, 255}, {47, 214, 195, 255}},
    {"forest", {10, 14, 10, 255}, {26, 34, 26, 255}, {238, 244, 236, 255}, {116, 132, 114, 255},
     {108, 194, 74, 255}, {242, 209, 62, 255}},
};
#define THEME_COUNT ((int)(sizeof g_themes / sizeof g_themes[0]))

static const Theme *T(void) {
  return &g_themes[g_settings.theme % THEME_COUNT];
}

/* ----------------------------------------------------------------- drawing */

enum { LIGHT, REGULAR, SEMI };

static TTF_Font *font(int weight, int size) {
  static struct {
    int       weight, size;
    TTF_Font *f;
  } cache[24];
  static const char *const files[] = {"NotoSans-Light.ttf", "NotoSans-Regular.ttf",
                                      "NotoSans-SemiBold.ttf"};
  for (int i = 0; i < 24; i++) {
    if (cache[i].size && cache[i].weight == weight && cache[i].size == size) return cache[i].f;
    if (!cache[i].size) {
      char path[700];
      snprintf(path, sizeof path, "%s/%s", g_cfg.assets_dir, files[weight]);
      cache[i].weight = weight;
      cache[i].size   = size;
      cache[i].f      = TTF_OpenFont(path, size);
      if (!cache[i].f) log_msg("font: cannot load %s: %s", path, TTF_GetError());
      return cache[i].f;
    }
  }
  return NULL;
}

static void fill(int x, int y, int w, int h, SDL_Color c) {
  SDL_Rect r = {x, y, w, h};
  SDL_SetRenderDrawBlendMode(g_ren, c.a < 255 ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE);
  SDL_SetRenderDrawColor(g_ren, c.r, c.g, c.b, c.a);
  SDL_RenderFillRect(g_ren, &r);
}

static SDL_Color mix(SDL_Color a, SDL_Color b, float t) {
  SDL_Color c = {(Uint8)(a.r + (b.r - a.r) * t), (Uint8)(a.g + (b.g - a.g) * t),
                 (Uint8)(a.b + (b.b - a.b) * t), 255};
  return c;
}

/* The accent gradient, left to right. */
static void grad(int x, int y, int w, int h) {
  const int step = 8;
  for (int i = 0; i < w; i += step)
    fill(x + i, y, i + step > w ? w - i : step, h, mix(T()->a, T()->b, (float)i / (float)(w > 1 ? w : 1)));
}

typedef struct {
  char        *key;
  SDL_Texture *tex;
  int          w, h;
  uint32_t     used;
} TextEnt;

static TextEnt g_text[512];

/* Draws UTF-8 text clipped to max_w pixels (0 = no limit) and returns the
   drawn width. Rendered strings are cached as textures. */
static int text_a(TTF_Font *f, SDL_Color col, int x, int y, int max_w, const char *s, Uint8 alpha) {
  if (!s || !*s || !f) return 0;
  char key[640];
  snprintf(key, sizeof key, "%p|%02x%02x%02x|%s", (void *)f, col.r, col.g, col.b, s);

  TextEnt *e = NULL, *victim = &g_text[0];
  for (int i = 0; i < 512; i++) {
    if (g_text[i].key && !strcmp(g_text[i].key, key)) {
      e = &g_text[i];
      break;
    }
    if (!g_text[i].key || g_text[i].used < victim->used) victim = &g_text[i];
  }
  if (!e) {
    SDL_Surface *surf = TTF_RenderUTF8_Blended(f, s, col);
    if (!surf) return 0;
    e = victim;
    if (e->tex) SDL_DestroyTexture(e->tex);
    free(e->key);
    e->key = strdup(key);
    e->tex = SDL_CreateTextureFromSurface(g_ren, surf);
    e->w   = surf->w;
    e->h   = surf->h;
    SDL_FreeSurface(surf);
  }
  e->used = g_frame;
  if (!e->tex) return 0;
  int      w   = max_w > 0 && e->w > max_w ? max_w : e->w;
  SDL_Rect src = {0, 0, w, e->h}, dst = {x, y, w, e->h};
  SDL_SetTextureAlphaMod(e->tex, alpha);
  SDL_RenderCopy(g_ren, e->tex, &src, &dst);
  return w;
}

static int text(TTF_Font *f, SDL_Color col, int x, int y, int max_w, const char *s) {
  return text_a(f, col, x, y, max_w, s, 255);
}

static int text_width(TTF_Font *f, const char *s) {
  int w = 0;
  if (f && s) TTF_SizeUTF8(f, s, &w, NULL);
  return w;
}

static void text_center(TTF_Font *f, SDL_Color col, int y, const char *s) {
  text(f, col, (W - text_width(f, s)) / 2, y, 0, s);
}

static void text_right(TTF_Font *f, SDL_Color col, int right, int y, const char *s) {
  text(f, col, right - text_width(f, s), y, 0, s);
}

static void lower(char *out, size_t n, const char *s) {
  size_t i = 0;
  for (; s[i] && i + 1 < n; i++) out[i] = (char)tolower((unsigned char)s[i]);
  out[i] = 0;
}

/* Album art, or a plain tile with the album's initial while there is none. */
static void draw_art(const char *key, const char *track_path, const char *label, int x, int y, int size) {
  SDL_Texture *tex = art_get(key, track_path);
  if (tex) {
    SDL_Rect dst = {x, y, size, size};
    SDL_SetTextureAlphaMod(tex, 255);
    SDL_RenderCopy(g_ren, tex, NULL, &dst);
    return;
  }
  fill(x, y, size, size, T()->panel);
  char initial[8] = "";
  if (label && *label) {
    int n = 1; /* one UTF-8 character */
    while ((label[n] & 0xC0) == 0x80 && n < 4) n++;
    memcpy(initial, label, (size_t)n);
    initial[n] = 0;
  }
  TTF_Font *f = font(LIGHT, size > 150 ? 84 : 40);
  text(f, T()->dim, x + (size - text_width(f, initial)) / 2, y + size / 2 - (size > 150 ? 60 : 30), 0,
       initial);
}

/* ----------------------------------------------------------- library index */

typedef struct {
  const char *name;
  int         first, count; /* albums */
} ArtistRow;

typedef struct {
  const char *name, *artist;
  int        *tracks; /* into g_order */
  int         count;
  char        key[24];
} AlbumRow;

static Library   *g_lib;
static int       *g_order;
static int        g_order_count;
static ArtistRow *g_artists;
static AlbumRow  *g_albums;
static int        g_artist_count, g_album_count;

static int g_col;                         /* focused column: 0 artists, 1 albums, 2 songs */
static int g_artist_sel, g_artist_scroll; /* 0 = all artists */
static int g_album_sel, g_album_scroll;   /* within the selected artist's albums */
static int g_song_sel, g_song_scroll;

static int cmp_order(const void *a, const void *b) {
  const Track *x = &g_lib->tracks[*(const int *)a], *y = &g_lib->tracks[*(const int *)b];
  int          c = strcasecmp(x->artist, y->artist);
  if (!c) c = strcasecmp(x->album, y->album);
  if (!c) c = x->disc_no - y->disc_no;
  if (!c) c = x->track_no - y->track_no;
  if (!c) c = strcasecmp(x->title, y->title);
  return c;
}

static void album_key(const char *artist, const char *album, char *out, size_t n) {
  char both[600];
  lower(both, 256, artist);
  size_t used = strlen(both);
  both[used++] = 1;
  lower(both + used, 256, album);
  snprintf(out, n, "%016llx", (unsigned long long)hash_str(both));
}

static void album_range(int *first, int *count) {
  if (g_artist_sel <= 0 || g_artist_sel > g_artist_count) {
    *first = 0;
    *count = g_album_count;
  } else {
    *first = g_artists[g_artist_sel - 1].first;
    *count = g_artists[g_artist_sel - 1].count;
  }
}

static AlbumRow *current_album(void) {
  int first, count;
  album_range(&first, &count);
  return count > 0 && g_album_sel < count ? &g_albums[first + g_album_sel] : NULL;
}

#define ARTIST_ROWS 12
#define SONG_ROWS 13
#define ALBUM_COLS 3

static void clamp_selection(void) {
  if (g_artist_sel > g_artist_count) g_artist_sel = g_artist_count;
  if (g_artist_sel < 0) g_artist_sel = 0;
  if (g_artist_sel < g_artist_scroll) g_artist_scroll = g_artist_sel;
  if (g_artist_sel >= g_artist_scroll + ARTIST_ROWS) g_artist_scroll = g_artist_sel - ARTIST_ROWS + 1;

  int first, count;
  album_range(&first, &count);
  if (g_album_sel >= count) g_album_sel = count - 1;
  if (g_album_sel < 0) g_album_sel = 0;
  int row = g_album_sel / ALBUM_COLS;
  if (row < g_album_scroll) g_album_scroll = row;
  if (row > g_album_scroll + 1) g_album_scroll = row - 1;

  AlbumRow *al    = current_album();
  int       songs = al ? al->count : 0;
  if (g_song_sel >= songs) g_song_sel = songs - 1;
  if (g_song_sel < 0) g_song_sel = 0;
  if (g_song_sel < g_song_scroll) g_song_scroll = g_song_sel;
  if (g_song_sel >= g_song_scroll + SONG_ROWS) g_song_scroll = g_song_sel - SONG_ROWS + 1;
}

/* Rebuilds the artist/album index from the tracks that are on this device,
   keeping the selection on the same artist and album where they still exist. */
static void build_index(void) {
  char      keep_artist[256] = "", keep_album[24] = "";
  AlbumRow *cur = current_album();
  if (g_artist_sel > 0 && g_artist_sel <= g_artist_count)
    snprintf(keep_artist, sizeof keep_artist, "%s", g_artists[g_artist_sel - 1].name);
  if (cur) snprintf(keep_album, sizeof keep_album, "%s", cur->key);

  free(g_order);
  free(g_artists);
  free(g_albums);
  g_order   = NULL;
  g_artists = NULL;
  g_albums  = NULL;
  g_order_count = g_artist_count = g_album_count = 0;
  if (!g_lib || g_lib->count == 0) {
    clamp_selection();
    return;
  }

  g_order = malloc((size_t)g_lib->count * sizeof(int));
  for (int i = 0; i < g_lib->count; i++)
    if (track_is_local(&g_lib->tracks[i])) g_order[g_order_count++] = i;
  qsort(g_order, (size_t)g_order_count, sizeof(int), cmp_order);

  g_albums  = malloc((size_t)(g_order_count + 1) * sizeof(AlbumRow));
  g_artists = malloc((size_t)(g_order_count + 1) * sizeof(ArtistRow));
  for (int i = 0; i < g_order_count; i++) {
    const Track *t  = &g_lib->tracks[g_order[i]];
    AlbumRow    *al = g_album_count ? &g_albums[g_album_count - 1] : NULL;
    if (!al || strcasecmp(al->artist, t->artist) || strcasecmp(al->name, t->album)) {
      ArtistRow *ar = g_artist_count ? &g_artists[g_artist_count - 1] : NULL;
      if (!ar || strcasecmp(ar->name, t->artist)) {
        ar        = &g_artists[g_artist_count++];
        ar->name  = t->artist;
        ar->first = g_album_count;
        ar->count = 0;
      }
      ar->count++;
      al         = &g_albums[g_album_count++];
      al->name   = t->album;
      al->artist = t->artist;
      al->tracks = &g_order[i];
      al->count  = 0;
      album_key(t->artist, t->album, al->key, sizeof al->key);
    }
    al->count++;
  }

  if (keep_artist[0]) {
    g_artist_sel = 0;
    for (int i = 0; i < g_artist_count; i++)
      if (!strcasecmp(g_artists[i].name, keep_artist)) g_artist_sel = i + 1;
  }
  if (keep_album[0]) {
    int first, count;
    album_range(&first, &count);
    for (int i = 0; i < count; i++)
      if (!strcmp(g_albums[first + i].key, keep_album)) g_album_sel = i;
  }
  clamp_selection();
}

/* ---------------------------------------------------------------- playback */

static char     g_toast[200];
static uint32_t g_toast_until;

static void toast(const char *msg) {
  snprintf(g_toast, sizeof g_toast, "%s", msg);
  g_toast_until = SDL_GetTicks() + 3000;
}

static void draw_toast(void) {
  if (!g_toast[0] || SDL_GetTicks() >= g_toast_until) return;
  int tw = text_width(font(REGULAR, 30), g_toast);
  grad((W - tw) / 2 - 40, 820, tw + 80, 66);
  text(font(REGULAR, 30), T()->bg, (W - tw) / 2, 832, 0, g_toast);
}

static void play_tracks(const int *tracks, int count, int start, bool shuffle) {
  if (count <= 0) {
    toast("Nothing to play yet.");
    return;
  }
  QueueItem *q = malloc((size_t)count * sizeof(QueueItem));
  for (int i = 0; i < count; i++) {
    const Track *t = &g_lib->tracks[tracks[i]];
    q[i] = (QueueItem){t->path, t->title, t->artist, t->album};
  }
  if (shuffle) {
    for (int i = count - 1; i > 0; i--) {
      int       j = rand() % (i + 1);
      QueueItem t = q[i];
      q[i] = q[j], q[j] = t;
    }
    start = 0;
  }
  player_set_queue(q, count, start);
  free(q);
}

/* ---------------------------------------------------------------- app flow */

typedef enum { SCR_SETUP, SCR_SIGNIN, SCR_PICK, SCR_COLLECTION, SCR_PLAYING, SCR_SETTINGS } Screen;
enum { PIVOT_COLLECTION, PIVOT_PLAYING, PIVOT_SETTINGS, PIVOT_COUNT };

static bool g_configured;
static bool g_picking;
static bool g_was_signed;
static int  g_pivot;
static int  g_pick_sel, g_pick_scroll;
static int  g_set_sel;
#define PICK_ROWS 10

static Screen current_screen(void) {
  if (g_picking) return SCR_PICK;
  if (g_settings.source == SOURCE_DRIVE) {
    if (!g_configured) return SCR_SETUP;
    if (auth_state() != AUTH_OK) return SCR_SIGNIN;
  }
  if (!source_ready()) return SCR_PICK;
  return g_pivot == PIVOT_PLAYING ? SCR_PLAYING : g_pivot == PIVOT_SETTINGS ? SCR_SETTINGS : SCR_COLLECTION;
}

static void open_picker(bool local) {
  g_pick_sel = g_pick_scroll = 0;
  g_picking  = true;
  picker_open(local);
}

static void restart_sync(void) {
  sync_stop();
  sync_start();
}

/* Gets the current music source going: sign in, pick a folder, or sync. */
static void ensure_source(void) {
  if (g_settings.source == SOURCE_LOCAL) {
    if (g_settings.local_path[0])
      restart_sync();
    else
      open_picker(true);
    return;
  }
  if (!g_configured) return; /* the setup screen explains */
  if (auth_state() != AUTH_OK) {
    if (auth_state() != AUTH_WAITING) auth_start_signin();
  } else if (g_settings.chosen) {
    restart_sync();
  } else {
    open_picker(false);
  }
}

static void use_local_source(void) {
  auth_stop();
  g_settings.source = SOURCE_LOCAL;
  settings_save();
  ensure_source();
}

static void pick_move(int delta) {
  int n = picker_count();
  g_pick_sel += delta;
  if (g_pick_sel >= n) g_pick_sel = n - 1;
  if (g_pick_sel < 0) g_pick_sel = 0;
  if (g_pick_sel < g_pick_scroll) g_pick_scroll = g_pick_sel;
  if (g_pick_sel >= g_pick_scroll + PICK_ROWS) g_pick_scroll = g_pick_sel - PICK_ROWS + 1;
}

/* Makes the folder shown in the picker the music folder and syncs it. */
static void pick_choose(void) {
  if (picker_loading()) return;
  if (picker_is_local()) {
    if (!picker_current_id()[0]) {
      toast("Open a folder first.");
      return;
    }
    snprintf(g_settings.local_path, sizeof g_settings.local_path, "%s", picker_current_id());
    g_settings.source = SOURCE_LOCAL;
    log_msg("settings: music folder is now %s", g_settings.local_path);
  } else {
    snprintf(g_settings.root_id, sizeof g_settings.root_id, "%s", picker_current_id());
    picker_path(g_settings.root_path, sizeof g_settings.root_path);
    g_settings.chosen = true;
    g_settings.source = SOURCE_DRIVE;
    log_msg("settings: music folder is now %s", g_settings.root_path);
  }
  if (!settings_save()) log_msg("settings: could not save settings.json");
  g_picking = false;
  g_pivot   = PIVOT_COLLECTION;
  restart_sync();
}

static void pick_cancel(void) {
  if (picker_is_local() && !g_settings.local_path[0]) {
    /* backing out of the first local pick returns to Google Drive */
    g_settings.source = SOURCE_DRIVE;
    settings_save();
    g_picking = false;
    ensure_source();
  } else if (source_ready()) {
    g_picking = false;
  }
}

/* ------------------------------------------------------------------ chrome */

static void sync_summary(char *out, size_t n) {
  out[0] = 0;
  bool local = g_settings.source == SOURCE_LOCAL;
  switch (g_sync.phase) {
  case SYNC_LISTING:
    snprintf(out, n, "%s  %d songs found", local ? "scanning folder" : "reading google drive",
             g_sync.listed);
    break;
  case SYNC_DOWNLOADING:
    if (g_sync.total == 0)
      snprintf(out, n, "reading tags");
    else
      snprintf(out, n, "downloading %d of %d  (%lld / %lld MB)", g_sync.done + g_sync.failed + 1,
               g_sync.total, (long long)(g_sync.bytes_done >> 20),
               (long long)(g_sync.bytes_total >> 20));
    break;
  case SYNC_DONE:
    if (g_sync.failed)
      snprintf(out, n, "%d files failed to download", g_sync.failed);
    else
      snprintf(out, n, "library up to date");
    break;
  case SYNC_ERROR:
    snprintf(out, n, "%s", g_sync.error);
    break;
  }
}

static void draw_wordmark(void) {
  int w = text(font(SEMI, 34), T()->a, MARGIN, 30, 0, "gu");
  text(font(SEMI, 34), T()->b, MARGIN + w, 30, 0, "zic");
}

/* The Zune-style row of big lowercase section names. */
static void draw_pivots(void) {
  static const char *const names[] = {"collection", "now playing", "settings"};
  char status[300];
  sync_summary(status, sizeof status);
  draw_wordmark();
  text_right(font(REGULAR, 22), g_sync.phase == SYNC_ERROR ? T()->b : T()->dim, W - MARGIN, 40, status);

  int x = MARGIN - 4;
  for (int i = 0; i < PIVOT_COUNT; i++) {
    SDL_Color c = i == g_pivot ? T()->text : mix(T()->bg, T()->dim, 0.55f);
    x += text(font(LIGHT, 84), c, x, 70, 0, names[i]) + 56;
  }
}

static void fmt_time(char *out, size_t n, double sec) {
  int s = sec > 0 ? (int)sec : 0;
  snprintf(out, n, "%d:%02d", s / 60, s % 60);
}

static void draw_playbar(const char *hints) {
  PlayerInfo pi;
  player_info(&pi);
  fill(0, BAR_TOP, W, H - BAR_TOP, T()->panel);
  if (pi.active) {
    char key[24], pos[32], dur[32], times[80], sub[600];
    album_key(pi.artist, pi.album, key, sizeof key);
    if (pi.dur > 0) grad(0, BAR_TOP, (int)(W * (pi.pos / pi.dur)), 5);
    draw_art(key, pi.path, pi.album, MARGIN, BAR_TOP + 25, 110);
    fmt_time(pos, sizeof pos, pi.pos);
    fmt_time(dur, sizeof dur, pi.dur);
    snprintf(times, sizeof times, "%s%s / %s", pi.paused ? "paused   " : "", pos, dur);
    snprintf(sub, sizeof sub, "%s  \xC2\xB7  %s", pi.artist, pi.album);
    text(font(SEMI, 32), T()->text, MARGIN + 136, BAR_TOP + 26, 1100, pi.title);
    text(font(REGULAR, 24), T()->dim, MARGIN + 136, BAR_TOP + 76, 1100, sub);
    text_right(font(LIGHT, 32), T()->text, W - MARGIN, BAR_TOP + 26, times);
  } else {
    text(font(LIGHT, 32), T()->dim, MARGIN, BAR_TOP + 40, 0, "nothing playing");
  }
  text_right(font(REGULAR, 20), T()->dim, W - MARGIN, BAR_TOP + 116, hints);
  draw_toast();
}

static void row_highlight(int x, int y, int w, int h, bool focused) {
  if (focused)
    grad(x, y, w, h);
  else
    fill(x, y, w, h, T()->panel);
}

/* -------------------------------------------------------------- collection */

#define ARTIST_X MARGIN
#define ARTIST_W 420
#define ALBUM_X 560
#define TILE 200
#define TILE_GAP 26
#define CELL_H 280
#define SONG_X 1290
#define SONG_W (W - MARGIN - SONG_X)

static void column_title(int x, const char *label, int count, bool focused) {
  char s[64];
  snprintf(s, sizeof s, "%s  %d", label, count);
  text(font(SEMI, 22), focused ? T()->a : T()->dim, x, LIST_TOP - 46, 0, s);
}

static void draw_collection(void) {
  draw_pivots();

  if (g_order_count == 0) {
    const char *msg = sync_running() ? "getting your music ready..."
                      : g_sync.phase == SYNC_ERROR ? "the library could not be read. open settings to try again."
                                                   : "no MP3 or FLAC files here yet. open settings to choose a folder.";
    text_center(font(LIGHT, 44), T()->dim, 500, msg);
    draw_playbar("L1 / R1: sections     Options: settings");
    return;
  }

  /* artists */
  column_title(ARTIST_X, "ARTISTS", g_artist_count, g_col == 0);
  for (int row = 0; row < ARTIST_ROWS; row++) {
    int i = g_artist_scroll + row;
    if (i > g_artist_count) break;
    int  y   = LIST_TOP + row * 52;
    bool sel = i == g_artist_sel;
    if (sel) row_highlight(ARTIST_X - 14, y, ARTIST_W + 14, 48, g_col == 0);
    SDL_Color c = sel && g_col == 0 ? T()->bg : T()->text;
    text(font(sel ? REGULAR : LIGHT, 30), c, ARTIST_X, y + 2, ARTIST_W - 14,
         i == 0 ? "all artists" : g_artists[i - 1].name);
  }

  /* albums */
  int first, count;
  album_range(&first, &count);
  column_title(ALBUM_X, "ALBUMS", count, g_col == 1);
  SDL_Rect clip = {ALBUM_X - 12, LIST_TOP - 10, ALBUM_COLS * (TILE + TILE_GAP) + 12, LIST_BOTTOM - LIST_TOP + 10};
  SDL_RenderSetClipRect(g_ren, &clip);
  for (int i = g_album_scroll * ALBUM_COLS; i < count; i++) {
    int row = i / ALBUM_COLS - g_album_scroll, col = i % ALBUM_COLS;
    if (row > 2) break;
    AlbumRow *al = &g_albums[first + i];
    int       x = ALBUM_X + col * (TILE + TILE_GAP), y = LIST_TOP + row * CELL_H;
    if (i == g_album_sel) row_highlight(x - 8, y - 8, TILE + 16, TILE + 16, g_col == 1);
    draw_art(al->key, g_lib->tracks[al->tracks[0]].path, al->name, x, y, TILE);
    text(font(REGULAR, 22), T()->text, x, y + TILE + 12, TILE, al->name);
    text(font(LIGHT, 20), T()->dim, x, y + TILE + 40, TILE, al->artist);
  }
  SDL_RenderSetClipRect(g_ren, NULL);

  /* songs */
  AlbumRow *al = current_album();
  column_title(SONG_X, "SONGS", al ? al->count : 0, g_col == 2);
  for (int row = 0; al && row < SONG_ROWS; row++) {
    int i = g_song_scroll + row;
    if (i >= al->count) break;
    const Track *t   = &g_lib->tracks[al->tracks[i]];
    int          y   = LIST_TOP + row * 48;
    bool         sel = i == g_song_sel;
    if (sel) row_highlight(SONG_X - 14, y, SONG_W + 14, 44, g_col == 2);
    SDL_Color c = sel && g_col == 2 ? T()->bg : T()->text;
    char      no[16] = "";
    if (t->track_no > 0) snprintf(no, sizeof no, "%d", t->track_no);
    text_right(font(LIGHT, 24), sel && g_col == 2 ? T()->bg : T()->dim, SONG_X + 34, y + 5, no);
    text(font(sel ? REGULAR : LIGHT, 26), c, SONG_X + 52, y + 3, SONG_W - 60, t->title);
  }

  draw_playbar("Cross: play     Square: pause     Triangle: shuffle all     L2 / R2: previous / next"
               "     L1 / R1: sections");
}

static void collection_move(int dx, int dy) {
  int first, count;
  album_range(&first, &count);
  if (g_col == 0) {
    if (dy) {
      int before = g_artist_sel;
      g_artist_sel += dy;
      clamp_selection();
      if (g_artist_sel != before) g_album_sel = g_album_scroll = g_song_sel = g_song_scroll = 0;
    } else if (dx > 0 && count > 0) {
      g_col = 1;
    }
  } else if (g_col == 1) {
    int before = g_album_sel;
    if (dy) {
      int next = g_album_sel + dy * ALBUM_COLS;
      if (next >= count && g_album_sel / ALBUM_COLS < (count - 1) / ALBUM_COLS) next = count - 1;
      if (next >= 0 && next < count) g_album_sel = next;
    } else if (dx < 0) {
      if (g_album_sel % ALBUM_COLS == 0)
        g_col = 0;
      else
        g_album_sel--;
    } else if (dx > 0) {
      if (g_album_sel % ALBUM_COLS == ALBUM_COLS - 1 || g_album_sel == count - 1)
        g_col = 2;
      else
        g_album_sel++;
    }
    if (g_album_sel != before) g_song_sel = g_song_scroll = 0;
  } else {
    if (dy)
      g_song_sel += dy;
    else if (dx < 0)
      g_col = 1;
  }
  clamp_selection();
}

static void collection_play(void) {
  if (g_col == 0) {
    if (g_artist_sel == 0) {
      play_tracks(g_order, g_order_count, 0, true);
    } else {
      ArtistRow *ar = &g_artists[g_artist_sel - 1];
      int        n  = 0;
      for (int i = 0; i < ar->count; i++) n += g_albums[ar->first + i].count;
      play_tracks(g_albums[ar->first].tracks, n, 0, false);
    }
    return;
  }
  AlbumRow *al = current_album();
  if (al) play_tracks(al->tracks, al->count, g_col == 2 ? g_song_sel : 0, false);
}

/* ------------------------------------------------------------- now playing */

static const char *const g_viz_names[VIZ_COUNT] = {"zune", "winamp spectrum", "winamp oscilloscope",
                                                   "winamp fire", "warp",  "radial", "lyrics",
                                                   "milkdrop", "ribbon", "nebula", "earth"};

/* The visualizer's name, with the preset's where it has presets. */
static const char *viz_label(void) {
  static char s[140];
  if (g_settings.visualizer == VIZ_WARP)
    snprintf(s, sizeof s, "warp \xC2\xB7 %s", warp_preset_name());
  else if (g_settings.visualizer == VIZ_MILK)
    snprintf(s, sizeof s, "milkdrop \xC2\xB7 %.64s%s", milk_preset_name(), milk_kept() ? " (kept)" : "");
  else
    snprintf(s, sizeof s, "%s", g_viz_names[g_settings.visualizer]);
  return s;
}

static void draw_progress(const PlayerInfo *pi, int x, int y, int w, SDL_Color fg, SDL_Color dim) {
  char pos[32], dur[32];
  fmt_time(pos, sizeof pos, pi->pos);
  fmt_time(dur, sizeof dur, pi->dur);
  fill(x, y, w, 6, (SDL_Color){70, 70, 78, 255});
  if (pi->dur > 0) grad(x, y, (int)(w * (pi->pos / pi->dur)), 6);
  text(font(LIGHT, 26), fg, x, y + 18, 0, pos);
  text_right(font(LIGHT, 26), dim, x + w, y + 18, dur);
}

/* ---- zune: a wall of album covers drifting behind the track ---- */

#define WALL_TILE 240
#define WALL_COLS 10
#define WALL_ROWS 5
#define WALL_W (WALL_COLS * WALL_TILE)
#define WALL_H (WALL_ROWS * WALL_TILE)

static SDL_Texture *g_wall;
static bool         g_wall_dirty = true;
static Uint32       g_wall_time;
static int          g_wall_missing, g_wall_theme = -1;
static float        g_wall_pos, g_name_pos;

/* The wall is drawn once into its own picture, already darkened, so that a
   frame only has to copy it: drawing fifty scaled covers and a see-through
   layer every frame was what made the screen stutter. */
static void build_wall(void) {
  if (!g_wall) {
    g_wall = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, WALL_W, WALL_H);
    if (!g_wall) return;
    SDL_SetTextureBlendMode(g_wall, SDL_BLENDMODE_NONE);
  }
  if (SDL_SetRenderTarget(g_ren, g_wall) != 0) return;
  fill(0, 0, WALL_W, WALL_H, T()->bg);
  int missing = 0;
  for (int row = 0; row < WALL_ROWS && g_album_count > 0; row++)
    for (int col = 0; col < WALL_COLS; col++) {
      int idx = (int)(((unsigned)col * 7u + (unsigned)row * 13u) % (unsigned)g_album_count);
      AlbumRow    *al  = &g_albums[idx];
      SDL_Texture *tex = art_get(al->key, g_lib->tracks[al->tracks[0]].path);
      if (!tex) {
        missing++;
        continue;
      }
      SDL_Rect dst = {col * WALL_TILE, row * WALL_TILE, WALL_TILE, WALL_TILE};
      SDL_SetTextureAlphaMod(tex, 255);
      SDL_RenderCopy(g_ren, tex, NULL, &dst);
    }
  SDL_Color veil = T()->bg;
  veil.a = 205;
  fill(0, 0, WALL_W, WALL_H, veil);
  SDL_SetRenderTarget(g_ren, NULL);
  g_wall_missing = missing;
  g_wall_time    = SDL_GetTicks();
  g_wall_theme   = g_settings.theme;
  g_wall_dirty   = false;
}

static void draw_playing_zune(const PlayerInfo *pi, const char *key) {
  /* rebuild when the library or theme changes, and while covers are still loading */
  if (!g_wall || g_wall_dirty || g_wall_theme != g_settings.theme ||
      (g_wall_missing && SDL_GetTicks() - g_wall_time > 2500))
    build_wall();

  /* Positions advance by a fixed step each frame, so the movement is even. */
  g_wall_pos += 0.5f;
  if (g_wall_pos >= WALL_W) g_wall_pos -= WALL_W;
  if (g_wall) {
    int off = (int)g_wall_pos;
    for (int x = -off; x < W; x += WALL_W) {
      SDL_Rect dst = {x, -60, WALL_W, WALL_H};
      SDL_RenderCopy(g_ren, g_wall, NULL, &dst);
    }
  }

  /* the artist's name, very large, sliding across */
  char big[300];
  lower(big, sizeof big, pi->artist);
  TTF_Font *huge = font(LIGHT, 190);
  int       bw   = text_width(huge, big) + 240;
  if (bw > 240) {
    g_name_pos += 1.0f;
    if (g_name_pos >= (float)bw) g_name_pos -= (float)bw;
    for (int x = -(int)g_name_pos; x < W; x += bw) text_a(huge, T()->text, x, 90, 0, big, 70);
  }

  if (g_settings.viz_full) return; /* the caption names the track instead */

  draw_art(key, pi->path, pi->album, MARGIN, 470, 400);
  int tx = MARGIN + 450;
  text(font(LIGHT, 84), T()->text, tx, 480, W - MARGIN - tx, pi->title);
  text(font(REGULAR, 40), T()->a, tx, 610, W - MARGIN - tx, pi->artist);
  text(font(LIGHT, 36), T()->dim, tx, 670, W - MARGIN - tx, pi->album);
  draw_progress(pi, tx, 790, W - MARGIN - tx, T()->text, T()->dim);
}

/* ---- winamp: one display with four styles, framed or filling the screen ---- */

static int g_px = 260, g_py = 150, g_pw = 1400, g_ph = 420; /* where the display is drawn */

static void viz_spectrum(void) {
  /* Classic analyser: a few wide bars of stacked blocks, green up to yellow
     and red, each with a cap that falls slowly. */
  enum { BARS = 24, LEVELS = 16 };
  const float *band = viz_bands(), *peak = viz_peaks();
  int          pitch = g_pw / (BARS + 1), bar_w = pitch * 5 / 7, seg = (g_ph - 70) / LEVELS;
  int          gap = seg / 5 + 1;
  int          x0 = g_px + (g_pw - (BARS * pitch - (pitch - bar_w))) / 2;
  int          base = g_py + g_ph - 34;
  for (int b = 0; b < BARS; b++) {
    int   from = b * VIZ_BANDS / BARS, to = (b + 1) * VIZ_BANDS / BARS;
    float v = 0, pk = 0;
    for (int k = from; k < to; k++) {
      if (band[k] > v) v = band[k];
      if (peak[k] > pk) pk = peak[k];
    }
    int lit = (int)(v * LEVELS + 0.5f), cap = (int)(pk * LEVELS + 0.5f);
    for (int l = 0; l < lit && l < LEVELS; l++) {
      SDL_Color c = l < 10 ? (SDL_Color){24, (Uint8)(150 + l * 8), 40, 255}
                    : l < 14 ? (SDL_Color){224, 204, 40, 255}
                             : (SDL_Color){226, 52, 40, 255};
      fill(x0 + b * pitch, base - (l + 1) * seg + gap, bar_w, seg - gap, c);
    }
    if (cap > LEVELS) cap = LEVELS;
    if (cap > 0) fill(x0 + b * pitch, base - cap * seg - gap - 1, bar_w, gap + 1, (SDL_Color){186, 192, 200, 255});
  }
}

static void viz_scope(void) {
  int          n;
  const float *wave = viz_wave(&n);
  int          mid = g_py + g_ph / 2, left = g_px + 30, span = g_pw - 60;
  int          thick = g_ph > 600 ? 2 : 1;
  fill(left, mid, span, 1, (SDL_Color){24, 60, 34, 255});
  SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_NONE);
  SDL_SetRenderDrawColor(g_ren, 70, 255, 130, 255);
  int px = left, py = mid;
  for (int i = 0; i < n; i++) {
    float v = wave[i] < -1 ? -1 : wave[i] > 1 ? 1 : wave[i];
    int   x = left + i * span / (n - 1), y = mid + (int)(v * (float)g_ph * 0.4f);
    if (i)
      for (int t = -thick; t <= thick; t++) SDL_RenderDrawLine(g_ren, px, py + t, x, y + t);
    px = x, py = y;
  }
}

static void viz_fire(void) {
  /* Smooth bars that burn from deep red at the foot to yellow at the tip. */
  const float *band = viz_bands(), *peak = viz_peaks();
  int          pitch = g_pw / (VIZ_BANDS + 1), bar_w = pitch * 3 / 4, slice = g_ph > 600 ? 10 : 6;
  int          x0 = g_px + (g_pw - (VIZ_BANDS * pitch - (pitch - bar_w))) / 2;
  int          base = g_py + g_ph - 30, full = g_ph - 70;
  for (int b = 0; b < VIZ_BANDS; b++) {
    int h = (int)(band[b] * (float)full);
    for (int y = 0; y < h; y += slice) {
      float     f = (float)y / (float)full;
      SDL_Color c = {(Uint8)(150 + 105 * (f * 2 > 1 ? 1 : f * 2)), (Uint8)(20 + 215 * f),
                     (Uint8)(10 + 90 * f * f), 255};
      fill(x0 + b * pitch, base - y - slice, bar_w, slice, c);
    }
    int cap = (int)(peak[b] * (float)full);
    if (cap > 4) fill(x0 + b * pitch, base - cap - 4, bar_w, 3, (SDL_Color){255, 240, 170, 255});
  }
}

/* The MilkDrop-style engine (warp.c) draws into a small picture, which is
   stretched over the display. Its height follows the display's shape. */
static void viz_warp(void) {
  static SDL_Texture *tex;
  static int          tw, th;
  int                 w = 480, h = w * g_ph / g_pw;
  if (h > 270) h = 270;
  if (h < 64) h = 64;
  if (!tex || tw != w || th != h) {
    if (tex) SDL_DestroyTexture(tex);
    tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
    if (!tex) return;
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_NONE);
    tw = w, th = h;
  }
  const unsigned char a[3] = {T()->a.r, T()->a.g, T()->a.b}, b[3] = {T()->b.r, T()->b.g, T()->b.b};
  const uint32_t     *px = warp_render(w, h, a, b);
  if (!px) return;
  SDL_UpdateTexture(tex, NULL, px, w * (int)sizeof(uint32_t));
  SDL_Rect to = {g_px, g_py, g_pw, g_ph};
  SDL_RenderCopy(g_ren, tex, NULL, &to);
}

/* Real MilkDrop presets (milk.c). The engine picks the picture's size. */
static void viz_milk(void) {
  static SDL_Texture *tex;
  static int          tw, th;
  int                 w = 0, h = 0;
  milk_use_gl(true);
  static bool forced;
  if (!forced && getenv("GUZIC_MILKPRESET")) milk_load_named(getenv("GUZIC_MILKPRESET")); /* developer aid */
  forced = true;
  const uint32_t     *px = milk_render((float)g_ph / (float)g_pw, &w, &h);
  gx_restore(); /* the engine drew with OpenGL directly */
  if (!px) {
    text_center(font(LIGHT, 30), T()->dim, g_py + g_ph / 2 - 20, "no MilkDrop presets could be loaded");
    return;
  }
  if (milk_gl_texture()) {
    SDL_Rect where = {g_px, g_py, g_pw, g_ph};
    gx_draw_gl_texture(milk_gl_texture(), &where, false);
    return;
  }
  if (!tex || tw != w || th != h) {
    if (tex) SDL_DestroyTexture(tex);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1"); /* smooth when stretched */
    tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    if (!tex) return;
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_NONE);
    tw = w, th = h;
  }
  SDL_UpdateTexture(tex, NULL, px, w * (int)sizeof(uint32_t));
  SDL_Rect to = {g_px, g_py, g_pw, g_ph};
  SDL_RenderCopy(g_ren, tex, NULL, &to);
}

/* The spectrum as spokes around the album cover, which swells with the bass. */
static void viz_radial(const PlayerInfo *pi, const char *key) {
  const float *band = viz_bands();
  float        bass = 0;
  for (int k = 0; k < 6; k++) bass += band[k];
  bass /= 6.0f;
  static float turn;
  turn += 0.0015f;
  float cx = (float)g_px + (float)g_pw / 2, cy = (float)g_py + (float)g_ph / 2;
  float r0 = (float)g_ph * 0.23f * (1.0f + bass * 0.10f), reach = (float)g_ph * 0.24f;
  const int spokes = VIZ_BANDS * 2;
  SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_NONE);
  for (int k = 0; k < spokes; k++) {
    int       bi = k < VIZ_BANDS ? k : spokes - 1 - k; /* mirrored, so the ring closes */
    float     ang = (float)k / (float)spokes * 6.2832f + turn - 1.5708f;
    float     ca = cosf(ang), sa = sinf(ang);
    float     r1 = r0 + 6 + band[bi] * reach;
    SDL_Color c = mix(T()->a, T()->b, (float)bi / (VIZ_BANDS - 1));
    SDL_SetRenderDrawColor(g_ren, c.r, c.g, c.b, 255);
    int thick = g_ph > 600 ? 4 : 2;
    for (float t = (float)-thick; t <= (float)thick; t += 0.5f) { /* lines side by side make a bar */
      float ox = -sa * t, oy = ca * t;
      SDL_RenderDrawLine(g_ren, (int)(cx + ca * (r0 + 6) + ox), (int)(cy + sa * (r0 + 6) + oy),
                         (int)(cx + ca * r1 + ox), (int)(cy + sa * r1 + oy));
    }
  }
  int side = (int)(r0 * 1.36f);
  draw_art(key, pi->path, pi->album, (int)cx - side / 2, (int)cy - side / 2, side);
}

static void draw_playing_winamp(const PlayerInfo *pi, const char *key) {
  bool full = g_settings.viz_full;
  if (full) {
    g_px = 0, g_py = 0, g_pw = W, g_ph = H;
    fill(0, 0, W, H, (SDL_Color){5, 7, 9, 255});
  } else {
    g_px = 260, g_py = 150, g_pw = 1400, g_ph = 420;
    fill(g_px - 3, g_py - 3, g_pw + 6, g_ph + 6, mix(T()->bg, T()->dim, 0.4f));
    fill(g_px, g_py, g_pw, g_ph, (SDL_Color){5, 7, 9, 255});
  }
  switch (g_settings.visualizer) {
  case VIZ_SCOPE:  viz_scope(); break;
  case VIZ_FIRE:   viz_fire(); break;
  case VIZ_WARP:   viz_warp(); break;
  case VIZ_MILK:   viz_milk(); break;
  case VIZ_RIBBON:
  case VIZ_NEBULA:
  case VIZ_EARTH: {
    const unsigned char a[3] = {T()->a.r, T()->a.g, T()->a.b}, b[3] = {T()->b.r, T()->b.g, T()->b.b};
    SDL_Rect            where = {g_px, g_py, g_pw, g_ph};
    vizgl_draw(g_settings.visualizer - VIZ_RIBBON, &where, a, b);
    break;
  }
  case VIZ_RADIAL: viz_radial(pi, key); break;
  default:         viz_spectrum(); break;
  }
  if (full) return;

  draw_art(key, pi->path, pi->album, g_px, 640, 240);
  int tx = g_px + 280, tw = g_px + g_pw - tx;
  text(font(SEMI, 48), T()->text, tx, 644, tw, pi->title);
  text(font(REGULAR, 32), T()->a, tx, 718, tw, pi->artist);
  text(font(LIGHT, 28), T()->dim, tx, 766, tw, pi->album);
  draw_progress(pi, tx, 836, tw, T()->text, T()->dim);
}

/* In full screen the track is named only for a few seconds: when the screen
   opens, when the song changes, and after a button press. */
static Uint32 g_caption_until;

static void show_caption(void) {
  g_caption_until = SDL_GetTicks() + 5000;
}

static void draw_caption(const PlayerInfo *pi, const char *key) {
  static char last[700];
  if (strcmp(last, pi->path)) {
    snprintf(last, sizeof last, "%s", pi->path);
    show_caption();
  }
  Uint32 now = SDL_GetTicks();
  if (pi->dur > 0) grad(0, H - 4, (int)(W * (pi->pos / pi->dur)), 4);
  if (now >= g_caption_until && !pi->paused) return;

  Uint32 left = pi->paused ? 5000 : g_caption_until - now;
  Uint8  alpha = left > 600 ? 255 : (Uint8)(left * 255 / 600); /* fade out at the end */
  SDL_Color back = {0, 0, 0, (Uint8)(alpha * 150 / 255)};
  fill(0, H - 170, W, 166, back);
  SDL_Texture *tex = art_get(key, pi->path);
  if (tex) {
    SDL_Rect dst = {MARGIN, H - 150, 120, 120};
    SDL_SetTextureAlphaMod(tex, alpha);
    SDL_RenderCopy(g_ren, tex, NULL, &dst);
    SDL_SetTextureAlphaMod(tex, 255);
  }
  char sub[600];
  snprintf(sub, sizeof sub, "%s  \xC2\xB7  %s", pi->artist, pi->album);
  int tx = MARGIN + (tex ? 150 : 0);
  text_a(font(SEMI, 40), (SDL_Color){240, 240, 244, 255}, tx, H - 146, W - 2 * MARGIN - 700, pi->title, alpha);
  text_a(font(LIGHT, 28), (SDL_Color){170, 174, 184, 255}, tx, H - 88, W - 2 * MARGIN - 700, sub, alpha);
  char hint[200];
  snprintf(hint, sizeof hint, "%s%s     Cross: exit full screen     up / down: style",
           pi->paused ? "paused     " : "", viz_label());
  int hw = text_width(font(REGULAR, 22), hint);
  text_a(font(REGULAR, 22), (SDL_Color){170, 174, 184, 255}, W - MARGIN - hw, H - 60, 0, hint, alpha);
}

/* ---- lyrics: the words of the song, scrolling in time with it ---- */

#define LYR_ROWS 2400
#define LYR_LINE_H 86

static char *g_row_text[LYR_ROWS];
static int   g_row_line[LYR_ROWS], g_row_count;

static void lyric_row(const char *text, size_t len, int line) {
  if (g_row_count == LYR_ROWS) return;
  char *t = malloc(len + 1);
  memcpy(t, text, len);
  t[len] = 0;
  g_row_text[g_row_count]   = t;
  g_row_line[g_row_count++] = line;
}

/* Breaks every lyric line into rows that fit the screen. */
static void lyric_rows(TTF_Font *f, int max_w) {
  for (int i = 0; i < g_row_count; i++) free(g_row_text[i]);
  g_row_count = 0;
  for (int l = 0; l < lyrics_count(); l++) {
    const char *text = lyrics_line(l)->text;
    if (!*text) {
      lyric_row(lyrics_synced() ? "\xC2\xB7  \xC2\xB7  \xC2\xB7" : "", lyrics_synced() ? 8 : 0, l);
      continue;
    }
    const char *start = text;
    while (*start) {
      /* take as many words as fit */
      const char *end = start, *fit = NULL;
      char        probe[1024];
      for (;;) {
        const char *next = end + strcspn(end, " ");
        size_t      n    = (size_t)(next - start);
        if (n >= sizeof probe) n = sizeof probe - 1;
        memcpy(probe, start, n);
        probe[n] = 0;
        if (text_width(f, probe) > max_w && fit) break;
        fit = next;
        if (!*next) break;
        end = next + 1;
      }
      lyric_row(start, (size_t)(fit - start), l);
      start = fit;
      while (*start == ' ') start++;
    }
  }
}

static void draw_playing_lyrics(const PlayerInfo *pi, const char *key) {
  /* the cover, enlarged and darkened, drawn once per song */
  static SDL_Texture *bg;
  static char         bg_key[24];
  static bool         bg_has_art;
  static Uint32       bg_time;
  if (!bg) bg = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, W, H);
  if (bg && (strcmp(bg_key, key) || (!bg_has_art && SDL_GetTicks() - bg_time > 1500))) {
    SDL_Texture *art = art_get(key, pi->path);
    if (SDL_SetRenderTarget(g_ren, bg) == 0) {
      fill(0, 0, W, H, T()->bg);
      if (art) {
        SDL_Rect dst = {0, (H - W) / 2, W, W};
        SDL_SetTextureAlphaMod(art, 255);
        SDL_RenderCopy(g_ren, art, NULL, &dst);
      }
      SDL_Color veil = T()->bg;
      veil.a = 222;
      fill(0, 0, W, H, veil);
      SDL_SetRenderTarget(g_ren, NULL);
    }
    snprintf(bg_key, sizeof bg_key, "%s", key);
    bg_has_art = art != NULL;
    bg_time    = SDL_GetTicks();
  }
  if (bg) {
    SDL_SetTextureBlendMode(bg, SDL_BLENDMODE_NONE);
    SDL_RenderCopy(g_ren, bg, NULL, NULL);
  }

  bool full   = g_settings.viz_full;
  int  bottom = full ? H - 40 : BAR_TOP - 20, centre = full ? H / 2 - 30 : (BAR_TOP - 20) / 2 + 20;
  lyrics_request(pi->path, pi->title, pi->artist, pi->album, pi->dur);

  if (lyrics_state() != LYRICS_READY) {
    const char *msg = lyrics_state() == LYRICS_MISSING ? "no lyrics found for this song" : "looking for lyrics...";
    text_center(font(LIGHT, 52), T()->dim, centre - 40, msg);
    if (lyrics_state() == LYRICS_MISSING && !g_settings.online_lyrics)
      text_center(font(LIGHT, 28), T()->dim, centre + 50,
                  "online lyrics are off. turn them on in settings to look songs up on lrclib.net.");
  } else {
    TTF_Font *f = font(REGULAR, 52);
    /* rebuild the rows when the lyrics change */
    static const LyricLine *shown;
    static int              shown_count;
    static float            scroll;
    bool                    fresh = shown != lyrics_line(0) || shown_count != lyrics_count();
    if (fresh) {
      shown       = lyrics_line(0);
      shown_count = lyrics_count();
      lyric_rows(f, W - 360);
    }

    int   current = -1; /* the lyric line being sung */
    float target;
    if (lyrics_synced()) {
      for (int l = 0; l < lyrics_count() && lyrics_line(l)->t <= pi->pos + 0.25; l++) current = l;
      int first = -1, last = -1;
      for (int r = 0; r < g_row_count; r++)
        if (g_row_line[r] == current) {
          if (first < 0) first = r;
          last = r;
        }
      target = first < 0 ? -1.0f : ((float)first + (float)last) / 2.0f;
    } else {
      target = pi->dur > 0 ? (float)(pi->pos / pi->dur) * (float)(g_row_count - 1) : 0;
    }
    if (fresh) scroll = target;
    scroll += (target - scroll) * 0.09f; /* ease toward the line being sung */

    for (int r = 0; r < g_row_count; r++) {
      float y = (float)centre + ((float)r - scroll) * LYR_LINE_H;
      if (y < 110 || y > (float)(bottom - LYR_LINE_H)) continue;
      float dist = (float)r - scroll;
      if (dist < 0) dist = -dist;
      bool  now   = lyrics_synced() && g_row_line[r] == current;
      int   alpha = now ? 255 : (int)(lyrics_synced() ? 150 : 235) - (int)(dist * 26);
      if (alpha < 28) alpha = 28;
      int w = text_width(f, g_row_text[r]);
      text_a(f, now ? T()->text : mix(T()->dim, T()->text, 0.45f), (W - w) / 2, (int)y, 0, g_row_text[r],
             (Uint8)alpha);
      if (now) grad((W - w) / 2, (int)y + 74, w, 3);
    }
    text_right(font(LIGHT, 20), T()->dim, W - MARGIN, 40, lyrics_source());
  }

  if (!full) {
    char hint[200];
    snprintf(hint, sizeof hint, "visualizer: lyrics (up / down)     Cross: full screen     Circle: back");
    draw_playbar(hint);
  }
}

static void draw_playing(void) {
  PlayerInfo pi;
  player_info(&pi);
  if (!pi.active) {
    draw_pivots();
    text_center(font(LIGHT, 44), T()->dim, 500, "nothing playing. pick something in the collection.");
    draw_playbar("L1 / R1: sections");
    return;
  }
  char key[24];
  album_key(pi.artist, pi.album, key, sizeof key);
  if (g_settings.visualizer == VIZ_ZUNE)
    draw_playing_zune(&pi, key);
  else if (g_settings.visualizer == VIZ_LYRICS)
    draw_playing_lyrics(&pi, key);
  else
    draw_playing_winamp(&pi, key);

  if (g_settings.viz_full) {
    draw_caption(&pi, key);
  } else if (g_settings.visualizer != VIZ_LYRICS) { /* lyrics draws the usual bar instead */
    char hint[320];
    bool presets = g_settings.visualizer == VIZ_WARP || g_settings.visualizer == VIZ_MILK;
    snprintf(hint, sizeof hint, "visualizer: %s (up / down)     %sCross: full screen     left / right: seek     Circle: back",
             viz_label(), g_settings.visualizer == VIZ_MILK ? (milk_kept() ? "L3: let presets change     R3: next preset     " : "L3: keep this preset     R3: next preset     ")
                          : presets ? "R3: next preset     " : "");
    text_right(font(REGULAR, 20), (SDL_Color){130, 134, 144, 255}, W - MARGIN, 1036, hint);
    if (pi.paused) text(font(SEMI, 24), T()->b, MARGIN, 1030, 0, "paused");
  }
  draw_toast();
}

/* ---------------------------------------------------------------- settings */

enum { SET_SOURCE, SET_FOLDER, SET_SYNC, SET_VIZ, SET_LYRICS, SET_THEME, SET_ART, SET_UPDATE, SET_SIGNOUT, SET_COUNT };

static void draw_settings(void) {
  draw_pivots();
  bool local = g_settings.source == SOURCE_LOCAL;
  for (int i = 0; i < SET_COUNT; i++) {
    const char *label = "", *hint = "";
    char        value[600] = "";
    switch (i) {
    case SET_SOURCE:
      label = "music source";
      snprintf(value, sizeof value, "%s", local ? "this console" : "google drive");
      hint = "where the music comes from";
      break;
    case SET_FOLDER:
      label = "music folder";
      snprintf(value, sizeof value, "%s",
               local ? (g_settings.local_path[0] ? g_settings.local_path : "not chosen")
                     : (g_settings.chosen ? g_settings.root_path : "not chosen"));
      hint = "choose a different folder";
      break;
    case SET_SYNC:
      label = local ? "rescan folder" : "sync now";
      sync_summary(value, sizeof value);
      hint = local ? "look for new and removed files" : "fetch new music from google drive";
      break;
    case SET_VIZ:
      label = "visualizer";
      snprintf(value, sizeof value, "%s", g_viz_names[g_settings.visualizer]);
      hint = "shown on the now playing screen";
      break;
    case SET_LYRICS:
      label = "online lyrics";
      snprintf(value, sizeof value, "%s", g_settings.online_lyrics ? "on, from lrclib.net" : "off");
      hint = "sends the title, artist and album of songs to lrclib.net to find their words";
      break;
    case SET_THEME:
      label = "theme";
      snprintf(value, sizeof value, "%s", T()->name);
      hint = "accent colours";
      break;
    case SET_ART:
      label = "album artwork";
      snprintf(value, sizeof value, "%s", local ? "from the files, then cover.jpg beside them"
                                                : "from the pictures inside the files");
      hint = "press to rebuild the artwork cache";
      break;
    case SET_UPDATE:
      label = "software update";
      snprintf(value, sizeof value, "%s", update_text());
      hint = "new versions come from the project's github releases";
      break;
    case SET_SIGNOUT:
      label = "google account";
      snprintf(value, sizeof value, "%s",
               !g_configured ? "not set up" : auth_state() == AUTH_OK ? "signed in" : "signed out");
      hint = "press to sign out";
      break;
    }
    int  y   = LIST_TOP - 6 + i * 68;
    bool sel = i == g_set_sel;
    if (sel) grad(MARGIN - 14, y, 8, 62);
    text(font(sel ? REGULAR : LIGHT, 36), T()->text, MARGIN + 14, y, 560, label);
    text(font(REGULAR, 28), sel ? T()->a : T()->dim, 700, y + 4, W - MARGIN - 700, value);
    if (sel) text(font(LIGHT, 20), T()->dim, 700, y + 40, W - MARGIN - 700, hint);
  }
  char about[200];
  snprintf(about, sizeof about, APP_NAME " " APP_VERSION "     %d artists   %d albums   %d songs",
           g_artist_count, g_album_count, g_order_count);
  text(font(LIGHT, 22), T()->dim, MARGIN, LIST_BOTTOM - 14, 0, about);
  draw_playbar("Cross: change     L1 / R1: sections");
}

static void settings_activate(void) {
  bool local = g_settings.source == SOURCE_LOCAL;
  switch (g_set_sel) {
  case SET_SOURCE:
    g_settings.source = local ? SOURCE_DRIVE : SOURCE_LOCAL;
    settings_save();
    ensure_source();
    break;
  case SET_FOLDER:
    if (!local && (!g_configured || auth_state() != AUTH_OK))
      ensure_source();
    else
      open_picker(local);
    break;
  case SET_SYNC:
    if (sync_running())
      toast("Already working on it.");
    else
      sync_start();
    break;
  case SET_VIZ:
    g_settings.visualizer = (g_settings.visualizer + 1) % VIZ_COUNT;
    settings_save();
    break;
  case SET_LYRICS:
    g_settings.online_lyrics = !g_settings.online_lyrics;
    settings_save();
    break;
  case SET_THEME:
    g_settings.theme = (g_settings.theme + 1) % THEME_COUNT;
    settings_save();
    break;
  case SET_ART:
    art_clear_cache();
    toast("Artwork will be rebuilt.");
    break;
  case SET_UPDATE:
    update_activate();
    break;
  case SET_SIGNOUT:
    if (auth_state() == AUTH_OK) {
      sync_stop();
      auth_signout();
      g_was_signed = false;
      if (!local) auth_start_signin();
      toast("Signed out of Google.");
    }
    break;
  }
}

/* -------------------------------------------------- setup, sign-in, picker */

static void draw_setup(void) {
  draw_wordmark();
  text(font(LIGHT, 84), T()->text, MARGIN - 4, 70, 0, "welcome");
  text(font(LIGHT, 40), T()->text, MARGIN, 330, 0, "Google Drive is not set up on this console yet.");
  text(font(LIGHT, 30), T()->dim, MARGIN, 410, 0,
       "It needs a config.json with client_id, client_secret and redirect_uri (see the README).");
  text(font(LIGHT, 30), T()->dim, MARGIN, 460, 0, "Copy it into the GuZic folder and start GuZic again.");
  text(font(REGULAR, 34), T()->a, MARGIN, 600, 0, "Options: play music from a folder on this console instead");
}

static void draw_signin(void) {
  draw_wordmark();
  text(font(LIGHT, 84), T()->text, MARGIN - 4, 70, 0, "sign in");
  if (auth_state() != AUTH_WAITING) {
    text(font(LIGHT, 44), T()->b, MARGIN, 380, 0, "Sign-in could not start");
    text(font(LIGHT, 32), T()->dim, MARGIN, 460, 0, auth_error());
    text(font(REGULAR, 28), T()->dim, MARGIN, 560, 0, "Cross: try again     Options: use a folder on this console");
    return;
  }
  const char *url = auth_signin_url();
  uint8_t     qr[qrcodegen_BUFFER_LEN_MAX], tmp[qrcodegen_BUFFER_LEN_MAX];
  if (qrcodegen_encodeText(url, tmp, qr, qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN,
                           qrcodegen_VERSION_MAX, qrcodegen_Mask_AUTO, true)) {
    int             size = qrcodegen_getSize(qr), quiet = 4;
    int             cell = 520 / (size + quiet * 2);
    int             side = cell * (size + quiet * 2);
    int             x0 = MARGIN + 8, y0 = 300;
    const SDL_Color white = {255, 255, 255, 255}, black = {0, 0, 0, 255};
    grad(x0 - 8, y0 - 8, side + 16, side + 16);
    fill(x0, y0, side, side, white);
    for (int y = 0; y < size; y++)
      for (int x = 0; x < size; x++)
        if (qrcodegen_getModule(qr, x, y))
          fill(x0 + (x + quiet) * cell, y0 + (y + quiet) * cell, cell, cell, black);
  }
  int tx = 760;
  text(font(LIGHT, 48), T()->text, tx, 300, 0, "Sign in with Google");
  text(font(LIGHT, 32), T()->dim, tx, 400, 0, "1.  Connect your phone to the same Wi-Fi as this console.");
  text(font(LIGHT, 32), T()->dim, tx, 456, 0, "2.  Scan the code with your phone's camera.");
  text(font(LIGHT, 32), T()->dim, tx, 512, 0, "3.  Choose your Google account and allow read access.");
  text(font(LIGHT, 26), T()->dim, tx, 620, 0, "Or open this address on your phone:");
  text(font(REGULAR, 32), T()->a, tx, 660, 0, url);
  text(font(LIGHT, 26), T()->dim, tx, 780, 0, "GuZic only ever reads from your Drive.");
  text(font(REGULAR, 24), T()->dim, tx, 840, 0, "Options: use a folder on this console instead");
}

static void draw_pick(void) {
  char path[700];
  picker_path(path, sizeof path);
  bool local = picker_is_local();
  draw_wordmark();
  text(font(LIGHT, 84), T()->text, MARGIN - 4, 70, 0, "music folder");
  text(font(REGULAR, 26), T()->a, MARGIN, 200, W - 2 * MARGIN, path);

  int n = picker_count();
  if (picker_loading()) {
    text_center(font(LIGHT, 40), T()->dim, 500, "reading google drive...");
  } else if (picker_error()[0]) {
    text_center(font(LIGHT, 40), T()->b, 470, picker_error());
    text_center(font(REGULAR, 26), T()->dim, 540, "Cross: try again");
  } else if (n == 0) {
    text_center(font(LIGHT, 40), T()->dim, 500, "no folders inside this one");
  }
  for (int row = 0; row < PICK_ROWS; row++) {
    int i = g_pick_scroll + row;
    if (i >= n) break;
    int  y   = LIST_TOP + row * 60;
    bool sel = i == g_pick_sel;
    if (sel) grad(MARGIN - 14, y, W - 2 * MARGIN + 28, 54);
    text(font(sel ? REGULAR : LIGHT, 34), sel ? T()->bg : T()->text, MARGIN + 6, y + 2,
         W - 2 * MARGIN - 20, picker_name(i));
  }

  fill(0, BAR_TOP, W, H - BAR_TOP, T()->panel);
  char        use[800];
  const char *leaf = strrchr(path, '/');
  if (picker_current_id()[0])
    snprintf(use, sizeof use, "Triangle: use \"%s\"",
             local ? (leaf && leaf[1] ? leaf + 1 : path) : (leaf && leaf[1] ? leaf + 2 : path));
  else
    snprintf(use, sizeof use, "%s", local ? "Open a folder, then press Triangle to use it"
                                          : "Triangle: use my whole Drive");
  text(font(SEMI, 32), T()->text, MARGIN, BAR_TOP + 26, W - 2 * MARGIN, use);
  text(font(LIGHT, 24), T()->dim, MARGIN, BAR_TOP + 76, W - 2 * MARGIN,
       "MP3 and FLAC files in the chosen folder, and in the folders inside it, become your library.");
  text_right(font(REGULAR, 20), T()->dim, W - MARGIN, BAR_TOP + 116,
             "Cross: open folder     Circle: back     Triangle: choose");
  draw_toast();
}

/* ------------------------------------------------------------------- input */

typedef enum {
  ACT_NONE, ACT_UP, ACT_DOWN, ACT_LEFT, ACT_RIGHT, ACT_OK, ACT_BACK, ACT_PAUSE, ACT_SHUFFLE,
  ACT_PREV, ACT_NEXT, ACT_PIVOT_PREV, ACT_PIVOT_NEXT, ACT_OPTIONS, ACT_VIZ, ACT_PRESET, ACT_KEEP
} Action;

static Action key_action(SDL_Keycode k) {
  switch (k) {
  case SDLK_UP:           return ACT_UP;
  case SDLK_DOWN:         return ACT_DOWN;
  case SDLK_LEFT:         return ACT_LEFT;
  case SDLK_RIGHT:        return ACT_RIGHT;
  case SDLK_RETURN:       return ACT_OK;
  case SDLK_BACKSPACE:    return ACT_BACK;
  case SDLK_SPACE:        return ACT_PAUSE;
  case SDLK_r:            return ACT_SHUFFLE;
  case SDLK_LEFTBRACKET:  return ACT_PREV;
  case SDLK_RIGHTBRACKET: return ACT_NEXT;
  case SDLK_TAB:          return ACT_PIVOT_NEXT;
  case SDLK_o:            return ACT_OPTIONS;
  case SDLK_v:            return ACT_VIZ;
  case SDLK_n:            return ACT_PRESET;
  case SDLK_k:            return ACT_KEEP;
  default:                return ACT_NONE;
  }
}

static Action button_action(Uint8 b) {
  switch (b) {
  case SDL_CONTROLLER_BUTTON_DPAD_UP:       return ACT_UP;
  case SDL_CONTROLLER_BUTTON_DPAD_DOWN:     return ACT_DOWN;
  case SDL_CONTROLLER_BUTTON_DPAD_LEFT:     return ACT_LEFT;
  case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:    return ACT_RIGHT;
  case SDL_CONTROLLER_BUTTON_A:             return ACT_OK;
  case SDL_CONTROLLER_BUTTON_B:             return ACT_BACK;
  case SDL_CONTROLLER_BUTTON_X:             return ACT_PAUSE;
  case SDL_CONTROLLER_BUTTON_Y:             return ACT_SHUFFLE;
  case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:  return ACT_PIVOT_PREV;
  case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return ACT_PIVOT_NEXT;
  case SDL_CONTROLLER_BUTTON_START:         return ACT_OPTIONS;
  case SDL_CONTROLLER_BUTTON_TOUCHPAD:
  case SDL_CONTROLLER_BUTTON_BACK:          return ACT_VIZ;
  case SDL_CONTROLLER_BUTTON_RIGHTSTICK:    return ACT_PRESET;
  case SDL_CONTROLLER_BUTTON_LEFTSTICK:     return ACT_KEEP;
  default:                                  return ACT_NONE;
  }
}

static void cycle_viz(int delta) {
  g_settings.visualizer = (g_settings.visualizer + delta + VIZ_COUNT) % VIZ_COUNT;
  settings_save();
}

static void do_action(Action a) {
  if (a == ACT_NONE) return;
  Screen scr = current_screen();
  show_caption(); /* any button brings the full-screen caption back for a moment */

  if (scr == SCR_SETUP || scr == SCR_SIGNIN) {
    if (a == ACT_OPTIONS)
      use_local_source();
    else if (a == ACT_OK && scr == SCR_SIGNIN && auth_state() != AUTH_WAITING)
      auth_start_signin();
    return;
  }

  if (scr == SCR_PICK) {
    switch (a) {
    case ACT_UP:    pick_move(-1); break;
    case ACT_DOWN:  pick_move(1); break;
    case ACT_LEFT:  pick_move(-PICK_ROWS); break;
    case ACT_RIGHT: pick_move(PICK_ROWS); break;
    case ACT_OK:
      if (picker_error()[0])
        picker_retry();
      else
        picker_enter(g_pick_sel);
      g_pick_sel = g_pick_scroll = 0;
      break;
    case ACT_BACK:
      if (picker_loading()) break;
      if (picker_up())
        g_pick_sel = g_pick_scroll = 0;
      else
        pick_cancel();
      break;
    case ACT_SHUFFLE: pick_choose(); break; /* Triangle */
    default: break;
    }
    return;
  }

  /* everywhere in the main screens */
  switch (a) {
  case ACT_PAUSE:      player_toggle_pause(); return;
  case ACT_PREV:       player_prev(); return;
  case ACT_NEXT:       player_next(); return;
  case ACT_SHUFFLE:    play_tracks(g_order, g_order_count, 0, true); return;
  case ACT_PIVOT_PREV: g_pivot = (g_pivot + PIVOT_COUNT - 1) % PIVOT_COUNT; return;
  case ACT_PIVOT_NEXT: g_pivot = (g_pivot + 1) % PIVOT_COUNT; return;
  case ACT_OPTIONS:    g_pivot = g_pivot == PIVOT_SETTINGS ? PIVOT_COLLECTION : PIVOT_SETTINGS; return;
  case ACT_VIZ:        cycle_viz(1); return;
  case ACT_KEEP: /* L3: stay on this MilkDrop preset, or let them change again */
    if (g_settings.visualizer == VIZ_MILK) milk_keep(-1);
    return;
  case ACT_PRESET:
    if (g_settings.visualizer == VIZ_MILK) milk_next_preset();
    if (g_settings.visualizer == VIZ_WARP) warp_next_preset();
    return;
  default: break;
  }

  if (scr == SCR_COLLECTION) {
    switch (a) {
    case ACT_UP:    collection_move(0, -1); break;
    case ACT_DOWN:  collection_move(0, 1); break;
    case ACT_LEFT:  collection_move(-1, 0); break;
    case ACT_RIGHT: collection_move(1, 0); break;
    case ACT_OK:    collection_play(); break;
    case ACT_BACK:
      if (g_col > 0) g_col--;
      break;
    default: break;
    }
  } else if (scr == SCR_PLAYING) {
    switch (a) {
    case ACT_UP:    cycle_viz(-1); break;
    case ACT_DOWN:  cycle_viz(1); break;
    case ACT_LEFT:  player_seek_rel(-10); break;
    case ACT_RIGHT: player_seek_rel(10); break;
    case ACT_OK: /* Cross: the visualizer alone, or with the track details */
      g_settings.viz_full = !g_settings.viz_full;
      settings_save();
      break;
    case ACT_BACK:
      if (g_settings.viz_full) {
        g_settings.viz_full = false;
        settings_save();
      } else {
        g_pivot = PIVOT_COLLECTION;
      }
      break;
    default: break;
    }
  } else if (scr == SCR_SETTINGS) {
    switch (a) {
    case ACT_UP:
      if (g_set_sel > 0) g_set_sel--;
      break;
    case ACT_DOWN:
      if (g_set_sel < SET_COUNT - 1) g_set_sel++;
      break;
    case ACT_OK:
    case ACT_RIGHT: settings_activate(); break;
    case ACT_BACK:  g_pivot = PIVOT_COLLECTION; break;
    default: break;
    }
  }
}

/* -------------------------------------------------------------------- main */

static Action script_action(char c) {
  switch (c) {
  case 'U': return ACT_UP;
  case 'D': return ACT_DOWN;
  case 'L': return ACT_LEFT;
  case 'R': return ACT_RIGHT;
  case 'X': return ACT_OK;
  case 'B': return ACT_BACK;
  case 'N': return ACT_PIVOT_NEXT;
  case 'P': return ACT_PIVOT_PREV;
  case 'O': return ACT_OPTIONS;
  case 'T': return ACT_SHUFFLE;
  case 'V': return ACT_VIZ;
  case 'M': return ACT_PRESET;
  case 'K': return ACT_KEEP;
  default:  return ACT_NONE;
  }
}

int main(int argc, char *argv[]) {
#ifdef DT_APP
  /* As its own app: read-only files come from the app's folder (/app0), and
     everything writable lives beside the config in /data/homebrew. */
  const char *config_path = "/data/homebrew/GuZic/config.json";
  snprintf(g_cfg.assets_dir, sizeof g_cfg.assets_dir, "/app0/assets");
  snprintf(g_cfg.data_dir, sizeof g_cfg.data_dir, "/data/homebrew/GuZic/data");
  make_dir("/data/homebrew/GuZic");
  argc = 1; /* the system's launch arguments are not ours */
#else
  const char *config_path = "config.json";
  snprintf(g_cfg.assets_dir, sizeof g_cfg.assets_dir, "assets");
  snprintf(g_cfg.data_dir, sizeof g_cfg.data_dir, "data");
#endif
  bool        windowed = false;
  const char *selftest = NULL; /* developer aid: play a script, save a BMP, exit */
  const char *script   = "";

  for (int i = 1; i < argc; i++) {
    const char *v = i + 1 < argc ? argv[i + 1] : NULL;
    if (!strcmp(argv[i], "--assets") && v)
      snprintf(g_cfg.assets_dir, sizeof g_cfg.assets_dir, "%s", argv[++i]);
    else if (!strcmp(argv[i], "--data") && v)
      snprintf(g_cfg.data_dir, sizeof g_cfg.data_dir, "%s", argv[++i]);
    else if (!strcmp(argv[i], "--config") && v)
      config_path = argv[++i];
    else if (!strcmp(argv[i], "--windowed"))
      windowed = true;
    else if (!strcmp(argv[i], "--selftest") && v)
      selftest = argv[++i];
    else if (!strcmp(argv[i], "--script") && v)
      script = argv[++i];
    else {
      fprintf(stderr, "usage: %s [--assets DIR] [--data DIR] [--config FILE] [--windowed]\n", argv[0]);
      return 2;
    }
  }

  signal(SIGPIPE, SIG_IGN); /* a launcher relaying our output may hang up */
  make_dir(g_cfg.data_dir);
  log_open();
  log_msg(APP_NAME " " APP_VERSION " starting (assets=%s data=%s)", g_cfg.assets_dir, g_cfg.data_dir);
  g_configured = config_load(config_path);
  if (!g_configured) log_msg("config: %s is missing or incomplete", config_path);
  settings_load();

  SDL_SetMainReady();
  /* On the console the screen belongs to the graphics kit, not to SDL. */
#ifdef DT_APP
  const Uint32 video = 0;
#else
  const Uint32 video = SDL_INIT_VIDEO;
#endif
  if (SDL_Init(video | SDL_INIT_EVENTS | SDL_INIT_TIMER | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
    log_msg("SDL_Init failed: %s", SDL_GetError());
    return 1;
  }
  if (TTF_Init() != 0) {
    log_msg("TTF_Init failed: %s", TTF_GetError());
    return 1;
  }
  g_ren = gx_init(APP_NAME, W, H, windowed, selftest != NULL);
  if (!g_ren) return 1;

  srand((unsigned)time(NULL));
  http_init();
  player_init();
  art_init(g_ren);

  g_lib = lib_load();
  build_index();
  if (g_settings.source == SOURCE_DRIVE && g_configured) auth_load();
  g_was_signed = auth_state() == AUTH_OK;
  ensure_source();
  update_check(); /* quietly, so a new version can be announced */
  {
    /* Developer aid: a file named "glbench" in the data folder has the app
       time the graphics chip's operations at start-up. */
    char  bench[600];
    data_path(bench, sizeof bench, "glbench");
    char *flag = read_file(bench, NULL);
    if (flag || getenv("GUZIC_GLBENCH")) {
      free(flag);
      remove(bench);
      gl_benchmark(W, H);
    }
  }
  if (getenv("GUZIC_MILKCHECK")) { /* developer aid: which presets load on the graphics chip */
    milk_use_gl(true);
    milk_check_dir(getenv("GUZIC_MILKCHECK"));
    return 0;
  }
  {
    /* Developer aid: a file named "milkbench" in the data folder has the
       MilkDrop engine time a spread of presets at start-up. */
    char  bench[600];
    data_path(bench, sizeof bench, "milkbench");
    char *flag = read_file(bench, NULL);
    if (flag) {
      free(flag);
      remove(bench);
      milk_benchmark(24, 90);
    }
  }
  bool update_told = false;

  bool     running    = true;
  Action   held       = ACT_NONE;
  uint32_t held_next  = 0;
  int      last_phase = g_sync.phase, last_done = g_sync.done;
  size_t   script_pos = 0, script_len = strlen(script);
  uint32_t shot_frame = 0;

  double perf_sum = 0, perf_worst = 0;
  int    perf_frames = 0;

  while (running) {
    PlayerInfo now;
    player_info(&now);
    bool      lively = current_screen() == SCR_PLAYING && now.active;
    Uint64    frame_start = SDL_GetPerformanceCounter();
    SDL_Event ev;
    /* while a visualizer runs, frames follow one another without waiting */
    bool have = lively ? SDL_PollEvent(&ev) : SDL_WaitEventTimeout(&ev, 50);
    while (have) {
      switch (ev.type) {
      case SDL_QUIT:
        running = false;
        break;
      case SDL_CONTROLLERDEVICEADDED:
        SDL_GameControllerOpen(ev.cdevice.which);
        break;
      case SDL_KEYDOWN:
        if (ev.key.keysym.sym == SDLK_ESCAPE) running = false;
        do_action(key_action(ev.key.keysym.sym));
        break;
      case SDL_CONTROLLERBUTTONDOWN: {
        Action a = button_action(ev.cbutton.button);
        do_action(a);
        if (a == ACT_UP || a == ACT_DOWN || a == ACT_LEFT || a == ACT_RIGHT) {
          held      = a;
          held_next = SDL_GetTicks() + 400;
        }
        break;
      }
      case SDL_CONTROLLERBUTTONUP:
        if (button_action(ev.cbutton.button) == held) held = ACT_NONE;
        break;
      case SDL_CONTROLLERAXISMOTION: {
        /* Triggers arrive as axes: L2 / R2 are previous / next track. */
        static bool down[2];
        int         which = ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT ? 0
                            : ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT ? 1 : -1;
        if (which < 0) break;
        bool pressed = ev.caxis.value > 20000;
        if (pressed && !down[which]) do_action(which ? ACT_NEXT : ACT_PREV);
        if (pressed || ev.caxis.value < 8000) down[which] = pressed;
        break;
      }
      }
      have = SDL_PollEvent(&ev);
    }

    if (held != ACT_NONE && SDL_GetTicks() >= held_next) {
      do_action(held);
      held_next = SDL_GetTicks() + 80;
    }

    /* React to background work. */
    bool signed_in = auth_state() == AUTH_OK;
    if (signed_in && !g_was_signed) {
      auth_stop();
      if (g_settings.source == SOURCE_DRIVE) ensure_source();
    }
    if (!signed_in && g_was_signed && g_configured && g_settings.source == SOURCE_DRIVE) {
      toast("Google sign-in expired.");
      auth_start_signin();
    }
    g_was_signed = signed_in;

    Library *fresh = sync_take_library();
    if (fresh) {
      lib_free(g_lib);
      g_lib = fresh;
      build_index();
      g_wall_dirty = true;
    } else if (last_phase != g_sync.phase || (last_done != g_sync.done && g_frame % 40 == 0)) {
      build_index();
    }
    last_phase = g_sync.phase;
    if (g_frame % 40 == 0) last_done = g_sync.done;

    if (!update_told && update_state() == UPDATE_AVAILABLE) {
      toast("A new version of GuZic is ready in settings.");
      update_told = true;
    }

    /* Developer aid: a file named "quit" in the data folder (put there over
       FTP) closes the app, so a new build can be started without the pad. */
    if (g_frame % 30 == 0) {
      char quit[600];
      data_path(quit, sizeof quit, "quit");
      if (remove(quit) == 0) {
        log_msg("quit file found");
        running = false;
      }
    }

    g_frame++;
    art_pump();
    viz_update();
    fill(0, 0, W, H, T()->bg);
    switch (current_screen()) {
    case SCR_SETUP:      draw_setup(); break;
    case SCR_SIGNIN:     draw_signin(); break;
    case SCR_PICK:       draw_pick(); break;
    case SCR_COLLECTION: draw_collection(); break;
    case SCR_PLAYING:    draw_playing(); break;
    case SCR_SETTINGS:   draw_settings(); break;
    }

    if (selftest) {
      /* one scripted button every 6 frames once things have settled, then a
         screenshot a little after the last one */
      if (g_frame >= 30 && g_frame % 6 == 0 && script_pos < script_len)
        do_action(script_action(script[script_pos++]));
      if (script_pos >= script_len && !shot_frame) shot_frame = g_frame + 45;
      if (shot_frame && g_frame >= shot_frame) {
        SDL_Surface *shot = SDL_CreateRGBSurfaceWithFormat(0, W, H, 24, SDL_PIXELFORMAT_BGR24);
        SDL_RenderReadPixels(g_ren, NULL, SDL_PIXELFORMAT_BGR24, shot->pixels, shot->pitch);
        SDL_SaveBMP(shot, selftest);
        SDL_FreeSurface(shot);
        PlayerInfo pi;
        player_info(&pi);
        log_msg("selftest: artists=%d albums=%d songs=%d active=%d title=%s artist=%s pos=%.2f",
                g_artist_count, g_album_count, g_order_count, pi.active, pi.title, pi.artist, pi.pos);
        running = false;
      }
    }
    double drawn_ms = (double)(SDL_GetPerformanceCounter() - frame_start) * 1000.0 /
                      (double)SDL_GetPerformanceFrequency();
    SDL_RenderPresent(g_ren);

    if (lively) {
      /* Hold about 60 frames a second where presenting doesn't already wait
         for the screen, and note how long frames take: the log is the only
         view of the console's speed from a development machine. */
      double ms = (double)(SDL_GetPerformanceCounter() - frame_start) * 1000.0 /
                  (double)SDL_GetPerformanceFrequency();
      if (ms < 14.0) SDL_Delay((Uint32)(16.0 - ms));
      static double drawn_sum;
      static int    commands;
      perf_sum += ms, drawn_sum += drawn_ms, commands += gx_stats();
      if (ms > perf_worst) perf_worst = ms;
      if (++perf_frames == 300) {
        log_msg("perf: %s: %.1f ms a frame (%.1f to draw, the rest waiting for the screen), worst %.1f, %d drawing commands a frame",
                viz_label(), perf_sum / perf_frames, drawn_sum / perf_frames, perf_worst, commands / perf_frames);
        drawn_sum = 0, commands = 0;
        perf_sum = perf_worst = 0;
        perf_frames = 0;
      }
    }
  }

  log_msg("shutting down");
  auth_stop();
  picker_close();
  lyrics_shutdown();
  milk_shutdown();
  update_shutdown();
  sync_stop();
  player_shutdown();
  art_shutdown();
  gx_shutdown();
  TTF_Quit();
  SDL_Quit();
  return 0;
}
