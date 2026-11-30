/*
 * A bench for the MilkDrop engine, without the rest of the app.
 *
 *   milktest check  <folder>                  which presets in a folder load
 *   milktest render <preset.milk> <frames> <out.bmp> [width-of-sheet]
 *   milktest bench  <preset.milk> <frames>    time per frame
 *
 * The "music" is made up here: a kick drum, a bass note, a chord and hiss.
 */
#include "../src/app.h"

#include <dirent.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

/* The bench draws in software only; these stand in for the graphics chip's side. */
#include "../src/milk.h"
bool     mgl_begin(int w, int h, int ow, int oh) { (void)w, (void)h, (void)ow, (void)oh; return false; }
bool     mgl_preset(const Shader *a, const Shader *b, char *why, size_t n) { (void)a, (void)b, (void)why, (void)n; return false; }
void     mgl_onto_previous(void) {}
void     mgl_warp(const float *gu, const float *gv, int gx, int gy, const ShaderEnv *e, bool blur, float decay, bool wrap) {
  (void)gu, (void)gv, (void)gx, (void)gy, (void)e, (void)blur, (void)decay, (void)wrap;
}
void     mgl_triangle(const float a[8], const float b[8], const float c[8], bool add, bool t) { (void)a, (void)b, (void)c, (void)add, (void)t; }
void     mgl_line(float a, float b, float c, float d, const int e[4], const int f[4], bool g) { (void)a, (void)b, (void)c, (void)d, (void)e, (void)f, (void)g; }
void     mgl_rect(float a, float b, float c, float d, const int e[4], bool f) { (void)a, (void)b, (void)c, (void)d, (void)e, (void)f; }
void     mgl_flush(void) {}
void     mgl_profile(bool on) { (void)on; }
unsigned mgl_show(const ShaderEnv *e, const float p[8]) { (void)e, (void)p; return 0; }

Config   g_cfg;
Settings g_settings;
static bool g_quiet;

void log_msg(const char *fmt, ...) {
  if (g_quiet) return;
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stdout, fmt, ap);
  va_end(ap);
  fputc('\n', stdout);
}

char *read_file(const char *path, size_t *len) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  char *buf = malloc((size_t)n + 1);
  if (fread(buf, 1, (size_t)n, f) != (size_t)n) n = 0;
  buf[n] = 0;
  fclose(f);
  if (len) *len = (size_t)n;
  return buf;
}

void data_path(char *out, size_t n, const char *name) {
  snprintf(out, n, "%s/%s", g_cfg.data_dir, name);
}

void make_dir(const char *path) {
  (void)path;
}

static double g_song; /* seconds of made-up music so far */

int player_tap(float *out, int n) {
  static uint32_t seed = 12345;
  for (int i = 0; i < n; i++) {
    double t    = g_song + (double)(i - n) / 48000.0;
    double beat = fmod(t, 0.5);
    double kick = sin(6.2832 * (55 + 60 * exp(-beat * 30)) * beat) * exp(-beat * 9);
    double bass = 0.35 * sin(6.2832 * 82.4 * t) * (0.6 + 0.4 * sin(t * 1.3));
    double pad  = 0.12 * (sin(6.2832 * 329.6 * t) + sin(6.2832 * 415.3 * t) + sin(6.2832 * 493.9 * t));
    seed        = seed * 1664525u + 1013904223u;
    double hat  = ((double)(seed >> 8) / 8388608.0 - 1.0) * 0.25 * exp(-fmod(t + 0.25, 0.25) * 40);
    out[i]      = (float)(0.6 * kick + bass + pad + hat) * 0.6f;
  }
  return n;
}

static void save(const char *path, const uint32_t *px, int w, int h) {
  SDL_Surface *s = SDL_CreateRGBSurfaceWithFormatFrom((void *)px, w, h, 32, w * 4, SDL_PIXELFORMAT_ARGB8888);
  SDL_SaveBMP(s, path);
  SDL_FreeSurface(s);
}

int main(int argc, char **argv) {
  if (argc < 3) return fprintf(stderr, "usage: see the top of milktest.c\n"), 2;
  SDL_Init(SDL_INIT_TIMER);
  snprintf(g_cfg.data_dir, sizeof g_cfg.data_dir, "/nonexistent");
  snprintf(g_cfg.assets_dir, sizeof g_cfg.assets_dir, "/nonexistent");
  milk_set_frame_time(1.0 / 60);

  if (!strcmp(argv[1], "check")) {
    DIR *d  = opendir(argv[2]);
    int  ok = 0, bad = 0;
    for (struct dirent *e; d && (e = readdir(d));) {
      size_t len = strlen(e->d_name);
      if (len < 6 || strcmp(e->d_name + len - 5, ".milk")) continue;
      char path[1024];
      snprintf(path, sizeof path, "%s/%s", argv[2], e->d_name);
      if (milk_load_named(path)) ok++, printf("OK    %s\n", e->d_name);
      else bad++;
    }
    printf("%d load, %d do not\n", ok, bad);
    return 0;
  }

  int frames = argc > 3 ? atoi(argv[3]) : 120;
  if (!milk_load_named(argv[2])) return 1;
  int             w = 0, h = 0;
  const uint32_t *px = NULL;
  Uint64          t0 = SDL_GetPerformanceCounter();
  for (int f = 0; f < frames; f++) {
    g_song += 1.0 / 60;
    px = milk_render(0.5625f, &w, &h);
  }
  double ms = (double)(SDL_GetPerformanceCounter() - t0) * 1000.0 / (double)SDL_GetPerformanceFrequency();
  printf("%s: %dx%d, %.2f ms a frame\n", milk_preset_name(), w, h, ms / frames);
  if (!strcmp(argv[1], "render") && argc > 4 && px) save(argv[4], px, w, h);
  milk_shutdown();
  return px ? 0 : 1;
}
