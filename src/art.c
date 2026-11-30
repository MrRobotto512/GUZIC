/*
 * Album artwork.
 *
 * art_get(key, track) returns a texture for an album, or NULL while it is
 * still being prepared. A worker thread reads the picture embedded in the
 * track (or an image beside it: cover.jpg, folder.jpg, ...), shrinks it to a
 * 256 x 256 square and keeps that in <data>/art/, so each cover is decoded
 * only once. Textures are created on the main thread in art_pump().
 */
#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>

#include <SDL.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"

#define ART_SIZE  256
#define MAX_ART   1024
#define MAX_LIVE  220 /* textures kept in memory */

enum { A_QUEUED, A_LOADED, A_READY, A_MISSING };

typedef struct {
  char           key[24];
  char           path[700];
  int            state;
  unsigned char *pixels; /* ART_SIZE*ART_SIZE*3, between worker and main thread */
  SDL_Texture   *tex;
  Uint32         used;
} Art;

static SDL_Renderer *g_ren;
static Art           g_art[MAX_ART];
static int           g_count, g_live;
static SDL_mutex    *g_lock;
static SDL_cond     *g_wake;
static SDL_Thread   *g_thread;
static bool          g_quit;
static Uint32        g_tick;

static void cache_file(const char *key, char *out, size_t n) {
  snprintf(out, n, "%s/art/%s.rgb", g_cfg.data_dir, key);
}

/* Centre-crops to a square and averages down (or stretches up) to ART_SIZE. */
static unsigned char *shrink(const unsigned char *src, int w, int h) {
  unsigned char *dst = malloc(ART_SIZE * ART_SIZE * 3);
  if (!dst) return NULL;
  int side = w < h ? w : h, ox = (w - side) / 2, oy = (h - side) / 2;
  for (int y = 0; y < ART_SIZE; y++) {
    int y0 = oy + y * side / ART_SIZE, y1 = oy + (y + 1) * side / ART_SIZE;
    if (y1 <= y0) y1 = y0 + 1;
    for (int x = 0; x < ART_SIZE; x++) {
      int x0 = ox + x * side / ART_SIZE, x1 = ox + (x + 1) * side / ART_SIZE;
      if (x1 <= x0) x1 = x0 + 1;
      unsigned r = 0, g = 0, b = 0, n = 0;
      for (int yy = y0; yy < y1; yy++) {
        const unsigned char *p = src + ((size_t)yy * (size_t)w + (size_t)x0) * 3;
        for (int xx = x0; xx < x1; xx++, p += 3) r += p[0], g += p[1], b += p[2], n++;
      }
      unsigned char *o = dst + (y * ART_SIZE + x) * 3;
      o[0] = (unsigned char)(r / n), o[1] = (unsigned char)(g / n), o[2] = (unsigned char)(b / n);
    }
  }
  return dst;
}

/* An image file next to the track: the usual names first, else any image. */
static bool beside(const char *track, unsigned char **data, size_t *len) {
  static const char *const names[] = {"cover.jpg", "folder.jpg", "front.jpg", "cover.png",
                                      "folder.png", "front.png", "Cover.jpg", "Folder.jpg"};
  char dir[700];
  snprintf(dir, sizeof dir, "%s", track);
  char *slash = strrchr(dir, '/');
  if (!slash) return false;
  *slash = 0;
  for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
    char p[800];
    snprintf(p, sizeof p, "%s/%s", dir, names[i]);
    size_t n = 0;
    char  *d = read_file(p, &n);
    if (d && n > 16) {
      *data = (unsigned char *)d;
      *len  = n;
      return true;
    }
    free(d);
  }
  return false;
}

static unsigned char *load(const Art *a) {
  char cache[700];
  cache_file(a->key, cache, sizeof cache);
  size_t         n   = 0;
  unsigned char *raw = (unsigned char *)read_file(cache, &n);
  if (raw && n == ART_SIZE * ART_SIZE * 3) return raw;
  free(raw);

  unsigned char *img = NULL;
  size_t         len = 0;
  /* Downloaded Drive files sit alone in one folder, so only local libraries
     are searched for cover.jpg and friends. */
  if (!tags_read_art(a->path, &img, &len) &&
      (g_settings.source != SOURCE_LOCAL || !beside(a->path, &img, &len)))
    return NULL;

  int            w, h, comp;
  unsigned char *rgb = stbi_load_from_memory(img, (int)len, &w, &h, &comp, 3);
  free(img);
  if (!rgb) return NULL;
  unsigned char *small = shrink(rgb, w, h);
  stbi_image_free(rgb);
  if (small) {
    FILE *f = fopen(cache, "wb");
    if (f) {
      fwrite(small, 1, ART_SIZE * ART_SIZE * 3, f);
      fclose(f);
    }
  }
  return small;
}

