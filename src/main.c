#define SDL_MAIN_HANDLED
#include "app.h"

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
#define ROW_H 64
#define LIST_TOP 150
#define LIST_ROWS 11
#define MARGIN 90

static SDL_Window   *g_win;
static SDL_Renderer *g_ren;
static TTF_Font     *g_font_s, *g_font_m, *g_font_b, *g_font_l;
static uint32_t      g_frame;

static const SDL_Color C_BG     = {16, 18, 24, 255};
static const SDL_Color C_PANEL  = {28, 32, 42, 255};
static const SDL_Color C_SEL    = {40, 90, 170, 255};
static const SDL_Color C_TEXT   = {235, 238, 245, 255};
static const SDL_Color C_DIM    = {140, 148, 165, 255};
static const SDL_Color C_ACCENT = {90, 170, 255, 255};
static const SDL_Color C_WARN   = {255, 170, 80, 255};

/* ------------------------------------------------------------ text drawing */

typedef struct {
  char        *key;
  SDL_Texture *tex;
  int          w, h;
  uint32_t     used;
} TextEnt;

static TextEnt g_text[256];

static void fill(int x, int y, int w, int h, SDL_Color c) {
  SDL_Rect r = {x, y, w, h};
  SDL_SetRenderDrawColor(g_ren, c.r, c.g, c.b, c.a);
  SDL_RenderFillRect(g_ren, &r);
}

/* Draws UTF-8 text, clipped to max_w pixels. Returns the drawn width.
   Rendered strings are cached as textures because rasterising is slow. */
