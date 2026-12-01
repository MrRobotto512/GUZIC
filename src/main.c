#ifndef __ANDROID__ /* there, SDL's own start-up calls main */
#define SDL_MAIN_HANDLED
#endif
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

/* On a screen with more dots than the 1920 x 1080 the app is laid out in
   (a tablet), letters are made at the screen's size and drawn smaller, so
   they stay sharp. 1 everywhere else. */
static float g_ts = 1;

static TTF_Font *font(int weight, int size) {
  static struct {
    int       weight, size;
    TTF_Font *f;
  } cache[48];
  static const char *const files[] = {"NotoSans-Light.ttf", "NotoSans-Regular.ttf",
                                      "NotoSans-SemiBold.ttf"};
  for (int i = 0; i < 48; i++) {
    if (cache[i].size && cache[i].weight == weight && cache[i].size == size) return cache[i].f;
    if (!cache[i].size) {
      char path[700];
      snprintf(path, sizeof path, "%s/%s", g_cfg.assets_dir, files[weight]);
      cache[i].weight = weight;
      cache[i].size   = size;
      cache[i].f      = TTF_OpenFont(path, (int)((float)size * g_ts + 0.5f));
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
  int      lw  = (int)((float)e->w / g_ts + 0.5f), lh = (int)((float)e->h / g_ts + 0.5f);
  int      w   = max_w > 0 && lw > max_w ? max_w : lw;
  SDL_Rect src = {0, 0, w == lw ? e->w : (int)((float)w * g_ts), e->h}, dst = {x, y, w, lh};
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
  return (int)ceilf((float)w / g_ts);
}

static void text_center(TTF_Font *f, SDL_Color col, int y, const char *s) {
  text(f, col, (W - text_width(f, s)) / 2, y, 0, s);
}

static void text_right(TTF_Font *f, SDL_Color col, int right, int y, const char *s) {
  text(f, col, right - text_width(f, s), y, 0, s);
}

/* ------------------------------------------------------------------- touch */

/* With a finger (or a mouse) there is no selection to move about: things are
   pressed where they are. While a screen is drawn, everything that can be
   pressed leaves a note of where it is and what it does; a touch is then
   looked up in the notes of the frame before. Later notes lie on top. */

typedef enum {
  ACT_NONE, ACT_UP, ACT_DOWN, ACT_LEFT, ACT_RIGHT, ACT_OK, ACT_BACK, ACT_PAUSE, ACT_SHUFFLE,
  ACT_PREV, ACT_NEXT, ACT_PIVOT_PREV, ACT_PIVOT_NEXT, ACT_OPTIONS, ACT_VIZ, ACT_PRESET, ACT_KEEP
} Action;

static bool g_touch; /* show the controls a finger needs, and take notes for them */

enum { HIT_PIVOT = 1, HIT_ACT, HIT_ARTIST, HIT_ALBUM, HIT_SONG, HIT_KEY, HIT_FOUND, HIT_PICK, HIT_SET, HIT_VOL,
       HIT_SHUFFLE, HIT_FULL, HIT_LIST, HIT_EQ }; /* the last two are dragged, the rest tapped */
enum { LIST_ARTIST, LIST_ALBUM, LIST_SONG, LIST_FOUND, LIST_PICK };

typedef struct {
  SDL_Rect r;
  int      kind, arg, step; /* step: for a list, the height of a row */
} Hit;

static Hit g_hits[512];
static int g_hit_n;

static void hit_step(int x, int y, int w, int h, int kind, int arg, int step) {
  if (!g_touch || g_hit_n >= (int)(sizeof g_hits / sizeof g_hits[0])) return;
  g_hits[g_hit_n++] = (Hit){{x, y, w, h}, kind, arg, step};
}

static void hit(int x, int y, int w, int h, int kind, int arg) {
  hit_step(x, y, w, h, kind, arg, 0);
}

static SDL_Color button_back(void) {
  SDL_Color c = mix(T()->panel, T()->dim, 0.3f);
  c.a = 235;
  return c;
}

/* A button with a word on it. */
static void tbutton(int x, int y, int w, int h, const char *label, int kind, int arg) {
  TTF_Font *f = font(REGULAR, 26);
  fill(x, y, w, h, button_back());
  text(f, T()->text, x + (w - text_width(f, label)) / 2, y + (h - 38) / 2, 0, label);
  hit(x, y, w, h, kind, arg);
}

/* A triangle pointing right (dir 1) or left (-1). */
static void tri(int x, int y, int size, int dir, SDL_Color c) {
  for (int i = 0; i < size; i += 2) {
    int h = size * (dir > 0 ? size - i : i + 2) / size;
    fill(x + i, y + (size - h) / 2, 2, h, c);
  }
}

/* Previous, play or pause, next: three buttons side by side, 324 wide. */
static void transport(int x, int y, bool playing) {
  static const Action acts[3] = {ACT_PREV, ACT_PAUSE, ACT_NEXT};
  SDL_Color           c = T()->text;
  for (int i = 0; i < 3; i++) {
    int bx = x + i * 112, gx = bx + 32, gy = y + 24;
    fill(bx, y, 100, 84, button_back());
    if (i == 0) {
      fill(gx, gy, 6, 36, c);
      tri(gx + 6, gy, 30, -1, c);
    } else if (i == 2) {
      tri(gx, gy, 30, 1, c);
      fill(gx + 30, gy, 6, 36, c);
    } else if (playing) {
      fill(gx + 4, gy, 10, 36, c);
      fill(gx + 22, gy, 10, 36, c);
    } else {
      tri(gx + 3, gy, 34, 1, c);
    }
    hit(bx, y, 100, 84, HIT_ACT, acts[i]);
  }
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

static void search_run(void);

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
    search_run();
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
  search_run(); /* what was found points into the index just rebuilt */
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

/* ------------------------------------------------------------------- sound */

static const struct {
  const char *name;
  int         db[EQ_BANDS]; /* 31 Hz, then an octave up each time, to 16 kHz */
} g_eq_presets[] = {
    {"flat", {0}},
    {"bass boost", {6, 5, 4, 2, 0, 0, 0, 0, 0, 0}},
    {"treble boost", {0, 0, 0, 0, 0, 1, 2, 4, 5, 6}},
    {"rock", {5, 4, 3, 1, -1, -1, 1, 3, 4, 5}},
    {"pop", {-1, 0, 2, 4, 5, 4, 2, 0, -1, -1}},
    {"hip hop", {5, 5, 3, 1, -1, -1, 1, 0, 2, 3}},
    {"electronic", {5, 4, 1, 0, -2, 1, 1, 2, 4, 5}},
    {"jazz", {3, 3, 1, 2, -1, -1, 0, 1, 3, 4}},
    {"classical", {4, 3, 2, 1, 0, 0, 0, 1, 2, 3}},
    {"vocal", {-3, -2, 0, 2, 4, 4, 3, 1, 0, -1}},
    {"loudness", {6, 4, 1, 0, -1, -1, 0, 1, 4, 5}},
    {"custom", {0}},
};
#define EQ_PRESETS ((int)(sizeof g_eq_presets / sizeof g_eq_presets[0]))
#define EQ_CUSTOM (EQ_PRESETS - 1)

static Uint32 g_save_at; /* settings changed by something held down are saved once it stops */
static bool   g_eq_open; /* the equalizer, opened from settings */
static int    g_eq_sel;

static const int *eq_gains(void) {
  int p = g_settings.eq_preset;
  if (p < 0 || p >= EQ_PRESETS) p = g_settings.eq_preset = 0;
  return p == EQ_CUSTOM ? g_settings.eq : g_eq_presets[p].db;
}

static void eq_apply(void) {
  player_set_eq(eq_gains());
  g_save_at = SDL_GetTicks() + 800;
}

static void eq_preset(int p) {
  g_settings.eq_preset = (p + EQ_PRESETS) % EQ_PRESETS;
  eq_apply();
}

/* Moving a slider turns whatever was playing into the custom setting. */
static void eq_nudge(int band, int delta) {
  if (g_settings.eq_preset != EQ_CUSTOM) {
    memcpy(g_settings.eq, eq_gains(), sizeof g_settings.eq);
    g_settings.eq_preset = EQ_CUSTOM;
  }
  int v = g_settings.eq[band] + delta;
  g_settings.eq[band] = v < -12 ? -12 : v > 12 ? 12 : v;
  eq_apply();
}

static float  g_rstick;         /* the right stick, up and down: -1 to 1 */
static float  g_vol = -1;       /* the volume with its fraction, while the stick moves it */
static Uint32 g_vol_show_until;

static void volume_set(float v) {
  g_vol = v < 0 ? 0 : v > 100 ? 100 : v;
  int whole = (int)(g_vol + 0.5f);
  if (whole != g_settings.volume) {
    g_settings.volume = whole;
    player_set_volume(whole);
    g_save_at = SDL_GetTicks() + 800;
  }
  g_vol_show_until = SDL_GetTicks() + 1600;
}

static void volume_step(int delta) {
  volume_set((float)(g_settings.volume + delta));
}

static void volume_run(float dt) {
  float push = (fabsf(g_rstick) - 0.3f) / 0.7f;
  if (push <= 0) return;
  if (push > 1) push = 1;
  if (g_vol < 0 || (int)(g_vol + 0.5f) != g_settings.volume) g_vol = (float)g_settings.volume;
  volume_set(g_vol + (g_rstick < 0 ? 1.0f : -1.0f) * (12.0f + 68.0f * push * push) * dt);
}

static void draw_volume(void) {
  if (SDL_GetTicks() >= g_vol_show_until) return;
  char num[16];
  int  x = W - MARGIN - 440, y = 22, bar = 220;
  snprintf(num, sizeof num, "%d", g_settings.volume);
  fill(x, y, 440, 64, T()->panel);
  text(font(LIGHT, 26), T()->text, x + 22, y + 13, 0, "volume");
  fill(x + 136, y + 29, bar, 6, mix(T()->panel, T()->dim, 0.5f));
  if (g_settings.volume > 0) grad(x + 136, y + 29, bar * g_settings.volume / 100, 6);
  text_right(font(REGULAR, 26), T()->text, x + 418, y + 13, num);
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

typedef enum { SCR_SETUP, SCR_SIGNIN, SCR_PICK, SCR_COLLECTION, SCR_SEARCH, SCR_PLAYING, SCR_SETTINGS, SCR_EQ } Screen;
enum { PIVOT_COLLECTION, PIVOT_SEARCH, PIVOT_PLAYING, PIVOT_SETTINGS, PIVOT_COUNT };

static bool g_configured;
static bool g_picking;
static bool g_signing; /* the Google sign-in screen, asked for from settings */
static bool g_was_signed;
static int  g_pivot;
static int  g_pick_sel, g_pick_scroll;
static int  g_set_sel;
#define PICK_ROWS 10

static Screen current_screen(void) {
  if (g_picking) return SCR_PICK;
  if (g_signing) return g_configured ? SCR_SIGNIN : SCR_SETUP;
  if (!source_ready()) return SCR_PICK;
  if (g_pivot == PIVOT_SETTINGS && g_eq_open) return SCR_EQ;
  return g_pivot == PIVOT_PLAYING ? SCR_PLAYING : g_pivot == PIVOT_SETTINGS ? SCR_SETTINGS
         : g_pivot == PIVOT_SEARCH ? SCR_SEARCH : SCR_COLLECTION;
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

/* Gets the current music source going: pick a folder, or sync. Music on this
   console is where everyone starts; Google Drive is added from settings. */
static void ensure_source(void) {
  if (g_settings.source == SOURCE_DRIVE) {
    if (g_configured && auth_state() == AUTH_OK) {
      if (g_settings.chosen)
        restart_sync();
      else
        open_picker(false);
      return;
    }
    /* Not signed in. What was downloaded before still plays; signing in
       again is in settings. With nothing downloaded, fall back to folders. */
    if (g_settings.chosen && g_configured) return;
    g_settings.source = SOURCE_LOCAL;
    settings_save();
  }
  if (g_settings.local_path[0])
    restart_sync();
  else
    open_picker(true);
}

/* Shows the Google sign-in screen. The music source only changes to Google
   Drive once the sign-in has worked, so backing out changes nothing. */
static void begin_signin(void) {
  g_signing = true;
  if (g_configured && auth_state() != AUTH_WAITING) auth_start_signin();
}

static void cancel_signin(void) {
  g_signing = false;
  auth_stop();
}

static void use_drive_source(void) {
  if (!g_configured || auth_state() != AUTH_OK) {
    begin_signin();
    return;
  }
  g_settings.source = SOURCE_DRIVE;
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
  if (picker_is_local() && !g_settings.local_path[0] && g_settings.chosen) {
    /* backing out of the first local pick returns to Google Drive */
    g_settings.source = SOURCE_DRIVE;
    settings_save();
    g_picking = false;
    ensure_source();
  } else if (!picker_is_local() && !g_settings.chosen && g_settings.source == SOURCE_DRIVE) {
    /* backing out of the first Drive pick returns to this console's folders */
    g_picking = false;
    g_settings.source = SOURCE_LOCAL;
    settings_save();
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
  static const char *const names[] = {"collection", "search", "now playing", "settings"};
  char status[300];
  sync_summary(status, sizeof status);
  draw_wordmark();
  text_right(font(REGULAR, 22), g_sync.phase == SYNC_ERROR ? T()->b : T()->dim, W - MARGIN, 40, status);

  int x = MARGIN - 4;
  for (int i = 0; i < PIVOT_COUNT; i++) {
    SDL_Color c = i == g_pivot ? T()->text : mix(T()->bg, T()->dim, 0.55f);
    int w = text(font(LIGHT, 84), c, x, 70, 0, names[i]);
    hit(x - 24, 56, w + 48, 130, HIT_PIVOT, i);
    x += w + 56;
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
    text(font(SEMI, 32), T()->text, MARGIN + 136, BAR_TOP + 26, g_touch ? 690 : 1100, pi.title);
    text(font(REGULAR, 24), T()->dim, MARGIN + 136, BAR_TOP + 76, g_touch ? 690 : 1100, sub);
    text_right(font(LIGHT, 32), T()->text, W - MARGIN, BAR_TOP + 26, times);
  } else {
    text(font(LIGHT, 32), T()->dim, MARGIN, BAR_TOP + 40, 0, "nothing playing");
  }
  if (g_touch) { /* the song opens now playing; buttons instead of the reminder of which button does what */
    hit(0, BAR_TOP, 920, H - BAR_TOP, HIT_PIVOT, PIVOT_PLAYING);
    if (g_order_count > 0) tbutton(940, BAR_TOP + 44, 190, 84, "shuffle all", HIT_SHUFFLE, 0);
    if (pi.active) transport(1150, BAR_TOP + 44, !pi.paused);
  } else {
    text_right(font(REGULAR, 20), T()->dim, W - MARGIN, BAR_TOP + 116, hints);
  }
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

static float  g_scroll_rate;    /* rows a second the left stick is asking for */
static Uint32 g_scroll_fast_at; /* when it last asked for a lot */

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
  hit_step(ARTIST_X - 14, LIST_TOP, ARTIST_W + 28, LIST_BOTTOM - LIST_TOP, HIT_LIST, LIST_ARTIST, 52);
  for (int row = 0; row < ARTIST_ROWS; row++) {
    int i = g_artist_scroll + row;
    if (i > g_artist_count) break;
    int  y   = LIST_TOP + row * 52;
    bool sel = i == g_artist_sel;
    hit(ARTIST_X - 14, y, ARTIST_W + 14, 52, HIT_ARTIST, i);
    if (sel) row_highlight(ARTIST_X - 14, y, ARTIST_W + 14, 48, g_col == 0);
    SDL_Color c = sel && g_col == 0 ? T()->bg : T()->text;
    text(font(sel ? REGULAR : LIGHT, 30), c, ARTIST_X, y + 2, ARTIST_W - 14,
         i == 0 ? "all artists" : g_artists[i - 1].name);
  }

  /* albums */
  int first, count;
  album_range(&first, &count);
  column_title(ALBUM_X, "ALBUMS", count, g_col == 1);
  hit_step(ALBUM_X - 12, LIST_TOP, ALBUM_COLS * (TILE + TILE_GAP) + 12, LIST_BOTTOM - LIST_TOP, HIT_LIST, LIST_ALBUM, CELL_H);
  SDL_Rect clip = {ALBUM_X - 12, LIST_TOP - 10, ALBUM_COLS * (TILE + TILE_GAP) + 12, LIST_BOTTOM - LIST_TOP + 10};
  SDL_RenderSetClipRect(g_ren, &clip);
  for (int i = g_album_scroll * ALBUM_COLS; i < count; i++) {
    int row = i / ALBUM_COLS - g_album_scroll, col = i % ALBUM_COLS;
    if (row > 2) break;
    AlbumRow *al = &g_albums[first + i];
    int       x = ALBUM_X + col * (TILE + TILE_GAP), y = LIST_TOP + row * CELL_H;
    hit(x - 8, y - 8, TILE + 16, y + CELL_H > LIST_BOTTOM ? LIST_BOTTOM - y + 8 : CELL_H - 8, HIT_ALBUM, i);
    if (i == g_album_sel) row_highlight(x - 8, y - 8, TILE + 16, TILE + 16, g_col == 1);
    draw_art(al->key, g_lib->tracks[al->tracks[0]].path, al->name, x, y, TILE);
    text(font(REGULAR, 22), T()->text, x, y + TILE + 12, TILE, al->name);
    text(font(LIGHT, 20), T()->dim, x, y + TILE + 40, TILE, al->artist);
  }
  SDL_RenderSetClipRect(g_ren, NULL);

  /* songs */
  AlbumRow *al = current_album();
  column_title(SONG_X, "SONGS", al ? al->count : 0, g_col == 2);
  hit_step(SONG_X - 14, LIST_TOP, SONG_W + 28, LIST_BOTTOM - LIST_TOP, HIT_LIST, LIST_SONG, 48);
  for (int row = 0; al && row < SONG_ROWS; row++) {
    int i = g_song_scroll + row;
    if (i >= al->count) break;
    const Track *t   = &g_lib->tracks[al->tracks[i]];
    int          y   = LIST_TOP + row * 48;
    bool         sel = i == g_song_sel;
    hit(SONG_X - 14, y, SONG_W + 14, 48, HIT_SONG, i);
    if (sel) row_highlight(SONG_X - 14, y, SONG_W + 14, 44, g_col == 2);
    SDL_Color c = sel && g_col == 2 ? T()->bg : T()->text;
    char      no[16] = "";
    if (t->track_no > 0) snprintf(no, sizeof no, "%d", t->track_no);
    text_right(font(LIGHT, 24), sel && g_col == 2 ? T()->bg : T()->dim, SONG_X + 34, y + 5, no);
    text(font(sel ? REGULAR : LIGHT, 26), c, SONG_X + 52, y + 3, SONG_W - 60, t->title);
  }

  /* While a long list flies past, the letter it has reached. */
  if (g_col < 2 && SDL_GetTicks() - g_scroll_fast_at < 500 && g_scroll_fast_at) {
    const char *name = g_col == 0 ? (g_artist_sel > 0 ? g_artists[g_artist_sel - 1].name : "")
                       : al ? (g_artist_sel > 0 ? al->name : al->artist) : "";
    char letter[8] = "";
    int  n = name[0] ? 1 : 0;
    while (n && (name[n] & 0xC0) == 0x80 && n < 4) n++;
    memcpy(letter, name, (size_t)n);
    if (n == 1) letter[0] = (char)toupper((unsigned char)letter[0]);
    if (n) {
      TTF_Font *f = font(LIGHT, 190);
      grad((W - 300) / 2, 400, 300, 300);
      text(f, T()->bg, (W - text_width(f, letter)) / 2, 420, 0, letter);
    }
  }

  draw_playbar("Cross: play     Triangle: shuffle all     L2 / R2: previous / next     L3: search"
               "     Left stick: fast scroll     L1 / R1: sections");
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

/* ------------------------------------------------------------------ search */

enum { FIND_ARTIST, FIND_ALBUM, FIND_SONG };
typedef struct {
  int kind, index; /* an artist in g_artists, an album in g_albums, or a song's place in g_order */
} Found;

#define FIND_MAX 4000
#define FIND_ROWS 13
#define KEY_COLS 6
#define KEY_CHARS 36 /* then three wide keys: space, delete, clear */

static const char g_keys[KEY_CHARS + 1] = "abcdefghijklmnopqrstuvwxyz1234567890";
static char       g_query[48];
static Found     *g_found;
static int        g_found_count;
static int        g_find_focus; /* 0 the keyboard, 1 the results */
static int        g_key_sel, g_find_sel, g_find_scroll;

/* A name as the search sees it: lower case, accents and apostrophes gone,
   other punctuation turned into spaces. */
static void fold(char *out, size_t n, const char *s) {
  static const char plain[] = /* U+00C0 to U+00FF */
      "aaaaaaaceeeeiiiidnooooo*ouuuuypsaaaaaaaceeeeiiiidnooooo/ouuuuypy";
  size_t o = 0;
  for (const unsigned char *p = (const unsigned char *)s; *p && o + 2 < n; p++) {
    if (*p == 0xC3 && p[1] >= 0x80 && p[1] <= 0xBF) {
      char c = plain[*++p - 0x80];
      out[o++] = isalpha((unsigned char)c) ? c : ' ';
    } else if (*p == 0xE2 && p[1] == 0x80 && (p[2] == 0x98 || p[2] == 0x99)) {
      p += 2; /* a curly apostrophe */
    } else if (*p == '\'' || *p == '.') {
      /* "don't" is found by "dont", "R.E.M." by "rem" */
    } else if (*p < 0x80) {
      out[o++] = isalnum(*p) ? (char)tolower(*p) : ' ';
    } else {
      out[o++] = (char)*p;
    }
  }
  out[o] = 0;
}

/* How well a name answers the search: 0 it starts with the first word, 1 one
   of its words does, 2 the words are in there somewhere, -1 they are not.
   Every word has to be in `all` (the name and what it belongs to). */
static int find_score(const char *name, const char *all, char words[][48], int count) {
  for (int i = 0; i < count; i++)
    if (!strstr(all, words[i])) return -1;
  const char *at = strstr(name, words[0]);
  if (at == name) return 0;
  for (; at; at = strstr(at + 1, words[0]))
    if (at[-1] == ' ') return 1;
  return 2;
}

static void search_run(void) {
  g_found_count = 0;
  char words[8][48], copy[48];
  int  count = 0;
  snprintf(copy, sizeof copy, "%s", g_query);
  for (char *w = strtok(copy, " "); w && count < 8; w = strtok(NULL, " "))
    snprintf(words[count++], sizeof words[0], "%s", w);

  if (count && g_order_count) {
    if (!g_found) g_found = malloc(FIND_MAX * sizeof(Found));
    signed char *score = malloc((size_t)g_order_count + 1);
    const int    sizes[3] = {g_artist_count, g_album_count, g_order_count};
    char         name[400], all[1200];
    for (int kind = 0; kind < 3; kind++) {
      for (int i = 0; i < sizes[kind]; i++) {
        const char *also[2] = {NULL, NULL};
        if (kind == FIND_ARTIST) {
          fold(name, sizeof name, g_artists[i].name);
        } else if (kind == FIND_ALBUM) {
          fold(name, sizeof name, g_albums[i].name);
          also[0] = g_albums[i].artist;
        } else {
          const Track *t = &g_lib->tracks[g_order[i]];
          fold(name, sizeof name, t->title);
          also[0] = t->artist, also[1] = t->album;
        }
        size_t used = strlen(name);
        memcpy(all, name, used + 1);
        for (int k = 0; k < 2 && also[k]; k++) {
          all[used++] = ' ';
          fold(all + used, 400, also[k]);
          used += strlen(all + used);
        }
        score[i] = (signed char)find_score(name, all, words, count);
      }
      /* the closest answers of each kind first */
      for (int want = 0; want < 3; want++)
        for (int i = 0; i < sizes[kind] && g_found_count < FIND_MAX; i++)
          if (score[i] == want) g_found[g_found_count++] = (Found){kind, i};
    }
    free(score);
  }

  if (g_find_sel >= g_found_count) g_find_sel = g_found_count - 1;
  if (g_find_sel < 0) g_find_sel = 0;
  if (g_find_scroll > g_find_sel) g_find_scroll = g_find_sel;
  if (g_found_count == 0) g_find_focus = 0;
}

/* A character to add, 8 to rub the last one out, 0 to clear. */
static void search_type(int c) {
  size_t n = strlen(g_query);
  if (c == 0)
    g_query[0] = 0;
  else if (c == 8) {
    if (n) g_query[n - 1] = 0;
  } else if (n + 1 < sizeof g_query && !(c == ' ' && (n == 0 || g_query[n - 1] == ' '))) {
    g_query[n]     = (char)c;
    g_query[n + 1] = 0;
  }
  g_find_sel = g_find_scroll = 0;
  search_run();
}

static int album_of(int place) { /* the album holding this place in g_order */
  for (int i = 0; i < g_album_count; i++) {
    int first = (int)(g_albums[i].tracks - g_order);
    if (place >= first && place < first + g_albums[i].count) return i;
  }
  return 0;
}

static int artist_of(int album) {
  for (int i = 0; i < g_artist_count; i++)
    if (album >= g_artists[i].first && album < g_artists[i].first + g_artists[i].count) return i;
  return 0;
}

static void search_play(void) {
  if (g_find_sel >= g_found_count) return;
  Found f = g_found[g_find_sel];
  if (f.kind == FIND_ARTIST) {
    ArtistRow *ar = &g_artists[f.index];
    int        n  = 0;
    for (int i = 0; i < ar->count; i++) n += g_albums[ar->first + i].count;
    play_tracks(g_albums[ar->first].tracks, n, 0, false);
  } else if (f.kind == FIND_ALBUM) {
    play_tracks(g_albums[f.index].tracks, g_albums[f.index].count, 0, false);
  } else { /* the song, and then the rest of its album */
    AlbumRow *al = &g_albums[album_of(f.index)];
    play_tracks(al->tracks, al->count, f.index - (int)(al->tracks - g_order), false);
  }
}

static void search_move(int dx, int dy) {
  if (g_find_focus == 1) {
    if (dx < 0) g_find_focus = 0;
    g_find_sel += dy;
    if (g_find_sel >= g_found_count) g_find_sel = g_found_count - 1;
    if (g_find_sel < 0) g_find_sel = 0;
    if (g_find_sel < g_find_scroll) g_find_scroll = g_find_sel;
    if (g_find_sel >= g_find_scroll + FIND_ROWS) g_find_scroll = g_find_sel - FIND_ROWS + 1;
    return;
  }
  bool to_results = false;
  if (g_key_sel < KEY_CHARS) {
    int row = g_key_sel / KEY_COLS, col = g_key_sel % KEY_COLS;
    if (dy < 0 && row > 0) g_key_sel -= KEY_COLS;
    if (dy > 0) g_key_sel = row < KEY_CHARS / KEY_COLS - 1 ? g_key_sel + KEY_COLS : KEY_CHARS + col / 2;
    if (dx < 0 && col > 0) g_key_sel--;
    if (dx > 0) {
      if (col < KEY_COLS - 1)
        g_key_sel++;
      else
        to_results = true;
    }
  } else {
    int k = g_key_sel - KEY_CHARS;
    if (dy < 0) g_key_sel = KEY_CHARS - KEY_COLS + k * 2;
    if (dx < 0 && k > 0) g_key_sel--;
    if (dx > 0) {
      if (k < 2)
        g_key_sel++;
      else
        to_results = true;
    }
  }
  if (to_results && g_found_count > 0) g_find_focus = 1;
}

static void search_press(void) {
  if (g_key_sel < KEY_CHARS)
    search_type(g_keys[g_key_sel]);
  else
    search_type(g_key_sel == KEY_CHARS ? ' ' : g_key_sel == KEY_CHARS + 1 ? 8 : 0);
}

/* A typed key on a real keyboard; false when it is not one for the search box. */
static bool search_key(SDL_Keycode k) {
  if (k == SDLK_BACKSPACE)
    search_type(8);
  else if (k == SDLK_SPACE || (k >= SDLK_a && k <= SDLK_z) || (k >= SDLK_0 && k <= SDLK_9))
    search_type((int)k);
  else
    return false;
  return true;
}

#define KEY_X MARGIN
#define KEY_Y (LIST_TOP + 20)
#define KEY_W 76
#define KEY_H 68
#define FIND_X 640
#define FIND_W (W - MARGIN - FIND_X)

static void draw_search(void) {
  draw_pivots();

  /* what has been typed */
  TTF_Font   *qf    = font(LIGHT, 40);
  const int   box_w = KEY_COLS * KEY_W - 8;
  const char *shown = g_query;
  while (*shown && text_width(qf, shown) > box_w - 16) shown++;
  int tw = 0;
  if (g_query[0])
    tw = text(qf, T()->text, KEY_X, LIST_TOP - 62, 0, shown);
  else
    text(font(LIGHT, 30), T()->dim, KEY_X + 12, LIST_TOP - 52, 0, "search your music");
  if (g_find_focus == 0 && SDL_GetTicks() / 500 % 2 == 0) fill(KEY_X + tw + 3, LIST_TOP - 52, 3, 40, T()->a);
  grad(KEY_X, LIST_TOP, box_w, 3);

  /* the keyboard */
  static const char *const wide[3] = {"space", "delete", "clear"};
  for (int i = 0; i < KEY_CHARS + 3; i++) {
    bool big = i >= KEY_CHARS;
    int  col = big ? (i - KEY_CHARS) * 2 : i % KEY_COLS, row = big ? KEY_CHARS / KEY_COLS : i / KEY_COLS;
    int  x = KEY_X + col * KEY_W, y = KEY_Y + row * KEY_H, w = (big ? 2 : 1) * KEY_W - 8, h = KEY_H - 8;
    bool sel = i == g_key_sel;
    hit(x, y, w + 8, h + 8, HIT_KEY, i);
    if (sel && g_find_focus == 0)
      grad(x, y, w, h);
    else
      fill(x, y, w, h, sel ? mix(T()->panel, T()->dim, 0.35f) : T()->panel);
    char one[2] = {big ? 0 : g_keys[i], 0};
    const char *label = big ? wide[i - KEY_CHARS] : one;
    TTF_Font   *f = font(big ? REGULAR : LIGHT, big ? 24 : 32);
    text(f, sel && g_find_focus == 0 ? T()->bg : T()->text, x + (w - text_width(f, label)) / 2,
         y + (big ? 11 : 5), 0, label);
  }

  /* the results */
  column_title(FIND_X, "RESULTS", g_found_count, g_find_focus == 1);
  hit_step(FIND_X - 14, LIST_TOP, FIND_W + 28, LIST_BOTTOM - LIST_TOP, HIT_LIST, LIST_FOUND, 48);
  if (!g_query[0])
    text(font(LIGHT, 36), T()->dim, FIND_X, LIST_TOP + 8, 0, "type part of an artist, album or song name");
  else if (g_found_count == 0)
    text(font(LIGHT, 36), T()->dim, FIND_X, LIST_TOP + 8, 0, "nothing in your library matches");
  for (int row = 0; row < FIND_ROWS; row++) {
    int i = g_find_scroll + row;
    if (i >= g_found_count) break;
    Found        f   = g_found[i];
    int          y   = LIST_TOP + row * 48;
    bool         sel = i == g_find_sel, lit = sel && g_find_focus == 1;
    hit(FIND_X - 14, y, FIND_W + 14, 48, HIT_FOUND, i);
    AlbumRow    *al  = &g_albums[f.kind == FIND_ARTIST ? g_artists[f.index].first
                                 : f.kind == FIND_ALBUM ? f.index : album_of(f.index)];
    const char  *name, *kind;
    char         detail[400];
    if (f.kind == FIND_ARTIST) {
      name = g_artists[f.index].name, kind = "artist";
      snprintf(detail, sizeof detail, "%d album%s", g_artists[f.index].count, g_artists[f.index].count == 1 ? "" : "s");
    } else if (f.kind == FIND_ALBUM) {
      name = al->name, kind = "album";
      snprintf(detail, sizeof detail, "%s", al->artist);
    } else {
      name = g_lib->tracks[g_order[f.index]].title, kind = "song";
      snprintf(detail, sizeof detail, "%s  \xC2\xB7  %s", al->artist, al->name);
    }
    if (sel) row_highlight(FIND_X - 14, y, FIND_W + 14, 44, g_find_focus == 1);
    draw_art(al->key, g_lib->tracks[al->tracks[0]].path, NULL, FIND_X, y + 2, 40);
    text(font(sel ? REGULAR : LIGHT, 26), lit ? T()->bg : T()->text, FIND_X + 56, y + 3, 560, name);
    text(font(REGULAR, 20), lit ? T()->bg : T()->a, FIND_X + 640, y + 9, 70, kind);
    text(font(LIGHT, 24), lit ? T()->bg : T()->dim, FIND_X + 720, y + 5, FIND_W - 730, detail);
  }

  draw_playbar(g_find_focus == 0
                   ? "Cross: type     Square: delete     Triangle: space     Right: results     Circle: back"
                     "     L1 / R1: sections"
                   : "Cross: play     Triangle: show in collection     Left stick: fast scroll     Circle: keyboard"
                     "     L1 / R1: sections");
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
  if (!g_touch) text_a(font(REGULAR, 22), (SDL_Color){170, 174, 184, 255}, W - MARGIN - hw, H - 60, 0, hint, alpha);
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

/* What a finger needs on the now playing screen, along the top. With the
   visualizer filling the screen it goes away after a few seconds, and a touch
   brings it back. */
static void draw_touch_strip(const PlayerInfo *pi) {
  if (g_settings.viz_full && SDL_GetTicks() >= g_caption_until && !pi->paused) return;
  const int y = 20, h = 84;
  bool      milk = g_settings.visualizer == VIZ_MILK;
  tbutton(MARGIN, y, 150, h, "back", HIT_ACT, ACT_BACK);
  tbutton(260, y, 110, h, "-10s", HIT_ACT, ACT_LEFT);
  transport(382, y, !pi->paused);
  tbutton(718, y, 110, h, "+10s", HIT_ACT, ACT_RIGHT);
  int x = W - MARGIN - 190;
  tbutton(x, y, 190, h, "style \xE2\x80\xBA", HIT_ACT, ACT_DOWN);
  tbutton(x -= 202, y, 190, h, "\xE2\x80\xB9 style", HIT_ACT, ACT_UP);
  if (milk || g_settings.visualizer == VIZ_WARP) tbutton(x -= 202, y, 190, h, "next preset", HIT_ACT, ACT_PRESET);
  if (milk) tbutton(x -= 152, y, 140, h, milk_kept() ? "let go" : "keep", HIT_ACT, ACT_KEEP);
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
  hit(0, 0, W, H, HIT_FULL, 0); /* anywhere that is not a button: the visualizer alone, or back */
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
    if (!g_touch) text_right(font(REGULAR, 20), (SDL_Color){130, 134, 144, 255}, W - MARGIN, 1036, hint);
    if (pi.paused) text(font(SEMI, 24), T()->b, MARGIN, 1030, 0, "paused");
  }
  if (g_touch) draw_touch_strip(&pi);
  draw_toast();
}

/* ---------------------------------------------------------------- settings */

enum { SET_SOURCE, SET_FOLDER, SET_SYNC, SET_VOLUME, SET_EQ, SET_VIZ, SET_LYRICS, SET_THEME, SET_ART, SET_UPDATE,
       SET_SIGNOUT, SET_COUNT };
#define SET_ROWS 9 /* on screen at once */

/* Google Drive only shows where a config.json has set it up; without one the
   app is a player for music on the console and nothing mentions Drive. */
static bool set_hidden(int i) {
#ifdef DT_NO_NET /* built without the internet: nothing to look up or fetch */
  if (i == SET_LYRICS || i == SET_UPDATE) return true;
#endif
  return !g_configured && (i == SET_SOURCE || i == SET_SIGNOUT);
}

static void settings_step(int delta) {
  for (int i = g_set_sel + delta; i >= 0 && i < SET_COUNT; i += delta)
    if (!set_hidden(i)) {
      g_set_sel = i;
      return;
    }
}

static void draw_settings(void) {
  draw_pivots();
  bool local = g_settings.source == SOURCE_LOCAL;
  if (set_hidden(g_set_sel)) settings_step(1);
  int        ids[SET_COUNT], n = 0, at = 0;
  static int scroll;
  for (int i = 0; i < SET_COUNT; i++) {
    if (set_hidden(i)) continue;
    if (i == g_set_sel) at = n;
    ids[n++] = i;
  }
  if (at < scroll) scroll = at;
  if (at >= scroll + SET_ROWS) scroll = at - SET_ROWS + 1;
  if (scroll > n - SET_ROWS) scroll = n > SET_ROWS ? n - SET_ROWS : 0;
  if (n > SET_ROWS) { /* a mark at the side for where the list has got to */
    int track = SET_ROWS * 68 - 10, len = track * SET_ROWS / n;
    fill(W - MARGIN + 30, LIST_TOP, 4, track, T()->panel);
    grad(W - MARGIN + 30, LIST_TOP + (track - len) * scroll / (n - SET_ROWS), 4, len);
  }
  for (int k = scroll; k < n && k < scroll + SET_ROWS; k++) {
    int         i     = ids[k];
    const char *label = "", *hint = "";
    char        value[600] = "";
    switch (i) {
    case SET_SOURCE:
      label = "music source";
      snprintf(value, sizeof value, "%s", local ? "this console or a usb drive" : "google drive");
      hint = local ? "press to use google drive instead (asks you to sign in)" : "press to use folders on this console instead";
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
    case SET_VOLUME:
      label = "volume";
      snprintf(value, sizeof value, "%d", g_settings.volume);
      hint = "left and right change it; so does the right stick, on any screen";
      break;
    case SET_EQ:
      label = "equalizer";
      snprintf(value, sizeof value, "%s", g_eq_presets[g_settings.eq_preset % EQ_PRESETS].name);
      hint = "press to choose a preset or set the ten bands yourself";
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
               !g_configured ? "not set up" : auth_state() == AUTH_OK ? "signed in" : "not signed in");
      hint = auth_state() == AUTH_OK ? "press to sign out" : "press to sign in with your phone and play music from google drive";
      break;
    }
    int  y   = LIST_TOP - 6 + (k - scroll) * 68;
    bool sel = i == g_set_sel;
    hit(MARGIN - 14, y, W - 2 * MARGIN + 14, 66, HIT_SET, i);
    if (g_touch && i == SET_VOLUME) {
      tbutton(W - MARGIN - 250, y + 2, 116, 60, "-", HIT_VOL, -5);
      tbutton(W - MARGIN - 122, y + 2, 116, 60, "+", HIT_VOL, 5);
    }
    if (g_touch && i == SET_VOLUME) hint = "";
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
    if (local) {
      use_drive_source();
    } else {
      g_settings.source = SOURCE_LOCAL;
      settings_save();
      ensure_source();
    }
    break;
  case SET_FOLDER:
    if (!local && (!g_configured || auth_state() != AUTH_OK))
      begin_signin();
    else
      open_picker(local);
    break;
  case SET_SYNC:
    if (sync_running())
      toast("Already working on it.");
    else
      sync_start();
    break;
  case SET_VOLUME:
    break;
  case SET_EQ:
    g_eq_open = true;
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
      toast("Signed out of Google.");
    } else {
      begin_signin();
    }
    break;
  }
}

/* --------------------------------------------------------------- equalizer */

#define EQ_X 330
#define EQ_STEP 150
#define EQ_TOP 370
#define EQ_BOTTOM 790

static void draw_eq(void) {
  static const char *const hz[EQ_BANDS] = {"31", "62", "125", "250", "500", "1k", "2k", "4k", "8k", "16k"};
  const int *db  = eq_gains();
  int        mid = (EQ_TOP + EQ_BOTTOM) / 2;
  draw_pivots();
  grad(MARGIN - 14, LIST_TOP - 6, 8, 62);
  text(font(REGULAR, 36), T()->text, MARGIN + 14, LIST_TOP - 6, 560, "equalizer");
  text(font(REGULAR, 28), T()->a, 700, LIST_TOP - 2, W - MARGIN - 700, g_eq_presets[g_settings.eq_preset].name);
  if (g_touch) {
    tbutton(W - MARGIN - 620, LIST_TOP - 18, 240, 70, "next preset", HIT_ACT, ACT_OK);
    tbutton(W - MARGIN - 368, LIST_TOP - 18, 170, 70, "flat", HIT_ACT, ACT_SHUFFLE);
    tbutton(W - MARGIN - 186, LIST_TOP - 18, 186, 70, "done", HIT_ACT, ACT_BACK);
  }

  text_right(font(LIGHT, 20), T()->dim, EQ_X - 60, EQ_TOP - 14, "+12 dB");
  text_right(font(LIGHT, 20), T()->dim, EQ_X - 60, mid - 14, "0");
  text_right(font(LIGHT, 20), T()->dim, EQ_X - 60, EQ_BOTTOM - 14, "-12 dB");
  fill(EQ_X - 40, mid, EQ_STEP * EQ_BANDS, 2, T()->panel);

  for (int b = 0; b < EQ_BANDS; b++) {
    bool      sel = b == g_eq_sel;
    int       cx  = EQ_X + b * EQ_STEP + 35;
    int       y   = mid - db[b] * (EQ_BOTTOM - EQ_TOP) / 24;
    SDL_Color c   = mix(T()->a, T()->b, (float)b / (EQ_BANDS - 1));
    char      val[16];
    snprintf(val, sizeof val, db[b] > 0 ? "+%d" : "%d", db[b]);
    hit(cx - EQ_STEP / 2, EQ_TOP - 60, EQ_STEP, EQ_BOTTOM - EQ_TOP + 120, HIT_EQ, b);
    fill(cx - 3, EQ_TOP, 6, EQ_BOTTOM - EQ_TOP, T()->panel);
    if (db[b] > 0) fill(cx - 3, y, 6, mid - y, c);
    if (db[b] < 0) fill(cx - 3, mid, 6, y - mid, c);
    int half = sel ? 34 : 22;
    fill(cx - half, y - (sel ? 9 : 6), half * 2, sel ? 18 : 12, sel ? T()->text : c);
    TTF_Font *f = font(sel ? SEMI : LIGHT, 24);
    text(f, sel ? T()->text : T()->dim, cx - text_width(f, val) / 2, EQ_TOP - 52, 0, val);
    text(f, sel ? T()->text : T()->dim, cx - text_width(f, hz[b]) / 2, EQ_BOTTOM + 22, 0, hz[b]);
  }
  draw_playbar("Left / Right: band     Up / Down: level     Cross: next preset     Triangle: flat     Circle: back");
}

/* -------------------------------------------------- setup, sign-in, picker */

static void draw_setup(void) {
  draw_wordmark();
  text(font(LIGHT, 84), T()->text, MARGIN - 4, 70, 0, "google drive");
  text(font(LIGHT, 40), T()->text, MARGIN, 330, 0, "Google Drive is not set up on this console yet.");
  text(font(LIGHT, 30), T()->dim, MARGIN, 410, 0,
       "It needs a config.json with client_id, client_secret and redirect_uri (see the README).");
  text(font(LIGHT, 30), T()->dim, MARGIN, 460, 0, "Copy it into the GuZic folder and start GuZic again.");
  text(font(LIGHT, 30), T()->dim, MARGIN, 510, 0, "Music in folders on this console or a USB drive needs none of this.");
  text(font(REGULAR, 34), T()->a, MARGIN, 600, 0, "Circle: back");
}

static void draw_signin(void) {
  draw_wordmark();
  text(font(LIGHT, 84), T()->text, MARGIN - 4, 70, 0, "sign in");
  if (auth_state() != AUTH_WAITING) {
    text(font(LIGHT, 44), T()->b, MARGIN, 380, 0, "Sign-in could not start");
    text(font(LIGHT, 32), T()->dim, MARGIN, 460, 0, auth_error());
    text(font(REGULAR, 28), T()->dim, MARGIN, 560, 0, "Cross: try again     Circle: back");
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
  text(font(REGULAR, 24), T()->dim, tx, 840, 0, "Circle: back");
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
    text_center(font(LIGHT, 40), T()->dim, 500, local ? "reading..." : "reading google drive...");
  } else if (picker_error()[0]) {
    text_center(font(LIGHT, 40), T()->b, 470, picker_error());
    if (g_touch)
      tbutton((W - 260) / 2, 540, 260, 80, "try again", HIT_ACT, ACT_OK);
    else
      text_center(font(REGULAR, 26), T()->dim, 540, "Cross: try again");
  } else if (n == 0) {
    text_center(font(LIGHT, 40), T()->dim, 500, "no folders inside this one");
  }
  hit_step(MARGIN - 14, LIST_TOP, W - 2 * MARGIN + 28, PICK_ROWS * 60, HIT_LIST, LIST_PICK, 60);
  for (int row = 0; row < PICK_ROWS; row++) {
    int i = g_pick_scroll + row;
    if (i >= n) break;
    int  y   = LIST_TOP + row * 60;
    bool sel = i == g_pick_sel && !g_touch; /* a finger opens a folder where it is; nothing is selected */
    hit(MARGIN - 14, y, W - 2 * MARGIN + 28, 60, HIT_PICK, i);
    if (sel) grad(MARGIN - 14, y, W - 2 * MARGIN + 28, 54);
    text(font(sel ? REGULAR : LIGHT, 34), sel ? T()->bg : T()->text, MARGIN + 6, y + 2,
         W - 2 * MARGIN - 20, picker_name(i));
  }

  fill(0, BAR_TOP, W, H - BAR_TOP, T()->panel);
  char        use[800];
  const char *leaf = strrchr(path, '/');
  if (picker_current_id()[0])
    snprintf(use, sizeof use, g_touch ? "\"%s\"" : "Triangle: use \"%s\"",
             local ? (leaf && leaf[1] ? leaf + 1 : path) : (leaf && leaf[1] ? leaf + 2 : path));
  else
    snprintf(use, sizeof use, "%s", !local ? "Triangle: use my whole Drive"
                                    : g_touch ? "Open the folder that holds your music"
                                              : "Open a folder, then press Triangle to use it");
  int room = g_touch ? 1080 : W - 2 * MARGIN;
  text(font(SEMI, 32), T()->text, MARGIN, BAR_TOP + 26, room, use);
  text(font(LIGHT, 24), T()->dim, MARGIN, BAR_TOP + 76, room,
       g_touch ? "MP3 and FLAC files in the folder you use, and in the folders inside it, become your library."
       : local && !source_ready()
           ? (g_configured ? "Pick the folder that holds your MP3 and FLAC files. A USB drive shows up as /mnt/usb0. Google Drive can be added in settings."
                           : "Pick the folder that holds your MP3 and FLAC files. A USB drive shows up as /mnt/usb0.")
           : "MP3 and FLAC files in the chosen folder, and in the folders inside it, become your library.");
  if (g_touch) {
    tbutton(W - MARGIN - 610, BAR_TOP + 38, 190, 84, "back", HIT_ACT, ACT_BACK);
    tbutton(W - MARGIN - 400, BAR_TOP + 38, 400, 84, "use this folder", HIT_ACT, ACT_SHUFFLE);
  } else {
    text_right(font(REGULAR, 20), T()->dim, W - MARGIN, BAR_TOP + 116,
               "Cross: open folder     Circle: back     Triangle: choose");
  }
  draw_toast();
}

/* ------------------------------------------------------------------- input */

static Action key_action(SDL_Keycode k) {
  switch (k) {
  case SDLK_UP:           return ACT_UP;
  case SDLK_DOWN:         return ACT_DOWN;
  case SDLK_LEFT:         return ACT_LEFT;
  case SDLK_RIGHT:        return ACT_RIGHT;
  case SDLK_RETURN:       return ACT_OK;
  case SDLK_AC_BACK: /* a tablet's back */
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

/* Leaves the search for the collection, with the found thing selected there. */
static void search_show(void) {
  if (g_find_sel >= g_found_count) return;
  Found f      = g_found[g_find_sel];
  int   album  = f.kind == FIND_ARTIST ? g_artists[f.index].first : f.kind == FIND_ALBUM ? f.index : album_of(f.index);
  int   artist = f.kind == FIND_ARTIST ? f.index : artist_of(album);
  g_artist_sel    = artist + 1;
  g_artist_scroll = artist > 3 ? artist - 3 : 0;
  g_album_sel     = album - g_artists[artist].first;
  g_album_scroll  = 0;
  g_song_sel      = f.kind == FIND_SONG ? f.index - (int)(g_albums[album].tracks - g_order) : 0;
  g_song_scroll   = 0;
  g_col           = f.kind;
  clamp_selection();
  g_pivot = PIVOT_COLLECTION;
}

/* Buttons that mean something else on the search screen; false for the rest. */
static bool search_action(Action a) {
  switch (a) {
  case ACT_UP:    search_move(0, -1); return true;
  case ACT_DOWN:  search_move(0, 1); return true;
  case ACT_LEFT:  search_move(-1, 0); return true;
  case ACT_RIGHT: search_move(1, 0); return true;
  default: break;
  }
  if (g_find_focus == 0) {
    switch (a) {
    case ACT_OK:      search_press(); return true;
    case ACT_PAUSE:   search_type(8); return true;   /* Square */
    case ACT_SHUFFLE: search_type(' '); return true; /* Triangle */
    case ACT_BACK:    g_pivot = PIVOT_COLLECTION; return true;
    default:          return false;
    }
  }
  switch (a) {
  case ACT_OK:      search_play(); return true;
  case ACT_SHUFFLE: search_show(); return true; /* Triangle */
  case ACT_BACK:    g_find_focus = 0; return true;
  default:          return false;
  }
}

/* The left stick. A list runs faster the further the stick is pushed, and
   faster again while it is held all the way over. */
static float  g_stick[2]; /* x and y, -1 to 1 */
static int    g_stick_dir;
static double g_stick_owed;
static Uint32 g_stick_full_since;

static bool stick_busy(void) {
  return fabsf(g_stick[0]) > 0.3f || fabsf(g_stick[1]) > 0.3f || fabsf(g_rstick) > 0.3f;
}

static void do_action(Action a);

static void stick_run(float dt) {
  float  x = g_stick[0], y = g_stick[1];
  bool   vertical = fabsf(y) >= fabsf(x);
  float  v = vertical ? y : x, push = (fabsf(v) - 0.3f) / 0.7f;
  int    dir = push <= 0 ? 0 : vertical ? (v > 0 ? 2 : 1) : (v > 0 ? 4 : 3);
  Uint32 now = SDL_GetTicks();
  if (dir != g_stick_dir) { /* the first step comes at once */
    g_stick_dir        = dir;
    g_stick_owed       = 1;
    g_stick_full_since = 0;
  }
  g_scroll_rate = 0;
  if (!dir) return;
  if (push > 1) push = 1;

  Screen scr = current_screen();
  float  top = 0; /* steps a second with the stick right over */
  bool   builds = false;
  if (scr == SCR_COLLECTION) {
    top    = !vertical ? 4 : g_col == 1 ? 20 : 60;
    builds = vertical && g_col != 1;
  } else if (scr == SCR_PICK) {
    top    = vertical ? 60 : 4;
    builds = vertical;
  } else if (scr == SCR_SEARCH) {
    top    = g_find_focus == 1 && vertical ? 60 : 7;
    builds = g_find_focus == 1 && vertical;
  } else if (scr == SCR_SETTINGS) {
    top = vertical ? 6 : g_set_sel == SET_VOLUME ? 10 : 0;
  } else if (scr == SCR_EQ) {
    top = vertical ? 12 : 6;
  }
  if (top <= 0) return;

  float rate = 2.5f + (top - 2.5f) * push * push;
  if (builds && push > 0.85f) {
    if (!g_stick_full_since) g_stick_full_since = now;
    float held = (float)(now - g_stick_full_since) / 1000.0f - 1.0f;
    rate *= 1.0f + (held < 0 ? 0 : held > 3 ? 3 : held); /* up to four times as fast */
  } else {
    g_stick_full_since = 0;
  }
  if (vertical) g_scroll_rate = rate;
  if (rate > 14) g_scroll_fast_at = now;

  static const Action acts[5] = {ACT_NONE, ACT_UP, ACT_DOWN, ACT_LEFT, ACT_RIGHT};
  g_stick_owed += rate * dt;
  for (int steps = 0; g_stick_owed >= 1 && steps < 16; steps++) {
    g_stick_owed -= 1;
    do_action(acts[dir]);
  }
  if (g_stick_owed > 1) g_stick_owed = 1;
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
    if (a == ACT_OPTIONS || a == ACT_BACK)
      cancel_signin();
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

  if (scr == SCR_SEARCH && search_action(a)) return;

  if (scr == SCR_EQ) {
    switch (a) {
    case ACT_LEFT:    if (g_eq_sel > 0) g_eq_sel--; return;
    case ACT_RIGHT:   if (g_eq_sel < EQ_BANDS - 1) g_eq_sel++; return;
    case ACT_UP:      eq_nudge(g_eq_sel, 1); return;
    case ACT_DOWN:    eq_nudge(g_eq_sel, -1); return;
    case ACT_OK:      eq_preset(g_settings.eq_preset + 1); return;
    case ACT_SHUFFLE: eq_preset(0); return; /* Triangle */
    case ACT_BACK:    g_eq_open = false; return;
    default: break;
    }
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
  case ACT_KEEP: /* L3: on now playing, stay on this MilkDrop preset; elsewhere, search */
    if (scr == SCR_PLAYING) {
      if (g_settings.visualizer == VIZ_MILK) milk_keep(-1);
    } else {
      g_pivot      = PIVOT_SEARCH;
      g_find_focus = 0;
    }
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
      settings_step(-1);
      break;
    case ACT_DOWN:
      settings_step(1);
      break;
    case ACT_LEFT:
      if (g_set_sel == SET_VOLUME) volume_step(-5);
      break;
    case ACT_RIGHT:
      if (g_set_sel == SET_VOLUME) {
        volume_step(5);
        break;
      }
      settings_activate();
      break;
    case ACT_OK:   settings_activate(); break;
    case ACT_BACK: g_pivot = PIVOT_COLLECTION; break;
    default: break;
    }
  }
}

/* ----------------------------------------------------------------- touches */

static struct {
  bool   down, moved, has;
  int    x0, y0, x, y;
  Hit    h;      /* the list or slider under the finger when it came down */
  float  acc;    /* how far the list has been dragged and not yet moved, in pixels */
  float  vel;    /* pixels a second, for the list to run on a little when let go */
  Uint32 t;
} g_t;

static const Hit *hit_at(int x, int y, bool dragged) {
  for (int i = g_hit_n - 1; i >= 0; i--) {
    const Hit *h = &g_hits[i];
    if ((h->kind >= HIT_LIST) != dragged) continue;
    if (x >= h->r.x && x < h->r.x + h->r.w && y >= h->r.y && y < h->r.y + h->r.h) return h;
  }
  return NULL;
}

/* Moves a list by rows, wherever its selection is. */
static void list_scroll(int list, int rows) {
  int *at = NULL, max = 0, first, count;
  switch (list) {
  case LIST_ARTIST: at = &g_artist_scroll, max = g_artist_count + 1 - ARTIST_ROWS; break;
  case LIST_ALBUM:
    album_range(&first, &count);
    at = &g_album_scroll, max = (count + ALBUM_COLS - 1) / ALBUM_COLS - 2;
    break;
  case LIST_SONG: {
    AlbumRow *al = current_album();
    at = &g_song_scroll, max = (al ? al->count : 0) - SONG_ROWS;
    break;
  }
  case LIST_FOUND: at = &g_find_scroll, max = g_found_count - FIND_ROWS; break;
  case LIST_PICK:  at = &g_pick_scroll, max = picker_count() - PICK_ROWS; break;
  }
  if (!at) return;
  int v = *at + rows;
  *at = v > max ? (max > 0 ? max : 0) : v < 0 ? 0 : v;
}

static void touch_scroll(void) {
  int step = g_t.h.step > 0 ? g_t.h.step : 48;
  for (; g_t.acc >= (float)step; g_t.acc -= (float)step) list_scroll(g_t.h.arg, 1);
  for (; g_t.acc <= -(float)step; g_t.acc += (float)step) list_scroll(g_t.h.arg, -1);
}

static void eq_touch(int band, int y) {
  int mid = (EQ_TOP + EQ_BOTTOM) / 2;
  int db  = (int)lroundf((float)(mid - y) * 24.0f / (float)(EQ_BOTTOM - EQ_TOP));
  db = db < -12 ? -12 : db > 12 ? 12 : db;
  g_eq_sel = band;
  if (db != eq_gains()[band]) eq_nudge(band, db - eq_gains()[band]);
}

static void touch_tap(int kind, int arg) {
  switch (kind) {
  case HIT_PIVOT:
    g_pivot   = arg;
    g_eq_open = false;
    break;
  case HIT_ACT: do_action((Action)arg); break;
  case HIT_SHUFFLE:
    play_tracks(g_order, g_order_count, 0, true);
    if (g_order_count > 0) toast("Shuffling all your songs.");
    break;
  case HIT_ARTIST:
    if (arg > g_artist_count) break;
    if (g_col == 0 && g_artist_sel == arg) { /* pressed again: play it */
      collection_play();
      break;
    }
    g_col = 0;
    if (g_artist_sel != arg) g_album_sel = g_album_scroll = g_song_sel = g_song_scroll = 0;
    g_artist_sel = arg;
    clamp_selection();
    break;
  case HIT_ALBUM:
    if (g_col == 1 && g_album_sel == arg) {
      collection_play();
      break;
    }
    g_col = 1;
    if (g_album_sel != arg) g_song_sel = g_song_scroll = 0;
    g_album_sel = arg;
    clamp_selection();
    break;
  case HIT_SONG:
    g_col      = 2;
    g_song_sel = arg;
    clamp_selection();
    collection_play();
    break;
  case HIT_KEY:
    g_find_focus = 0;
    g_key_sel    = arg;
    search_press();
    break;
  case HIT_FOUND:
    if (arg >= g_found_count) break;
    g_find_focus = 1;
    g_find_sel   = arg;
    search_play();
    break;
  case HIT_PICK:
    if (arg >= picker_count() || picker_loading()) break;
    g_pick_sel = arg;
    do_action(ACT_OK);
    break;
  case HIT_SET:
    g_set_sel = arg;
    settings_activate();
    break;
  case HIT_VOL: volume_step(arg); break;
  case HIT_FULL: {
    PlayerInfo pi;
    player_info(&pi);
    if (g_settings.viz_full && SDL_GetTicks() >= g_caption_until && !pi.paused)
      show_caption(); /* the first touch only brings the buttons back */
    else
      do_action(ACT_OK);
    break;
  }
  }
}

static void touch_down(int x, int y) {
  g_t.down = true, g_t.moved = false;
  g_t.x0 = g_t.x = x, g_t.y0 = g_t.y = y;
  g_t.acc = g_t.vel = 0;
  g_t.t = SDL_GetTicks();
  const Hit *h = hit_at(x, y, true);
  g_t.has = h != NULL;
  if (h) g_t.h = *h;
  if (h && h->kind == HIT_EQ) eq_touch(h->arg, y);
}

static void touch_move(int x, int y) {
  if (!g_t.down) return;
  Uint32 now = SDL_GetTicks();
  int    dy  = y - g_t.y;
  float  dt  = (float)(now - g_t.t) / 1000.0f;
  if (abs(x - g_t.x0) > 24 || abs(y - g_t.y0) > 24) g_t.moved = true;
  if (g_t.has && g_t.h.kind == HIT_EQ) {
    eq_touch(g_t.h.arg, y);
  } else if (g_t.has && g_t.moved) { /* the list follows the finger */
    g_t.acc -= (float)dy;
    if (dt > 0.001f) g_t.vel = 0.6f * g_t.vel - 0.4f * (float)dy / dt;
    touch_scroll();
  }
  g_t.x = x, g_t.y = y;
  if (dt > 0.001f) g_t.t = now;
}

static void touch_up(int x, int y) {
  if (!g_t.down) return;
  g_t.down = false;
  if (g_t.moved || (g_t.has && g_t.h.kind == HIT_EQ)) {
    if (SDL_GetTicks() - g_t.t > 120) g_t.vel = 0; /* it had stopped before it was let go */
    return;
  }
  g_t.vel = 0;
  const Hit *h = hit_at(x, y, false);
  if (h) touch_tap(h->kind, h->arg);
}

/* A list let go while moving runs on, slowing down. */
static void touch_run(float dt) {
  if (g_t.down) return;
  if (!g_t.has || g_t.h.kind != HIT_LIST || fabsf(g_t.vel) < 80) {
    g_t.vel = 0;
    return;
  }
  g_t.acc += g_t.vel * dt;
  g_t.vel *= expf(-3.0f * dt);
  touch_scroll();
}

#ifdef __ANDROID__
#include <jni.h>

/* The app's fonts and presets travel inside the APK as one zip; the Java
   side unpacks it into the app's own storage the first time. */
static bool android_prepare(void) {
  JNIEnv   *env = SDL_AndroidGetJNIEnv();
  jobject   act = SDL_AndroidGetActivity();
  jclass    cls = (*env)->GetObjectClass(env, act);
  jmethodID m   = (*env)->GetMethodID(env, cls, "prepareAssets", "()Z");
  bool      ok  = m && (*env)->CallBooleanMethod(env, act, m);
  (*env)->DeleteLocalRef(env, cls);
  (*env)->DeleteLocalRef(env, act);
  return ok;
}
#endif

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
#elif defined(__ANDROID__)
  /* On a tablet everything lives in the app's own storage, and a finger does the work. */
  const char *config_path = "/nonexistent/config.json";
  snprintf(g_cfg.assets_dir, sizeof g_cfg.assets_dir, "%s/assets", SDL_AndroidGetInternalStoragePath());
  snprintf(g_cfg.data_dir, sizeof g_cfg.data_dir, "%s/data", SDL_AndroidGetInternalStoragePath());
  g_touch = true;
  argc    = 1;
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
  if (getenv("GUZIC_TOUCH")) g_touch = true;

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
  if (g_ren && gx_scale() > 1.05f) g_ts = gx_scale() < 3 ? gx_scale() : 3;
  if (!g_ren) return 1;
#ifdef __ANDROID__
  if (!android_prepare()) log_msg("android: the app's files could not be unpacked");
  /* Android asks the person whether the app may read their music. */
  SDL_AndroidRequestPermission(SDL_GetAndroidSDKVersion() >= 33 ? "android.permission.READ_MEDIA_AUDIO"
                                                                : "android.permission.READ_EXTERNAL_STORAGE");
#endif

  srand((unsigned)time(NULL));
  http_init();
  player_init();
  player_set_volume(g_settings.volume);
  player_set_eq(eq_gains());
  art_init(g_ren);

  g_lib = lib_load();
  build_index();
  if (g_configured) auth_load();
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
    bool quick = lively || stick_busy() || g_t.down || g_t.vel != 0;
    bool have  = quick ? SDL_PollEvent(&ev) : SDL_WaitEventTimeout(&ev, 50);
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
        if (current_screen() == SCR_SEARCH && g_find_focus == 0 && search_key(ev.key.keysym.sym)) break;
        if (ev.key.keysym.sym == SDLK_MINUS) volume_step(-5);
        if (ev.key.keysym.sym == SDLK_EQUALS) volume_step(5);
        do_action(key_action(ev.key.keysym.sym));
        break;
      case SDL_MOUSEBUTTONDOWN: /* a finger arrives as a mouse too */
      case SDL_MOUSEBUTTONUP:
      case SDL_MOUSEMOTION: {
        int x, y;
        if (ev.type == SDL_MOUSEMOTION) {
          gx_point(ev.motion.x, ev.motion.y, &x, &y);
          touch_move(x, y);
        } else if (ev.button.button == SDL_BUTTON_LEFT) {
          gx_point(ev.button.x, ev.button.y, &x, &y);
          if (ev.type == SDL_MOUSEBUTTONUP)
            touch_up(x, y);
          else if (g_touch)
            touch_down(x, y);
          g_touch = true; /* the first press with a mouse brings the buttons out */
        }
        break;
      }
      case SDL_CONTROLLERBUTTONDOWN: {
        Action a = button_action(ev.cbutton.button);
        /* pushing the stick hard can click it by accident */
        if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_LEFTSTICK && stick_busy()) break;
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
        if (ev.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX) g_stick[0] = (float)ev.caxis.value / 32767.0f;
        if (ev.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) g_stick[1] = (float)ev.caxis.value / 32767.0f;
        if (ev.caxis.axis == SDL_CONTROLLER_AXIS_RIGHTY) g_rstick = (float)ev.caxis.value / 32767.0f;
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
    {
      static Uint32 stick_then;
      Uint32        t  = SDL_GetTicks();
      float         dt = (float)(t - stick_then) / 1000.0f;
      stick_then = t;
      stick_run(dt > 0.05f ? 0.05f : dt);
      volume_run(dt > 0.05f ? 0.05f : dt);
      touch_run(dt > 0.05f ? 0.05f : dt);
    }
    if (g_save_at && SDL_GetTicks() >= g_save_at) {
      g_save_at = 0;
      settings_save();
    }

    /* React to background work. */
    bool signed_in = auth_state() == AUTH_OK;
    if (signed_in && !g_was_signed) {
      auth_stop();
      if (g_signing) { /* signed in from settings: Google Drive becomes the source */
        g_signing         = false;
        g_settings.source = SOURCE_DRIVE;
        settings_save();
        g_pivot = PIVOT_COLLECTION;
      }
      if (g_settings.source == SOURCE_DRIVE) ensure_source();
    }
    if (!signed_in && g_was_signed && g_configured && g_settings.source == SOURCE_DRIVE)
      toast("Google sign-in expired. Sign in again in settings.");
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
    g_hit_n = 0;
    fill(0, 0, W, H, T()->bg);
    switch (current_screen()) {
    case SCR_SETUP:      draw_setup(); break;
    case SCR_SIGNIN:     draw_signin(); break;
    case SCR_PICK:       draw_pick(); break;
    case SCR_COLLECTION: draw_collection(); break;
    case SCR_SEARCH:     draw_search(); break;
    case SCR_PLAYING:    draw_playing(); break;
    case SCR_SETTINGS:   draw_settings(); break;
    case SCR_EQ:         draw_eq(); break;
    }
    draw_volume();

    if (selftest) {
      /* one scripted button every 6 frames once things have settled, then a
         screenshot a little after the last one */
      if (g_frame >= 30 && g_frame % 6 == 0 && script_pos < script_len) {
        char c = script[script_pos++];
        if (c == '@' || c == '~') { /* a tap "@x,y;" or a drag "~x,y,x,y;" */
          int v[4] = {0}, n = 0;
          for (; script_pos < script_len && script[script_pos] != ';'; script_pos++) {
            char d = script[script_pos];
            if (d == ',')
              n++;
            else if (isdigit((unsigned char)d) && n < 4)
              v[n] = v[n] * 10 + (d - '0');
          }
          script_pos++;
          touch_down(v[0], v[1]);
          for (int k = 1; c == '~' && k <= 8; k++) {
            SDL_Delay(10);
            touch_move(v[0] + (v[2] - v[0]) * k / 8, v[1] + (v[3] - v[1]) * k / 8);
          }
          touch_up(c == '~' ? v[2] : v[0], c == '~' ? v[3] : v[1]);
        } else if (c == 'J' || c == 'H' || c == 'Z') /* the left stick: right down, half down, let go */
          g_stick[1] = c == 'J' ? 1.0f : c == 'H' ? 0.6f : 0.0f;
        else if (c == '+' || c == '-' || c == '=') /* the right stick: up, down, let go */
          g_rstick = c == '+' ? -1.0f : c == '-' ? 1.0f : 0.0f;
        else if (islower((unsigned char)c) || isdigit((unsigned char)c) || c == '_')
          search_type(c == '_' ? ' ' : c); /* typed into the search box */
        else
          do_action(script_action(c));
      }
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

    if (quick && !lively) { /* the stick is moving a list: keep the frames coming evenly */
      double ms = (double)(SDL_GetPerformanceCounter() - frame_start) * 1000.0 /
                  (double)SDL_GetPerformanceFrequency();
      if (ms < 14.0) SDL_Delay((Uint32)(16.0 - ms));
    }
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
  if (g_save_at) settings_save();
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