static int worker(void *arg) {
  (void)arg;
  SDL_LockMutex(g_lock);
  while (!g_quit) {
    Art *job = NULL;
    for (int i = 0; i < g_count && !job; i++)
      if (g_art[i].state == A_QUEUED && !g_art[i].pixels) job = &g_art[i];
    if (!job) {
      SDL_CondWait(g_wake, g_lock);
      continue;
    }
    Art copy = *job;
    SDL_UnlockMutex(g_lock);
    unsigned char *pixels = load(&copy);
    SDL_LockMutex(g_lock);
    /* the table may have been cleared meanwhile */
    if (job < g_art + g_count && !strcmp(job->key, copy.key) && job->state == A_QUEUED) {
      job->pixels = pixels;
      job->state  = pixels ? A_LOADED : A_MISSING;
    } else {
      free(pixels);
    }
  }
  SDL_UnlockMutex(g_lock);
  return 0;
}

void art_init(SDL_Renderer *ren) {
  char dir[600];
  data_path(dir, sizeof dir, "art");
  make_dir(dir);
  g_ren    = ren;
  g_lock   = SDL_CreateMutex();
  g_wake   = SDL_CreateCond();
  g_thread = SDL_CreateThread(worker, "art", NULL);
}

SDL_Texture *art_get(const char *key, const char *track_path) {
  if (!g_lock || !key[0]) return NULL;
  SDL_Texture *tex = NULL;
  SDL_LockMutex(g_lock);
  Art *a = NULL;
  for (int i = 0; i < g_count && !a; i++)
    if (!strcmp(g_art[i].key, key)) a = &g_art[i];
  if (!a && g_count < MAX_ART) {
    a = &g_art[g_count++];
    memset(a, 0, sizeof *a);
    snprintf(a->key, sizeof a->key, "%s", key);
    snprintf(a->path, sizeof a->path, "%s", track_path);
    a->state = A_QUEUED;
    SDL_CondSignal(g_wake);
  }
  if (a) {
    a->used = g_tick;
    if (a->state == A_READY && !a->tex && !a->pixels) {
      a->state = A_QUEUED; /* evicted earlier: load it again from the cache */
      SDL_CondSignal(g_wake);
    }
    tex = a->tex;
  }
  SDL_UnlockMutex(g_lock);
  return tex;
}

void art_pump(void) {
  if (!g_lock) return;
  g_tick++;
  SDL_LockMutex(g_lock);
  int made = 0;
  for (int i = 0; i < g_count && made < 4; i++) {
    Art *a = &g_art[i];
    if (a->state != A_LOADED) continue;
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormatFrom(a->pixels, ART_SIZE, ART_SIZE, 24,
                                                        ART_SIZE * 3, SDL_PIXELFORMAT_RGB24);
    a->tex = s ? SDL_CreateTextureFromSurface(g_ren, s) : NULL;
    if (s) SDL_FreeSurface(s);
    free(a->pixels);
    a->pixels = NULL;
    a->state  = a->tex ? A_READY : A_MISSING;
    if (a->tex) g_live++, made++;
  }
  /* Keep memory bounded: drop the textures not drawn for the longest. */
  while (g_live > MAX_LIVE) {
    Art *old = NULL;
    for (int i = 0; i < g_count; i++)
      if (g_art[i].tex && (!old || g_art[i].used < old->used)) old = &g_art[i];
    if (!old) break;
    SDL_DestroyTexture(old->tex);
    old->tex = NULL;
    g_live--;
  }
  SDL_UnlockMutex(g_lock);
}

void art_clear_cache(void) {
  if (!g_lock) return;
  SDL_LockMutex(g_lock);
  for (int i = 0; i < g_count; i++) {
    if (g_art[i].tex) SDL_DestroyTexture(g_art[i].tex);
    free(g_art[i].pixels);
  }
  g_count = g_live = 0;
  SDL_UnlockMutex(g_lock);

  char dir[600];
  data_path(dir, sizeof dir, "art");
  DIR *d = opendir(dir);
  if (!d) return;
  struct dirent *e;
  while ((e = readdir(d))) {
    size_t n = strlen(e->d_name);
    if (n > 4 && !strcmp(e->d_name + n - 4, ".rgb")) {
      char p[900];
      snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
      remove(p);
    }
  }
  closedir(d);
}

void art_shutdown(void) {
  if (!g_lock) return;
  SDL_LockMutex(g_lock);
  g_quit = true;
  SDL_CondSignal(g_wake);
  SDL_UnlockMutex(g_lock);
  SDL_WaitThread(g_thread, NULL);
}