static int text(TTF_Font *font, SDL_Color col, int x, int y, int max_w, const char *s) {
  if (!s || !*s || !font) return 0;
  char key[600];
  snprintf(key, sizeof key, "%p|%02x%02x%02x|%s", (void *)font, col.r, col.g, col.b, s);

  TextEnt *e = NULL, *victim = &g_text[0];
  for (int i = 0; i < 256; i++) {
    if (g_text[i].key && !strcmp(g_text[i].key, key)) {
      e = &g_text[i];
      break;
    }
    if (!g_text[i].key || g_text[i].used < victim->used) victim = &g_text[i];
    if (!victim->key) continue;
  }
  if (!e) {
    SDL_Surface *surf = TTF_RenderUTF8_Blended(font, s, col);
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
  SDL_RenderCopy(g_ren, e->tex, &src, &dst);
  return w;
}

static int text_width(TTF_Font *font, const char *s) {
  int w = 0;
  if (font) TTF_SizeUTF8(font, s, &w, NULL);
  return w;
}

static void text_center(TTF_Font *font, SDL_Color col, int y, const char *s) {
  text(font, col, (W - text_width(font, s)) / 2, y, 0, s);
}

/* ---------------------------------------------------------------- browsing */

typedef struct {
  bool  is_dir;
  char *label;
  int   track; /* index into g_lib->tracks, for files */
  bool  local;
} Item;

static Library *g_lib;
static char     g_dir[1024]; /* current folder path, "" = top */
static Item    *g_items;
static int      g_item_count, g_sel, g_scroll;
static int      g_view_done = -1;
static char     g_toast[200];
static uint32_t g_toast_until;

static void toast(const char *msg) {
  snprintf(g_toast, sizeof g_toast, "%s", msg);
  g_toast_until = SDL_GetTicks() + 3000;
}

static int cmp_item(const void *a, const void *b) {
  const Item *x = a, *y = b;
  if (x->is_dir != y->is_dir) return x->is_dir ? -1 : 1;
  return strcasecmp(x->label, y->label);
}

static void free_items(void) {
  for (int i = 0; i < g_item_count; i++) free(g_items[i].label);
  free(g_items);
  g_items      = NULL;
  g_item_count = 0;
}

/* Rebuilds the list for g_dir. `select` names the row to put the cursor on. */
static void build_view(const char *select) {
  char keep[512] = "";
  if (select)
    snprintf(keep, sizeof keep, "%s", select);
  else if (g_sel < g_item_count)
    snprintf(keep, sizeof keep, "%s", g_items[g_sel].label);

  free_items();
  int    cap  = 64;
  size_t dlen = strlen(g_dir);
  g_items = malloc((size_t)cap * sizeof(Item));

  for (int i = 0; g_lib && i < g_lib->count; i++) {
    const Track *t = &g_lib->tracks[i];
    Item         it = {0};
    if (!strcasecmp(t->dir, g_dir)) {
      it.label = strdup(t->name);
      it.track = i;
      it.local = track_is_local(t);
    } else if (!strncasecmp(t->dir, g_dir, dlen) && (dlen == 0 || t->dir[dlen] == '/')) {
      const char *child = t->dir + dlen + (dlen ? 1 : 0);
      size_t      n     = strcspn(child, "/");
      bool        seen  = false;
      for (int k = 0; k < g_item_count && !seen; k++)
        seen = g_items[k].is_dir && strlen(g_items[k].label) == n &&
               !strncasecmp(g_items[k].label, child, n);
      if (seen) continue;
      it.is_dir = true;
      it.label  = malloc(n + 1);
      memcpy(it.label, child, n);
      it.label[n] = 0;
    } else {
      continue;
    }
    if (g_item_count == cap) {
      cap *= 2;
      g_items = realloc(g_items, (size_t)cap * sizeof(Item));
    }
    g_items[g_item_count++] = it;
  }
  qsort(g_items, (size_t)g_item_count, sizeof(Item), cmp_item);

  g_sel = 0;
  for (int i = 0; i < g_item_count; i++)
    if (!strcmp(g_items[i].label, keep)) g_sel = i;
  g_view_done = g_sync.done;
}

static void clamp_scroll(void) {
  if (g_sel >= g_item_count) g_sel = g_item_count - 1;
  if (g_sel < 0) g_sel = 0;
  if (g_sel < g_scroll) g_scroll = g_sel;
  if (g_sel >= g_scroll + LIST_ROWS) g_scroll = g_sel - LIST_ROWS + 1;
  if (g_scroll < 0) g_scroll = 0;
}

static void move_sel(int delta) {
  g_sel += delta;
  clamp_scroll();
}

static char *title_of(const char *name) {
  char *t   = strdup(name);
  char *dot = strrchr(t, '.');
  if (dot) *dot = 0;
  return t;
}

static void play_folder_from(int item_index) {
  char **paths  = calloc((size_t)g_item_count + 1, sizeof(char *));
  char **titles = calloc((size_t)g_item_count + 1, sizeof(char *));
  int    n = 0, start = 0;
  for (int i = 0; i < g_item_count; i++) {
    const Item *it = &g_items[i];
    if (it->is_dir || !track_is_local(&g_lib->tracks[it->track])) continue;
    char path[700];
    track_path(&g_lib->tracks[it->track], path, sizeof path);
    if (i == item_index) start = n;
    paths[n]    = strdup(path);
    titles[n++] = title_of(it->label);
  }
  player_set_queue(paths, titles, n, start);
  for (int i = 0; i < n; i++) free(paths[i]), free(titles[i]);
  free(paths);
  free(titles);
}

static void play_shuffled(void) {
  if (!g_lib) return;
  char **paths  = calloc((size_t)g_lib->count + 1, sizeof(char *));
  char **titles = calloc((size_t)g_lib->count + 1, sizeof(char *));
  int    n = 0;
  for (int i = 0; i < g_lib->count; i++) {
    const Track *t = &g_lib->tracks[i];
    if (!track_is_local(t)) continue;
    char path[700];
    track_path(t, path, sizeof path);
    paths[n]    = strdup(path);
    titles[n++] = title_of(t->name);
  }
  for (int i = n - 1; i > 0; i--) {
    int   j  = rand() % (i + 1);
    char *p  = paths[i], *t = titles[i];
    paths[i] = paths[j], titles[i] = titles[j];
    paths[j] = p, titles[j] = t;
  }
  if (n == 0)
    toast("Nothing downloaded yet.");
  else
    player_set_queue(paths, titles, n, 0);
  for (int i = 0; i < n; i++) free(paths[i]), free(titles[i]);
  free(paths);
  free(titles);
}

static void activate(void) {
  if (g_sel >= g_item_count) return;
  const Item *it = &g_items[g_sel];
  if (it->is_dir) {
    size_t used = strlen(g_dir);
    snprintf(g_dir + used, sizeof g_dir - used, "%s%s", used ? "/" : "", it->label);
    g_scroll = 0;
    build_view("");
  } else if (!track_is_local(&g_lib->tracks[it->track])) {
    toast("Not downloaded yet.");
  } else {
    play_folder_from(g_sel);
  }
}

static void go_up(void) {
  if (!g_dir[0]) return;
  char  from[sizeof g_dir];
  char *slash = strrchr(g_dir, '/');
  snprintf(from, sizeof from, "%s", slash ? slash + 1 : g_dir);
  if (slash)
    *slash = 0;
  else
    g_dir[0] = 0;
  build_view(from);
  clamp_scroll();
}

/* ----------------------------------------------------------------- screens */

typedef enum { SCR_SETUP, SCR_SIGNIN, SCR_PICK, SCR_BROWSE } Screen;

static bool g_configured;
static bool g_picking; /* the folder picker was opened from the library */
static int  g_pick_sel, g_pick_scroll;

static Screen current_screen(void) {
  if (!g_configured) return SCR_SETUP;
  if (auth_state() != AUTH_OK) return SCR_SIGNIN;
  return g_picking || !g_settings.chosen ? SCR_PICK : SCR_BROWSE;
}

static void open_picker(void) {
  g_pick_sel = g_pick_scroll = 0;
  picker_open();
}

/* What to do once signed in: sync, or ask for the music folder first. */
static void after_signin(void) {
  if (g_settings.chosen)
    sync_start();
  else
    open_picker();
}

static void pick_move(int delta) {
  int n = picker_count();
  g_pick_sel += delta;
  if (g_pick_sel >= n) g_pick_sel = n - 1;
  if (g_pick_sel < 0) g_pick_sel = 0;
  if (g_pick_sel < g_pick_scroll) g_pick_scroll = g_pick_sel;
  if (g_pick_sel >= g_pick_scroll + LIST_ROWS) g_pick_scroll = g_pick_sel - LIST_ROWS + 1;
}

/* Makes the folder shown in the picker the music folder and re-syncs. */
static void pick_choose(void) {
  if (picker_loading()) return;
  snprintf(g_settings.root_id, sizeof g_settings.root_id, "%s", picker_current_id());
  picker_path(g_settings.root_path, sizeof g_settings.root_path);
  g_settings.chosen = true;
  if (!settings_save()) log_msg("settings: could not save settings.json");
  log_msg("settings: music folder is now %s", g_settings.root_path);
  g_picking = false;
  g_dir[0]  = 0;
  g_scroll  = 0;
  sync_stop();
  sync_start();
}

static void fmt_time(char *out, size_t n, double sec) {
  int s = sec > 0 ? (int)sec : 0;
  snprintf(out, n, "%d:%02d", s / 60, s % 60);
}

static void draw_header(const char *right) {
  text(g_font_l, C_TEXT, MARGIN, 34, 0, APP_NAME);
  if (right && *right)
    text(g_font_s, C_DIM, W - MARGIN - text_width(g_font_s, right), 70, 0, right);
}

static void draw_setup(void) {
  draw_header("");
  text_center(g_font_b, C_TEXT, 330, "One-time setup needed");
  text_center(g_font_m, C_DIM, 430, "config.json is missing or incomplete.");
  text_center(g_font_m, C_DIM, 490,
              "It needs client_id, client_secret and redirect_uri from your Google Cloud project.");
  text_center(g_font_m, C_DIM, 550, "See README.md, copy the file next to the app, then restart.");
}

static void draw_signin(void) {
  draw_header("");
  if (auth_state() != AUTH_WAITING) {
    text_center(g_font_b, C_WARN, 420, "Sign-in could not start");
    text_center(g_font_m, C_DIM, 510, auth_error());
    text_center(g_font_s, C_DIM, 600, "Press Cross to try again.");
    return;
  }

  const char *url = auth_signin_url();
  uint8_t     qr[qrcodegen_BUFFER_LEN_MAX], tmp[qrcodegen_BUFFER_LEN_MAX];
  if (qrcodegen_encodeText(url, tmp, qr, qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN,
                           qrcodegen_VERSION_MAX, qrcodegen_Mask_AUTO, true)) {
    int             size = qrcodegen_getSize(qr), quiet = 4;
    int             cell = 560 / (size + quiet * 2);
    int             side = cell * (size + quiet * 2);
    int             x0 = MARGIN + 60, y0 = 260;
    const SDL_Color white = {255, 255, 255, 255}, black = {0, 0, 0, 255};
    fill(x0, y0, side, side, white);
    for (int y = 0; y < size; y++)
      for (int x = 0; x < size; x++)
        if (qrcodegen_getModule(qr, x, y))
          fill(x0 + (x + quiet) * cell, y0 + (y + quiet) * cell, cell, cell, black);
  }

  int tx = 820;
  text(g_font_b, C_TEXT, tx, 290, 0, "Sign in with Google");
  text(g_font_m, C_DIM, tx, 400, 0, "1.  Connect your phone to the same Wi-Fi as this PS5.");
  text(g_font_m, C_DIM, tx, 460, 0, "2.  Scan the code with your phone's camera.");
  text(g_font_m, C_DIM, tx, 520, 0, "3.  Choose your Google account and allow read access.");
  text(g_font_s, C_DIM, tx, 640, 0, "Or open this address on your phone:");
  text(g_font_m, C_ACCENT, tx, 685, 0, url);
  text(g_font_s, C_DIM, tx, 800, 0, "The app only ever reads from your Drive.");
}

static void draw_pick(void) {
  char path[600];
  picker_path(path, sizeof path);
  draw_header("");
  text(g_font_b, C_TEXT, MARGIN, 104, 0, "Choose your music folder");
  text(g_font_s, C_ACCENT, MARGIN, 160, W - 2 * MARGIN, path);

  int top = LIST_TOP + 60, rows = LIST_ROWS - 1, n = picker_count();
  if (picker_loading()) {
    text_center(g_font_m, C_DIM, 480, "Reading Google Drive...");
  } else if (picker_error()[0]) {
    text_center(g_font_m, C_WARN, 450, picker_error());
    text_center(g_font_s, C_DIM, 520, "Press Cross to try again.");
  } else if (n == 0) {
    text_center(g_font_m, C_DIM, 480, "No folders inside this one.");
  }
  if (g_pick_sel >= g_pick_scroll + rows) g_pick_scroll = g_pick_sel - rows + 1;
  for (int row = 0; row < rows; row++) {
    int i = g_pick_scroll + row;
    if (i >= n) break;
    int y = top + row * ROW_H;
    if (i == g_pick_sel) fill(MARGIN - 20, y, W - 2 * MARGIN + 40, ROW_H - 6, C_SEL);
    text(g_font_b, C_ACCENT, MARGIN, y + 8, 0, ">");
    text(g_font_m, C_TEXT, MARGIN + 50, y + 8, W - 2 * MARGIN - 60, picker_name(i));
  }
  if (n > rows) {
    int track_h = rows * ROW_H;
    int bar_h   = track_h * rows / n;
    fill(W - 50, top + (track_h - bar_h) * g_pick_scroll / (n - rows), 8, bar_h, C_PANEL);
  }

  fill(0, 880, W, 120, C_PANEL);
  char use[700];
  if (picker_current_id()[0])
    snprintf(use, sizeof use, "Triangle: use \"%s\" as the music folder", strrchr(path, '/') ? strrchr(path, '/') + 2 : path);
  else
    snprintf(use, sizeof use, "Triangle: use my whole Drive");
  text(g_font_b, C_TEXT, MARGIN, 898, W - 2 * MARGIN, use);
  text(g_font_s, C_DIM, MARGIN, 950, W - 2 * MARGIN,
       "Only MP3 and FLAC files in the chosen folder, and the folders inside it, are downloaded.");
  text(g_font_s, C_DIM, MARGIN, 1022, W - 2 * MARGIN,
       g_settings.chosen ? "Cross: open folder     Circle: back / cancel     Triangle: choose"
                         : "Cross: open folder     Circle: back     Triangle: choose");
}

static void sync_summary(char *out, size_t n) {
  out[0] = 0;
  switch (g_sync.phase) {
  case SYNC_LISTING:
    snprintf(out, n, "Reading Google Drive...  %d tracks found", g_sync.listed);
    break;
  case SYNC_DOWNLOADING:
    snprintf(out, n, "Downloading %d of %d   (%lld / %lld MB)", g_sync.done + g_sync.failed + 1,
             g_sync.total, (long long)(g_sync.bytes_done >> 20),
             (long long)(g_sync.bytes_total >> 20));
    if (g_sync.total == 0) snprintf(out, n, "Checking files...");
    break;
  case SYNC_DONE:
    if (g_sync.failed)
      snprintf(out, n, "Sync finished, %d files failed (see log.txt)", g_sync.failed);
    else
      snprintf(out, n, "Library up to date");
    break;
  case SYNC_ERROR:
    snprintf(out, n, "%s", g_sync.error);
    break;
  }
}

static void draw_browse(void) {
  char status[300];
  sync_summary(status, sizeof status);
  draw_header(status);

  text(g_font_s, C_ACCENT, MARGIN, 110, W - 2 * MARGIN, g_dir[0] ? g_dir : "All music");

  if (g_item_count == 0) {
    const char *msg = sync_running() ? "Reading your Google Drive..."
                      : g_sync.phase == SYNC_ERROR ? "Sync failed. Press Triangle to retry."
                                                   : "No MP3 or FLAC files found. Press Triangle to sync.";
    text_center(g_font_m, C_DIM, 480, msg);
  }

  for (int row = 0; row < LIST_ROWS; row++) {
    int i = g_scroll + row;
    if (i >= g_item_count) break;
    const Item *it = &g_items[i];
    int         y  = LIST_TOP + row * ROW_H;
    if (i == g_sel) fill(MARGIN - 20, y, W - 2 * MARGIN + 40, ROW_H - 6, C_SEL);
    SDL_Color col = it->is_dir || it->local ? C_TEXT : C_DIM;
    if (it->is_dir) {
      text(g_font_b, C_ACCENT, MARGIN, y + 8, 0, ">");
      text(g_font_b, col, MARGIN + 50, y + 8, W - 2 * MARGIN - 60, it->label);
    } else {
      int right = it->local ? 0 : 260;
      text(g_font_m, col, MARGIN + 50, y + 8, W - 2 * MARGIN - 60 - right, it->label);
      if (!it->local)
        text(g_font_s, C_DIM, W - MARGIN - 230, y + 14, 0, "not downloaded");
    }
  }
  if (g_item_count > LIST_ROWS) {
    int track_h = LIST_ROWS * ROW_H;
    int bar_h   = track_h * LIST_ROWS / g_item_count;
    int bar_y   = LIST_TOP + (track_h - bar_h) * g_scroll / (g_item_count - LIST_ROWS);
    fill(W - 50, bar_y, 8, bar_h, C_PANEL);
  }

  /* Now playing bar */
  PlayerInfo pi;
  player_info(&pi);
  int by = 880;
  fill(0, by, W, 120, C_PANEL);
  if (pi.active) {
    char pos[32], dur[32], times[80], count[64];
    fmt_time(pos, sizeof pos, pi.pos);
    fmt_time(dur, sizeof dur, pi.dur);
    snprintf(times, sizeof times, "%s / %s", pos, dur);
    snprintf(count, sizeof count, "%s  %d of %d", pi.paused ? "Paused" : "Playing",
             pi.index + 1, pi.count);
    int tw = text_width(g_font_s, times);
    text(g_font_b, C_TEXT, MARGIN, by + 14, W - 2 * MARGIN - tw - 60, pi.title);
    text(g_font_s, C_DIM, W - MARGIN - tw, by + 22, 0, times);
    text(g_font_s, C_DIM, MARGIN, by + 68, 0, count);
    int bx = MARGIN + 360, bw = W - MARGIN - bx;
    fill(bx, by + 84, bw, 6, C_BG);
    if (pi.dur > 0) fill(bx, by + 84, (int)(bw * (pi.pos / pi.dur)), 6, C_ACCENT);
  } else {
    text(g_font_m, C_DIM, MARGIN, by + 34, 0, "Nothing playing");
  }

  text(g_font_s, C_DIM, MARGIN, 1022, W - 2 * MARGIN,
       "Cross: open / play     Circle: back     Square: pause     L1 / R1: previous / next"
       "     L2 / R2: seek     Triangle: sync     Options: shuffle     Touchpad: folder");

  if (g_toast[0] && SDL_GetTicks() < g_toast_until) {
    int tw = text_width(g_font_m, g_toast);
    fill((W - tw) / 2 - 40, 780, tw + 80, 70, C_WARN);
    text(g_font_m, C_BG, (W - tw) / 2, 792, 0, g_toast);
  }
}

/* ------------------------------------------------------------------- input */

typedef enum {
  ACT_NONE, ACT_UP, ACT_DOWN, ACT_PAGE_UP, ACT_PAGE_DOWN, ACT_OK, ACT_BACK,
  ACT_PAUSE, ACT_PREV, ACT_NEXT, ACT_SYNC, ACT_SHUFFLE, ACT_SEEK_BACK, ACT_SEEK_FWD,
  ACT_FOLDER
} Action;

static Action key_action(SDL_Keycode k) {
  switch (k) {
  case SDLK_UP:        return ACT_UP;
  case SDLK_DOWN:      return ACT_DOWN;
  case SDLK_PAGEUP:    return ACT_PAGE_UP;
  case SDLK_PAGEDOWN:  return ACT_PAGE_DOWN;
  case SDLK_RETURN:    return ACT_OK;
  case SDLK_BACKSPACE: return ACT_BACK;
  case SDLK_SPACE:     return ACT_PAUSE;
  case SDLK_LEFTBRACKET:  return ACT_PREV;
  case SDLK_RIGHTBRACKET: return ACT_NEXT;
  case SDLK_LEFT:      return ACT_SEEK_BACK;
  case SDLK_RIGHT:     return ACT_SEEK_FWD;
  case SDLK_s:         return ACT_SYNC;
  case SDLK_r:         return ACT_SHUFFLE;
  case SDLK_f:         return ACT_FOLDER;
  default:             return ACT_NONE;
  }
}

static Action button_action(Uint8 b) {
  switch (b) {
  case SDL_CONTROLLER_BUTTON_DPAD_UP:       return ACT_UP;
  case SDL_CONTROLLER_BUTTON_DPAD_DOWN:     return ACT_DOWN;
  case SDL_CONTROLLER_BUTTON_DPAD_LEFT:     return ACT_PAGE_UP;
  case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:    return ACT_PAGE_DOWN;
  case SDL_CONTROLLER_BUTTON_A:             return ACT_OK;
  case SDL_CONTROLLER_BUTTON_B:             return ACT_BACK;
  case SDL_CONTROLLER_BUTTON_X:             return ACT_PAUSE;
  case SDL_CONTROLLER_BUTTON_Y:             return ACT_SYNC;
  case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:  return ACT_PREV;
  case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return ACT_NEXT;
  case SDL_CONTROLLER_BUTTON_START:         return ACT_SHUFFLE;
  case SDL_CONTROLLER_BUTTON_TOUCHPAD:
  case SDL_CONTROLLER_BUTTON_BACK:          return ACT_FOLDER;
  default:                                  return ACT_NONE;
  }
}

static void do_action(Action a) {
  Screen scr = current_screen();
  if (scr == SCR_SIGNIN) {
    if (a == ACT_OK && auth_state() != AUTH_WAITING) auth_start_signin();
    return;
  }
  if (scr == SCR_PICK) {
    switch (a) {
    case ACT_UP:        pick_move(-1); break;
    case ACT_DOWN:      pick_move(1); break;
    case ACT_PAGE_UP:   pick_move(-(LIST_ROWS - 1)); break;
    case ACT_PAGE_DOWN: pick_move(LIST_ROWS - 1); break;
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
      else if (g_settings.chosen)
        g_picking = false; /* leave the picker without changing anything */
      break;
    case ACT_SYNC: pick_choose(); break;
    default: break;
    }
    return;
  }
  if (scr != SCR_BROWSE) return;

  switch (a) {
  case ACT_UP:        move_sel(-1); break;
  case ACT_DOWN:      move_sel(1); break;
  case ACT_PAGE_UP:   move_sel(-LIST_ROWS); break;
  case ACT_PAGE_DOWN: move_sel(LIST_ROWS); break;
  case ACT_OK:        activate(); break;
  case ACT_BACK:      go_up(); break;
  case ACT_PAUSE:     player_toggle_pause(); break;
  case ACT_PREV:      player_prev(); break;
  case ACT_NEXT:      player_next(); break;
  case ACT_SEEK_BACK: player_seek_rel(-10); break;
  case ACT_SEEK_FWD:  player_seek_rel(10); break;
  case ACT_SHUFFLE:   play_shuffled(); break;
  case ACT_FOLDER:
    g_picking = true;
    open_picker();
    break;
  case ACT_SYNC:
    if (sync_running())
      toast("Sync is already running.");
    else
      sync_start();
    break;
  default: break;
  }
}

/* -------------------------------------------------------------------- main */

static TTF_Font *load_font(const char *file, int size) {
  char path[700];
  snprintf(path, sizeof path, "%s/%s", g_cfg.assets_dir, file);
  TTF_Font *f = TTF_OpenFont(path, size);
  if (!f) log_msg("font: cannot load %s: %s", path, TTF_GetError());
  return f;
}

int main(int argc, char *argv[]) {
#ifdef DT_APP
  /* As its own app: read-only files come from the app's folder (/app0), and
     everything writable lives beside the config in /data/homebrew. */
  const char *config_path = "/data/homebrew/DriveTunes/config.json";
  snprintf(g_cfg.assets_dir, sizeof g_cfg.assets_dir, "/app0/assets");
  snprintf(g_cfg.data_dir, sizeof g_cfg.data_dir, "/data/homebrew/DriveTunes/data");
  make_dir("/data/homebrew/DriveTunes");
  argc = 1; /* the system's launch arguments are not ours */
#else
  const char *config_path = "config.json";
  snprintf(g_cfg.assets_dir, sizeof g_cfg.assets_dir, "assets");
  snprintf(g_cfg.data_dir, sizeof g_cfg.data_dir, "data");
#endif
  bool        windowed = false;
  const char *selftest = NULL; /* developer aid: drive the UI, save a BMP, exit */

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
    else {
      fprintf(stderr,
              "usage: %s [--assets DIR] [--data DIR] [--config FILE] [--windowed]\n", argv[0]);
      return 2;
    }
  }

  signal(SIGPIPE, SIG_IGN); /* a launcher relaying our output may hang up */
  make_dir(g_cfg.data_dir);
  log_open();
  log_msg(APP_NAME " starting (assets=%s data=%s)", g_cfg.assets_dir, g_cfg.data_dir);
  g_configured = config_load(config_path);
  if (!g_configured) log_msg("config: %s is missing or incomplete", config_path);

  SDL_SetMainReady();
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_TIMER | SDL_INIT_AUDIO |
               SDL_INIT_GAMECONTROLLER) != 0) {
    log_msg("SDL_Init failed: %s", SDL_GetError());
    return 1;
  }
  if (TTF_Init() != 0) {
    log_msg("TTF_Init failed: %s", TTF_GetError());
    return 1;
  }

  g_win = SDL_CreateWindow(APP_NAME, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                           windowed ? 1280 : W, windowed ? 720 : H,
                           windowed ? SDL_WINDOW_RESIZABLE : 0);
  if (!g_win) {
    log_msg("SDL_CreateWindow failed: %s", SDL_GetError());
    return 1;
  }
  /* The PS5 port of SDL renders in software, as the reference player does. */
  SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
  SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
  g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_SOFTWARE | SDL_RENDERER_PRESENTVSYNC);
  if (!g_ren) {
    log_msg("SDL_CreateRenderer failed: %s", SDL_GetError());
    return 1;
  }
  SDL_RenderSetLogicalSize(g_ren, W, H);

  g_font_s = load_font("DejaVuSans.ttf", 26);
  g_font_m = load_font("DejaVuSans.ttf", 34);
  g_font_b = load_font("DejaVuSans-Bold.ttf", 36);
  g_font_l = load_font("DejaVuSans-Bold.ttf", 52);

  srand((unsigned)time(NULL));
  http_init();
  player_init();

  if (g_configured) {
    settings_load();
    g_lib = lib_load();
    build_view("");
    if (auth_load())
      after_signin();
    else
      auth_start_signin();
  }

  bool     running     = true;
  bool     was_signed  = auth_state() == AUTH_OK;
  Action   held        = ACT_NONE;
  uint32_t held_next   = 0;
  int      last_phase  = g_sync.phase;

  while (running) {
    SDL_Event ev;
    bool      have = SDL_WaitEventTimeout(&ev, 50);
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
        if (a == ACT_UP || a == ACT_DOWN || a == ACT_PAGE_UP || a == ACT_PAGE_DOWN) {
          held      = a;
          held_next = SDL_GetTicks() + 400;
        }
        break;
      }
      case SDL_CONTROLLERBUTTONUP:
        if (button_action(ev.cbutton.button) == held) held = ACT_NONE;
        break;
      case SDL_CONTROLLERAXISMOTION:
        /* Triggers arrive as axes; treat a firm press as one seek step. */
        if (ev.caxis.value > 24000) {
          static uint32_t last;
          if (SDL_GetTicks() - last > 250) {
            if (ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT) do_action(ACT_SEEK_BACK);
            if (ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) do_action(ACT_SEEK_FWD);
            last = SDL_GetTicks();
          }
        }
        break;
      }
      have = SDL_PollEvent(&ev);
    }

    if (held != ACT_NONE && SDL_GetTicks() >= held_next) {
      do_action(held);
      held_next = SDL_GetTicks() + 70;
    }

    /* React to background work. */
    bool signed_in = auth_state() == AUTH_OK;
    if (signed_in && !was_signed) {
      auth_stop();
      after_signin();
    }
    if (!signed_in && was_signed && g_configured) {
      toast("Google sign-in expired.");
      auth_start_signin();
    }
    was_signed = signed_in;

    Library *fresh = sync_take_library();
    if (fresh) {
      lib_free(g_lib);
      g_lib = fresh;
      build_view(NULL);
      clamp_scroll();
    } else if (g_view_done != g_sync.done || last_phase != g_sync.phase) {
      build_view(NULL);
      clamp_scroll();
    }
    last_phase = g_sync.phase;

    g_frame++;
    SDL_SetRenderDrawColor(g_ren, C_BG.r, C_BG.g, C_BG.b, 255);
    SDL_RenderClear(g_ren);
    switch (current_screen()) {
    case SCR_SETUP:  draw_setup(); break;
    case SCR_SIGNIN: draw_signin(); break;
    case SCR_PICK:   draw_pick(); break;
    case SCR_BROWSE: draw_browse(); break;
    }
    if (selftest) {
      if (g_frame == 20 || g_frame == 30 || g_frame == 40) do_action(ACT_OK);
      if (g_frame == 70) {
        SDL_Surface *shot = SDL_CreateRGBSurfaceWithFormat(0, W, H, 24, SDL_PIXELFORMAT_BGR24);
        SDL_RenderReadPixels(g_ren, NULL, SDL_PIXELFORMAT_BGR24, shot->pixels, shot->pitch);
        SDL_SaveBMP(shot, selftest);
        SDL_FreeSurface(shot);
        PlayerInfo pi;
        player_info(&pi);
        log_msg("selftest: active=%d title=%s pos=%.2f dur=%.2f", pi.active, pi.title, pi.pos, pi.dur);
        running = false;
      }
    }
    SDL_RenderPresent(g_ren);
  }

  log_msg("shutting down");
  auth_stop();
  picker_close();
  sync_stop();
  player_shutdown();
  TTF_Quit();
  SDL_Quit();
  return 0;
}
