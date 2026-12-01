/*
 * A MilkDrop preset player that draws in software.
 *
 * It loads .milk preset files and follows MilkDrop's own steps each frame:
 * run the preset's per-frame equations; work out, at each point of a grid,
 * where that point's colour comes from in the previous picture (zoom, spin,
 * warp, and the preset's per-vertex equations); pull the previous picture
 * through that grid; draw the preset's shapes and waveforms on top; and
 * show the result. Presets written for MilkDrop 2 and 3 replace the pulling
 * and the showing with pixel shaders, which shader.c runs.
 *
 * The arithmetic follows the MilkDrop 2 source that MilkDrop3 is built on
 * (BSD licence, see README), so presets look the way their authors meant.
 * Coordinates: x runs left to right, and row 0 of every picture here is the
 * top of the screen.
 */
#include "milk.h"

#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#include "stb_image.h"

#define GX     64 /* grid cells across */
#define GY     32 /* and down */
#define NQ     32
#define NT     8
#define NWAVE  16
#define NSHAPE 16
#define NSAMP  576

static int       W, H;           /* size of the picture; powers of two */
static uint32_t *g_tex[2], *g_out, *g_blur[3], *g_scratch;
static int       g_bw[3], g_bh[3], g_cur;
static float     g_ax = 1, g_ay = 0.5625f, g_iax = 1, g_iay = 1.7778f;
static float     g_gu[GY + 1][GX + 1], g_gv[GY + 1][GX + 1];
static double    g_time, g_fps = 60, g_frame;
static uint32_t  g_seed = 0xC0FFEE11u;

/* On the graphics chip (milkgl.c) the same shapes and lines are handed over
   instead of being filled in here. */
static bool     g_gl;
static unsigned g_gl_tex;
static int GL_W = 1920, GL_H = 1080; /* the picture on the graphics chip; tests make it smaller */

void milk_use_gl(bool on) {
  if (on && !g_gl) { /* a file named "milkprof" in the data folder: time each step */
    char path[600];
    data_path(path, sizeof path, "milkprof");
    char *flag = read_file(path, NULL);
    mgl_profile(flag != NULL);
    free(flag);
  }
  g_gl = on;
}
unsigned milk_gl_texture(void) {
  return g_gl ? g_gl_tex : 0;
}

static uint32_t rnd(void) {
  g_seed ^= g_seed << 13, g_seed ^= g_seed >> 17, g_seed ^= g_seed << 5;
  return g_seed;
}
static float frand(void) {
  return (float)(rnd() >> 8) / 16777216.0f;
}

/* ------------------------------------------------------- helper threads */

typedef void (*RowFn)(void *ctx, int worker, int y0, int y1);

static struct {
  SDL_Thread *th[SH_WORKERS];
  SDL_sem    *go[SH_WORKERS], *done;
  RowFn       fn;
  void       *ctx;
  int         n, rows;
  bool        quit;
} g_pool;

static int pool_main(void *arg) {
  int k = (int)(intptr_t)arg;
  for (;;) {
    SDL_SemWait(g_pool.go[k]);
    if (g_pool.quit) return 0;
    int parts = g_pool.n + 1;
    g_pool.fn(g_pool.ctx, k + 1, g_pool.rows * (k + 1) / parts, g_pool.rows * (k + 2) / parts);
    SDL_SemPost(g_pool.done);
  }
}

/* Splits rows 0..rows-1 among the helper threads and this one. */
static void par_rows(RowFn fn, void *ctx, int rows) {
  if (!g_pool.done) {
    int want = SDL_GetCPUCount() - 2;
#ifdef DT_APP
    want = 6; /* the console has eight cores; leave some for the music and the rest of the app */
#endif
    want     = want < 1 ? 1 : want > SH_WORKERS - 1 ? SH_WORKERS - 1 : want;
    g_pool.done = SDL_CreateSemaphore(0);
    for (int k = 0; k < want; k++) {
      g_pool.go[k] = SDL_CreateSemaphore(0);
      g_pool.th[k] = SDL_CreateThread(pool_main, "milk", (void *)(intptr_t)k);
      if (g_pool.th[k]) g_pool.n = k + 1;
      else break;
    }
  }
  g_pool.fn = fn, g_pool.ctx = ctx, g_pool.rows = rows;
  for (int k = 0; k < g_pool.n; k++) SDL_SemPost(g_pool.go[k]);
  fn(ctx, 0, 0, rows / (g_pool.n + 1));
  for (int k = 0; k < g_pool.n; k++) SDL_SemWait(g_pool.done);
}

void milk_shutdown(void) {
  g_pool.quit = true;
  for (int k = 0; k < g_pool.n; k++) {
    SDL_SemPost(g_pool.go[k]);
    SDL_WaitThread(g_pool.th[k], NULL);
  }
  g_pool.n = 0;
}

/* ---------------------------------------------------------------- sound */

static float s_raw[NSAMP];     /* what is being heard, about -128..128 */
static float s_wave[2][NSAMP]; /* the same, scaled and smoothed for the built-in waveform */
static float s_spec[512];
static float s_imm[3], s_avg[3], s_long[3], s_imm_rel[3] = {1, 1, 1}, s_avg_rel[3] = {1, 1, 1};

static void fft1024(float *re, float *im) {
  const int n = 1024;
  for (int i = 1, j = 0; i < n; i++) {
    int bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) {
      float t = re[i];
      re[i] = re[j], re[j] = t;
      t = im[i], im[i] = im[j], im[j] = t;
    }
  }
  for (int len = 2; len <= n; len <<= 1) {
    float ang = -2.0f * (float)M_PI / (float)len, wr = cosf(ang), wi = sinf(ang);
    for (int i = 0; i < n; i += len) {
      float cr = 1, ci = 0;
      for (int k = 0; k < len / 2; k++) {
        int   a = i + k, b = a + len / 2;
        float xr = re[b] * cr - im[b] * ci, xi = re[b] * ci + im[b] * cr;
        re[b] = re[a] - xr, im[b] = im[a] - xi;
        re[a] += xr, im[a] += xi;
        float nr = cr * wr - ci * wi;
        ci = cr * wi + ci * wr, cr = nr;
      }
    }
  }
}

static float rate_at(float per_frame_at_30, float fps) {
  return powf(powf(per_frame_at_30, 30.0f), 1.0f / fps);
}

static bool g_test_sound; /* for tests: a made-up beat instead of the player */

static void sound_update(void) {
  static float re[1024], im[1024];
  if (g_test_sound) {
    for (int i = 0; i < NSAMP; i++) {
      float t    = (float)g_time + (float)i / 44100.0f;
      float beat = 0.3f + 0.7f * expf(-6.0f * fmodf(t, 0.5f));
      s_raw[i]   = beat * (26.0f * sinf(t * 691.0f) + 12.0f * sinf(t * 11750.0f) +
                         8.0f * ((float)(rnd() & 255) / 127.5f - 1.0f));
    }
  } else if (player_tap(re, 1024) == 1024)
    for (int i = 0; i < NSAMP; i++) s_raw[i] = re[1024 - NSAMP + i] * 128.0f;
  else
    memset(s_raw, 0, sizeof s_raw);
  memset(re, 0, sizeof re), memset(im, 0, sizeof im);
  for (int i = 0; i < NSAMP; i++)
    re[i] = s_raw[i] * (0.5f + 0.5f * sinf((float)i * 6.2831853f / NSAMP - 1.5707963f));
  fft1024(re, im);
  for (int i = 0; i < 512; i++)
    s_spec[i] = sqrtf(re[i] * re[i] + im[i] * im[i]) * (-0.02f * logf((float)(512 - i) / 512.0f));
  float fps = (float)g_fps;
  for (int k = 0; k < 3; k++) {
    s_imm[k] = 0;
    for (int j = 512 * k / 6; j < 512 * (k + 1) / 6; j++) s_imm[k] += s_spec[j];
    float rate = rate_at(s_imm[k] > s_avg[k] ? 0.2f : 0.5f, fps);
    s_avg[k]   = s_avg[k] * rate + s_imm[k] * (1 - rate);
    rate       = rate_at(g_frame < 50 ? 0.9f : 0.992f, fps);
    s_long[k]  = s_long[k] * rate + s_imm[k] * (1 - rate);
    bool quiet = fabsf(s_long[k]) < 0.001f;
    s_imm_rel[k] = quiet ? 1.0f : s_imm[k] / s_long[k];
    s_avg_rel[k] = quiet ? 1.0f : s_avg[k] / s_long[k];
  }
}

/* -------------------------------------------------------------- presets */

typedef struct {
  double *time, *fps, *frame, *progress, *bass, *mid, *treb, *bass_att, *mid_att, *treb_att;
  double *meshx, *meshy, *pixelsx, *pixelsy, *aspectx, *aspecty;
  double *q[NQ];
} Common;

enum {
  PF_ZOOM, PF_ZOOMEXP, PF_ROT, PF_WARP, PF_CX, PF_CY, PF_DX, PF_DY, PF_SX, PF_SY, PF_DECAY,
  PF_WAVE_A, PF_WAVE_R, PF_WAVE_G, PF_WAVE_B, PF_WAVE_X, PF_WAVE_Y, PF_WAVE_MYSTERY, PF_WAVE_MODE,
  PF_OB_SIZE, PF_OB_R, PF_OB_G, PF_OB_B, PF_OB_A, PF_IB_SIZE, PF_IB_R, PF_IB_G, PF_IB_B, PF_IB_A,
  PF_MV_X, PF_MV_Y, PF_MV_DX, PF_MV_DY, PF_MV_L, PF_MV_R, PF_MV_G, PF_MV_B, PF_MV_A,
  PF_ECHO_ZOOM, PF_ECHO_ALPHA, PF_ECHO_ORIENT, PF_USEDOTS, PF_THICK, PF_ADDITIVE, PF_WAVE_BRIGHTEN,
  PF_DARKEN_CENTER, PF_GAMMA, PF_WRAP, PF_INVERT, PF_BRIGHTEN, PF_DARKEN, PF_SOLARIZE, PF_N
};

/* the name in equations, the name in the file, and the value when absent */
static const struct {
  const char *var, *key;
  double      def;
} PF[PF_N] = {
    {"zoom", "zoom", 1}, {"zoomexp", "fZoomExponent", 1}, {"rot", "rot", 0}, {"warp", "warp", 1},
    {"cx", "cx", .5}, {"cy", "cy", .5}, {"dx", "dx", 0}, {"dy", "dy", 0}, {"sx", "sx", 1}, {"sy", "sy", 1},
    {"decay", "fDecay", .98}, {"wave_a", "fWaveAlpha", .8}, {"wave_r", "wave_r", 1}, {"wave_g", "wave_g", 1},
    {"wave_b", "wave_b", 1}, {"wave_x", "wave_x", .5}, {"wave_y", "wave_y", .5},
    {"wave_mystery", "fWaveParam", 0}, {"wave_mode", "nWaveMode", 0},
    {"ob_size", "ob_size", .01}, {"ob_r", "ob_r", 0}, {"ob_g", "ob_g", 0}, {"ob_b", "ob_b", 0}, {"ob_a", "ob_a", 0},
    {"ib_size", "ib_size", .01}, {"ib_r", "ib_r", .25}, {"ib_g", "ib_g", .25}, {"ib_b", "ib_b", .25}, {"ib_a", "ib_a", 0},
    {"mv_x", "nMotionVectorsX", 12}, {"mv_y", "nMotionVectorsY", 9}, {"mv_dx", "mv_dx", 0}, {"mv_dy", "mv_dy", 0},
    {"mv_l", "mv_l", .9}, {"mv_r", "mv_r", 1}, {"mv_g", "mv_g", 1}, {"mv_b", "mv_b", 1}, {"mv_a", "mv_a", 0},
    {"echo_zoom", "fVideoEchoZoom", 2}, {"echo_alpha", "fVideoEchoAlpha", 0},
    {"echo_orient", "nVideoEchoOrientation", 0}, {"wave_usedots", "bWaveDots", 0},
    {"wave_thick", "bWaveThick", 0}, {"wave_additive", "bAdditiveWaves", 0},
    {"wave_brighten", "bMaximizeWaveColor", 1}, {"darken_center", "bDarkenCenter", 0},
    {"gamma", "fGammaAdj", 2}, {"wrap", "bTexWrap", 1}, {"invert", "bInvert", 0},
    {"brighten", "bBrighten", 0}, {"darken", "bDarken", 0}, {"solarize", "bSolarize", 0},
};

enum { SH_X, SH_Y, SH_RAD, SH_ANG, SH_TEX_ZOOM, SH_TEX_ANG, SH_SIDES, SH_ADDITIVE, SH_TEXTURED, SH_NUM_INST,
       SH_THICK, SH_R, SH_G, SH_B, SH_A, SH_R2, SH_G2, SH_B2, SH_A2, SH_BR, SH_BG, SH_BB, SH_BA, SH_N };

static const struct {
  const char *var, *key;
  double      def;
} SHP[SH_N] = {
    {"x", "x", .5}, {"y", "y", .5}, {"rad", "rad", .1}, {"ang", "ang", 0}, {"tex_zoom", "tex_zoom", 1},
    {"tex_ang", "tex_ang", 0}, {"sides", "sides", 4}, {"additive", "additive", 0}, {"textured", "textured", 0},
    {"num_inst", "num_inst", 1}, {"thick", "thickOutline", 0}, {"r", "r", 1}, {"g", "g", 0}, {"b", "b", 0},
    {"a", "a", 1}, {"r2", "r2", 0}, {"g2", "g2", 1}, {"b2", "b2", 0}, {"a2", "a2", 0},
    {"border_r", "border_r", 1}, {"border_g", "border_g", 1}, {"border_b", "border_b", 1}, {"border_a", "border_a", .1},
};

typedef struct {
  bool     enabled, spectrum, dots, thick, additive;
  int      samples, sep;
  float    scaling, smoothing, r, g, b, a;
  EelVM    vm;
  EelNode *init, *pf, *pp;
  Common   com;
  double  *t[NT], t_init[NT];
  double  *v_r, *v_g, *v_b, *v_a, *v_samples, *v_sample, *v_value1, *v_value2, *v_x, *v_y;
} MWave;

typedef struct {
  bool     enabled;
  EelVM    vm;
  EelNode *init, *pf;
  Common   com;
  double  *t[NT], t_init[NT];
  double   base[SH_N], *v[SH_N], *v_instance;
} MShape;

static struct {
  char     name[200];
  bool     loaded;
  EelVM    pf_vm, pv_vm;
  EelNode *nodes, *pf_init, *pf, *pv;
  Common   pf_com, pv_com;
  double   base[PF_N], *v[PF_N], q_init[NQ];
  double  *pv_x, *pv_y, *pv_rad, *pv_ang, *pv_m[10];
  float    wave_scale, wave_smoothing, mod_start, mod_end, warp_speed, warp_scale;
  bool     mod_alpha;
  MWave    wave[NWAVE];
  MShape   shape[NSHAPE];
  Shader  *warp_sh, *comp_sh;
  float    rand_preset[4], rot_base[24][3], rot_rate[24][3], rot_shift[24][3];
  double   start, next_at;
} P;

typedef struct {
  char *k, *v;
} KV;
static KV *g_kv;
static int g_nkv;

static const char *kv(const char *key) {
  for (int i = 0; i < g_nkv; i++)
    if (!strcasecmp(g_kv[i].k, key)) return g_kv[i].v;
  return NULL;
}
static double kvf(const char *key, double def) {
  const char *v = kv(key);
  return v && *v ? strtod(v, NULL) : def;
}

/* Joins "prefix1=", "prefix2=", ... into one text; NULL if there is none. */
static char *kv_code(const char *prefix) {
  char  *out = NULL;
  size_t len = 0;
  for (int n = 1;; n++) {
    char key[64];
    snprintf(key, sizeof key, "%s%d", prefix, n);
    const char *v = kv(key);
    if (!v) break;
    if (*v == '`') v++;
    size_t add = strlen(v);
    out        = realloc(out, len + add + 2);
    memcpy(out + len, v, add);
    len += add;
    out[len++] = '\n';
    out[len]   = 0;
  }
  return out;
}

/* ---- the images some presets' shaders use, from a "textures" folder ---- */

typedef struct {
  char     name[48];
  uint8_t *px;
  int      w, h;
  unsigned used;
} Image;

static Image    g_img[6];
static unsigned g_img_clock;

static bool image_ext(const char *ext) {
  return !strcasecmp(ext, ".jpg") || !strcasecmp(ext, ".jpeg") || !strcasecmp(ext, ".png") ||
         !strcasecmp(ext, ".bmp") || !strcasecmp(ext, ".tga");
}

/* Finds "<name>.<image type>" in a folder, whatever its capitals; a name
   like "rand03" means any image. */
static bool find_image_file(const char *dir, const char *name, char *out, size_t n) {
  if (strlen(dir) + 300 > n) return false;
  DIR *d = opendir(dir);
  if (!d) return false;
  bool   any = !strncasecmp(name, "rand", 4) && isdigit((unsigned char)name[4]);
  int    seen = 0;
  size_t len = strlen(name);
  bool   found = false;
  for (struct dirent *e; (e = readdir(d));) {
    const char *dot = strrchr(e->d_name, '.');
    if (!dot || !image_ext(dot)) continue;
    if (any) {
      if (rnd() % (uint32_t)++seen == 0) snprintf(out, n, "%s/%s", dir, e->d_name), found = true;
    } else if ((size_t)(dot - e->d_name) == len && !strncasecmp(e->d_name, name, len)) {
      snprintf(out, n, "%s/%s", dir, e->d_name);
      found = true;
      break;
    }
  }
  closedir(d);
  return found;
}

static const uint8_t *load_image(const char *preset_dir, const char *name, int *w, int *h) {
  Image *slot = &g_img[0];
  for (int i = 0; i < 6; i++) {
    if (g_img[i].px && !strcasecmp(g_img[i].name, name)) {
      g_img[i].used = ++g_img_clock;
      return *w = g_img[i].w, *h = g_img[i].h, g_img[i].px;
    }
    if (g_img[i].used < slot->used) slot = &g_img[i];
  }
  char dirs[4][800], path[1100];
  snprintf(dirs[0], sizeof dirs[0], "%s/textures", preset_dir ? preset_dir : ".");
  snprintf(dirs[1], sizeof dirs[1], "%s/../textures", preset_dir ? preset_dir : ".");
  data_path(dirs[2], sizeof dirs[2], "textures");
  snprintf(dirs[3], sizeof dirs[3], "%s/textures", g_cfg.assets_dir);
  bool found = false;
  for (int i = 0; i < 4 && !found; i++) found = find_image_file(dirs[i], name, path, sizeof path);
  if (!found) return NULL;
  int      comp;
  size_t   len;
  char    *file = read_file(path, &len);
  uint8_t *px   = file ? stbi_load_from_memory((const stbi_uc *)file, (int)len, w, h, &comp, 4) : NULL;
  free(file);
  if (!px) return NULL;
  while (*w > 1024 || *h > 1024) { /* halve it; nothing here is drawn that large */
    int nw = *w / 2, nh = *h / 2;
    for (int y = 0; y < nh; y++)
      for (int x = 0; x < nw; x++)
        for (int k = 0; k < 4; k++) {
          const uint8_t *q = px + ((size_t)(y * 2) * (size_t)*w + (size_t)(x * 2)) * 4 + k;
          px[((size_t)y * (size_t)nw + (size_t)x) * 4 + k] = (uint8_t)((q[0] + q[4] + q[(size_t)*w * 4] + q[(size_t)*w * 4 + 4]) / 4);
        }
    *w = nw, *h = nh;
  }
  free(slot->px);
  snprintf(slot->name, sizeof slot->name, "%s", name);
  slot->px = px, slot->w = *w, slot->h = *h, slot->used = ++g_img_clock;
  return px;
}

static void bind_common(EelVM *vm, Common *c) {
  c->time = eel_var(vm, "time"), c->fps = eel_var(vm, "fps"), c->frame = eel_var(vm, "frame");
  c->progress = eel_var(vm, "progress"), c->bass = eel_var(vm, "bass"), c->mid = eel_var(vm, "mid");
  c->treb = eel_var(vm, "treb"), c->bass_att = eel_var(vm, "bass_att"), c->mid_att = eel_var(vm, "mid_att");
  c->treb_att = eel_var(vm, "treb_att"), c->meshx = eel_var(vm, "meshx"), c->meshy = eel_var(vm, "meshy");
  c->pixelsx = eel_var(vm, "pixelsx"), c->pixelsy = eel_var(vm, "pixelsy");
  c->aspectx = eel_var(vm, "aspectx"), c->aspecty = eel_var(vm, "aspecty");
  for (int i = 0; i < NQ; i++) {
    char name[8];
    snprintf(name, sizeof name, "q%d", i + 1);
    c->q[i] = eel_var(vm, name);
  }
}

static void load_common(const Common *c) {
  *c->time = g_time - P.start, *c->fps = g_fps, *c->frame = g_frame;
  double span = P.next_at - P.start;
  *c->progress = span > 0 ? (g_time - P.start) / span : 0;
  *c->bass = s_imm_rel[0], *c->mid = s_imm_rel[1], *c->treb = s_imm_rel[2];
  *c->bass_att = s_avg_rel[0], *c->mid_att = s_avg_rel[1], *c->treb_att = s_avg_rel[2];
  *c->meshx = GX, *c->meshy = GY, *c->pixelsx = W, *c->pixelsy = H;
  *c->aspectx = g_iax, *c->aspecty = g_iay;
}

static void bind_t(EelVM *vm, double *t[NT]) {
  for (int i = 0; i < NT; i++) {
    char name[8];
    snprintf(name, sizeof name, "t%d", i + 1);
    t[i] = eel_var(vm, name);
  }
}

static EelNode *compile_block(EelVM *vm, const char *prefix, const char *what) {
  char *src = kv_code(prefix);
  if (!src) return NULL;
  EelNode *code = eel_compile(vm, src, &P.nodes);
  if (!code) log_msg("milk: %s: could not read the %s equations", P.name, what);
  free(src);
  return code;
}

static void preset_unload(void) {
  eel_free_nodes(&P.nodes);
  eel_vm_free(&P.pf_vm), eel_vm_free(&P.pv_vm);
  for (int i = 0; i < NWAVE; i++) eel_vm_free(&P.wave[i].vm);
  for (int i = 0; i < NSHAPE; i++) eel_vm_free(&P.shape[i].vm);
  shader_free(P.warp_sh), shader_free(P.comp_sh);
  memset(&P, 0, sizeof P);
}

static void set_size(int w, int h) {
  if (w == W && h == H && g_tex[0]) return;
  W = w, H = h;
  for (int i = 0; i < 2; i++) free(g_tex[i]), g_tex[i] = calloc((size_t)w * (size_t)h, 4);
  free(g_out), g_out = calloc((size_t)w * (size_t)h, 4);
  free(g_scratch), g_scratch = calloc((size_t)w * (size_t)h, 4);
  for (int i = 0; i < 3; i++) {
    g_bw[i] = w >> (i + 1), g_bh[i] = h >> (i + 1);
    free(g_blur[i]), g_blur[i] = calloc((size_t)g_bw[i] * (size_t)g_bh[i], 4);
  }
}

/* Loads a preset from its text (which is cut up in place). False if it
   cannot be shown; `why` then says so. */
static bool preset_load(const char *name, const char *dir, char *text, char *why, size_t whyn) {
  preset_unload();
  eel_reset_globals();
  shader_textures_reset();
  snprintf(P.name, sizeof P.name, "%s", name);

  int cap = 0;
  g_nkv   = 0;
  for (char *line = text; line && *line;) {
    char *eol = line + strcspn(line, "\r\n"), *next = *eol ? eol + 1 : NULL;
    *eol      = 0;
    char *eq  = strchr(line, '=');
    if (eq) {
      *eq = 0;
      if (g_nkv == cap) cap = cap ? cap * 2 : 512, g_kv = realloc(g_kv, (size_t)cap * sizeof(KV));
      while (*line == ' ' || *line == '\t') line++;
      g_kv[g_nkv].k = line, g_kv[g_nkv].v = eq + 1, g_nkv++;
    }
    line = next;
  }

  int version = (int)kvf("MILKDROP_PRESET_VERSION", 100);
  int ps_warp = version < 200 ? 0 : (int)kvf(version == 200 ? "PSVERSION" : "PSVERSION_WARP", 2);
  int ps_comp = version < 200 ? 0 : (int)kvf(version == 200 ? "PSVERSION" : "PSVERSION_COMP", 2);
  for (int pass = 0; pass < 2; pass++) {
    char *src = (pass ? ps_comp : ps_warp) > 0 ? kv_code(pass ? "comp_" : "warp_") : NULL;
    if (!src) continue;
    char    err[320];
    Shader *sh = shader_compile(src, err, sizeof err);
    free(src);
    if (!sh) {
      snprintf(why, whyn, "%s shader: %s", pass ? "composite" : "warp", err);
      preset_unload();
      return false;
    }
    if (pass) P.comp_sh = sh;
    else P.warp_sh = sh;
  }

  for (int slot = 0; shader_texture_name(slot); slot++) {
    int            iw, ih;
    const uint8_t *px = load_image(dir, shader_texture_name(slot), &iw, &ih);
    if (!px) {
      snprintf(why, whyn, "needs the image \"%s\", which is not in the textures folder", shader_texture_name(slot));
      preset_unload();
      return false;
    }
    shader_texture_set(slot, px, iw, ih);
  }

  for (int i = 0; i < PF_N; i++) P.base[i] = kvf(PF[i].key, PF[i].def);
  if (!kv("mv_a")) P.base[PF_MV_A] = kvf("bMotionVectorsOn", 0) != 0 ? 1 : 0;
  P.wave_scale = (float)kvf("fWaveScale", 1), P.wave_smoothing = (float)kvf("fWaveSmoothing", 0.75);
  P.mod_alpha = kvf("bModWaveAlphaByVolume", 0) != 0;
  P.mod_start = (float)kvf("fModWaveAlphaStart", 0.75), P.mod_end = (float)kvf("fModWaveAlphaEnd", 0.95);
  P.warp_speed = (float)kvf("fWarpAnimSpeed", 1), P.warp_scale = (float)kvf("fWarpScale", 1);

  if (g_gl) {
    set_size(GL_W, GL_H);
    if (!mgl_begin(GL_W, GL_H, 1920, 1080) || !mgl_preset(P.warp_sh, P.comp_sh, why, whyn)) {
      if (!why[0]) snprintf(why, whyn, "the graphics chip could not be set up");
      preset_unload();
      return false;
    }
  } else
    set_size(P.warp_sh || P.comp_sh ? 512 : 1024, P.warp_sh || P.comp_sh ? 256 : 512);
  P.start = g_time, P.next_at = g_time + 24 + 10 * frand();
  for (int i = 0; i < 4; i++) P.rand_preset[i] = frand();
  for (int i = 0; i < 24; i++)
    for (int k = 0; k < 3; k++)
      P.rot_base[i][k] = frand() * 6.2832f, P.rot_rate[i][k] = frand() * 2 - 1, P.rot_shift[i][k] = frand() * 2 - 1;

  /* the preset's own equations */
  bind_common(&P.pf_vm, &P.pf_com), bind_common(&P.pv_vm, &P.pv_com);
  for (int i = 0; i < PF_N; i++) P.v[i] = eel_var(&P.pf_vm, PF[i].var);
  P.pv_x = eel_var(&P.pv_vm, "x"), P.pv_y = eel_var(&P.pv_vm, "y");
  P.pv_rad = eel_var(&P.pv_vm, "rad"), P.pv_ang = eel_var(&P.pv_vm, "ang");
  for (int i = 0; i < 10; i++) P.pv_m[i] = eel_var(&P.pv_vm, PF[i].var);
  P.pf_init = compile_block(&P.pf_vm, "per_frame_init_", "start-up");
  P.pf      = compile_block(&P.pf_vm, "per_frame_", "per-frame");
  P.pv      = compile_block(&P.pv_vm, "per_pixel_", "per-vertex");
  load_common(&P.pf_com);
  for (int i = 0; i < PF_N; i++) *P.v[i] = P.base[i];
  eel_run(P.pf_init);
  for (int i = 0; i < NQ; i++) P.q_init[i] = *P.pf_com.q[i];

  for (int i = 0; i < NWAVE; i++) {
    MWave *w = &P.wave[i];
    char   key[64], pre[32];
    #define WKEY(s) (snprintf(key, sizeof key, "wavecode_%d_%s", i, s), key)
    w->enabled = kvf(WKEY("enabled"), 0) != 0;
    if (!w->enabled) continue;
    w->samples = (int)kvf(WKEY("samples"), 512), w->sep = (int)kvf(WKEY("sep"), 0);
    w->spectrum = kvf(WKEY("bSpectrum"), 0) != 0, w->dots = kvf(WKEY("bUseDots"), 0) != 0;
    w->thick = kvf(WKEY("bDrawThick"), 0) != 0, w->additive = kvf(WKEY("bAdditive"), 0) != 0;
    w->scaling = (float)kvf(WKEY("scaling"), 1), w->smoothing = (float)kvf(WKEY("smoothing"), 0.5);
    w->r = (float)kvf(WKEY("r"), 1), w->g = (float)kvf(WKEY("g"), 1);
    w->b = (float)kvf(WKEY("b"), 1), w->a = (float)kvf(WKEY("a"), 1);
    bind_common(&w->vm, &w->com), bind_t(&w->vm, w->t);
    w->v_r = eel_var(&w->vm, "r"), w->v_g = eel_var(&w->vm, "g"), w->v_b = eel_var(&w->vm, "b");
    w->v_a = eel_var(&w->vm, "a"), w->v_samples = eel_var(&w->vm, "samples");
    w->v_sample = eel_var(&w->vm, "sample"), w->v_value1 = eel_var(&w->vm, "value1");
    w->v_value2 = eel_var(&w->vm, "value2"), w->v_x = eel_var(&w->vm, "x"), w->v_y = eel_var(&w->vm, "y");
    snprintf(pre, sizeof pre, "wave_%d_init", i), w->init = compile_block(&w->vm, pre, "wave start-up");
    snprintf(pre, sizeof pre, "wave_%d_per_frame", i), w->pf = compile_block(&w->vm, pre, "wave per-frame");
    snprintf(pre, sizeof pre, "wave_%d_per_point", i), w->pp = compile_block(&w->vm, pre, "wave per-point");
    load_common(&w->com);
    for (int k = 0; k < NQ; k++) *w->com.q[k] = P.q_init[k];
    eel_run(w->init);
    for (int k = 0; k < NT; k++) w->t_init[k] = *w->t[k];
  }
  for (int i = 0; i < NSHAPE; i++) {
    MShape *s = &P.shape[i];
    char    key[64], pre[32];
    #define SKEY(s) (snprintf(key, sizeof key, "shapecode_%d_%s", i, s), key)
    s->enabled = kvf(SKEY("enabled"), 0) != 0;
    if (!s->enabled) continue;
    bind_common(&s->vm, &s->com), bind_t(&s->vm, s->t);
    for (int k = 0; k < SH_N; k++) s->base[k] = kvf(SKEY(SHP[k].key), SHP[k].def), s->v[k] = eel_var(&s->vm, SHP[k].var);
    s->v_instance = eel_var(&s->vm, "instance");
    snprintf(pre, sizeof pre, "shape_%d_init", i), s->init = compile_block(&s->vm, pre, "shape start-up");
    snprintf(pre, sizeof pre, "shape_%d_per_frame", i), s->pf = compile_block(&s->vm, pre, "shape per-frame");
    load_common(&s->com);
    for (int k = 0; k < NQ; k++) *s->com.q[k] = P.q_init[k];
    eel_run(s->init);
    for (int k = 0; k < NT; k++) s->t_init[k] = *s->t[k];
  }
  P.loaded = true;
  return true;
}

/* A per-frame value, with anything that is not a number read as 0. */
static float pf(int i) {
  double v = *P.v[i];
  return isfinite(v) ? (float)v : 0;
}

/* ------------------------------------------------------------- drawing */

static uint32_t *D; /* the picture being drawn on */


typedef struct {
  int r, g, b, a; /* colour 0..255, opacity 0..256 */
} Col;

/* MilkDrop turns 0..1 into a byte without clamping, so 1.2 wraps round. */
static int byte_of(double v) {
  return isfinite(v) && fabs(v) < 1e6 ? ((int)(v * 255)) & 255 : 0;
}
static Col col_wrapped(double r, double g, double b, double a) {
  int ai = byte_of(a);
  Col c  = {byte_of(r), byte_of(g), byte_of(b), ai + (ai >> 7)};
  return c;
}
static float clamp01(float v) {
  return v > 0 ? (v < 1 ? v : 1) : 0;
}
static Col col_clamped(float r, float g, float b, float a) {
  int ai = (int)(clamp01(a) * 255);
  Col c  = {(int)(clamp01(r) * 255), (int)(clamp01(g) * 255), (int)(clamp01(b) * 255), ai + (ai >> 7)};
  return c;
}

static inline void blend(uint32_t *p, int r, int g, int b, int a, bool add) {
  uint32_t d  = *p;
  int      dr = (int)(d >> 16 & 255), dg = (int)(d >> 8 & 255), db = (int)(d & 255);
  if (add) {
    dr += (r * a) >> 8, dg += (g * a) >> 8, db += (b * a) >> 8;
    if (dr > 255) dr = 255;
    if (dg > 255) dg = 255;
    if (db > 255) db = 255;
  } else {
    dr += ((r - dr) * a) >> 8, dg += ((g - dg) * a) >> 8, db += ((b - db) * a) >> 8;
  }
  *p = 0xFF000000u | (uint32_t)dr << 16 | (uint32_t)dg << 8 | (uint32_t)db;
}

static void dot(float x, float y, int size, Col c, bool add) {
  if (!(fabsf(x) < 1e5f) || !(fabsf(y) < 1e5f) || c.a <= 0) return;
  int x0 = (int)floorf(x), y0 = (int)floorf(y);
  if (g_gl) {
    mgl_rect((float)x0, (float)y0, (float)(x0 + size), (float)(y0 + size), (const int *)&c, add);
    return;
  }
  for (int j = y0; j < y0 + size; j++)
    for (int i = x0; i < x0 + size; i++)
      if (i >= 0 && j >= 0 && i < W && j < H) blend(&D[j * W + i], c.r, c.g, c.b, c.a, add);
}

/* A line from one pixel to another, its colour sliding from c0 to c1. The
   last pixel is left to whatever line continues from there. */
static void line(float x0, float y0, float x1, float y1, Col c0, Col c1, bool add) {
  if (!(fabsf(x0) < 1e5f) || !(fabsf(y0) < 1e5f) || !(fabsf(x1) < 1e5f) || !(fabsf(y1) < 1e5f)) return;
  if ((x0 < 0 && x1 < 0) || (y0 < 0 && y1 < 0) || (x0 >= W && x1 >= W) || (y0 >= H && y1 >= H)) return;
  if (g_gl) {
    mgl_line(floorf(x0), floorf(y0), floorf(x1), floorf(y1), (const int *)&c0, (const int *)&c1, add);
    return;
  }
  int ix0 = (int)floorf(x0), iy0 = (int)floorf(y0), ix1 = (int)floorf(x1), iy1 = (int)floorf(y1);
  int steps = abs(ix1 - ix0) > abs(iy1 - iy0) ? abs(ix1 - ix0) : abs(iy1 - iy0);
  if (steps == 0 || steps > 16384) return;
  float inv = 1.0f / (float)steps;
  bool  flat = !memcmp(&c0, &c1, sizeof c0);
  for (int i = 0; i < steps; i++) {
    float t = (float)i * inv;
    int   x = ix0 + (int)lroundf((float)(ix1 - ix0) * t), y = iy0 + (int)lroundf((float)(iy1 - iy0) * t);
    if (x < 0 || y < 0 || x >= W || y >= H) continue;
    if (flat)
      blend(&D[y * W + x], c0.r, c0.g, c0.b, c0.a, add);
    else
      blend(&D[y * W + x], c0.r + (int)((float)(c1.r - c0.r) * t), c0.g + (int)((float)(c1.g - c0.g) * t),
            c0.b + (int)((float)(c1.b - c0.b) * t), c0.a + (int)((float)(c1.a - c0.a) * t), add);
  }
}

typedef struct {
  float x, y, u, v; /* pixels; texture position 0..1 */
  float c[4];       /* r, g, b 0..255 and opacity 0..256 */
} Vtx;

static inline uint32_t tex_point(const uint32_t *tex, float u, float v) {
  int x = (int)floorf(u * (float)W), y = (int)floorf(v * (float)H);
  return tex[(y & (H - 1)) * W + (x & (W - 1))];
}

/* A filled triangle with colours blended between its corners, optionally
   multiplied by the previous picture. Shared edges are drawn exactly once. */
static void triangle(const Vtx *a, const Vtx *b, const Vtx *c, bool add, const uint32_t *tex) {
  if (g_gl) {
    for (const Vtx *q = a; q; q = q == a ? b : q == b ? c : NULL)
      if (!(fabsf(q->x) < 16000.0f) || !(fabsf(q->y) < 16000.0f)) return;
    mgl_triangle(&a->x, &b->x, &c->x, add, tex != NULL);
    return;
  }
  const Vtx *v[3] = {a, b, c};
  int64_t    X[3], Y[3];
  for (int i = 0; i < 3; i++) {
    if (!(fabsf(v[i]->x) < 16000.0f) || !(fabsf(v[i]->y) < 16000.0f)) return;
    X[i] = lroundf(v[i]->x * 16.0f), Y[i] = lroundf(v[i]->y * 16.0f);
  }
  int64_t area = (X[1] - X[0]) * (Y[2] - Y[0]) - (Y[1] - Y[0]) * (X[2] - X[0]);
  if (area == 0) return;
  if (area < 0) {
    const Vtx *tv = v[1];
    v[1] = v[2], v[2] = tv;
    int64_t t = X[1];
    X[1] = X[2], X[2] = t, t = Y[1], Y[1] = Y[2], Y[2] = t;
    area = -area;
  }
  int64_t minx = X[0] < X[1] ? (X[0] < X[2] ? X[0] : X[2]) : (X[1] < X[2] ? X[1] : X[2]);
  int64_t maxx = X[0] > X[1] ? (X[0] > X[2] ? X[0] : X[2]) : (X[1] > X[2] ? X[1] : X[2]);
  int64_t miny = Y[0] < Y[1] ? (Y[0] < Y[2] ? Y[0] : Y[2]) : (Y[1] < Y[2] ? Y[1] : Y[2]);
  int64_t maxy = Y[0] > Y[1] ? (Y[0] > Y[2] ? Y[0] : Y[2]) : (Y[1] > Y[2] ? Y[1] : Y[2]);
  int x0 = (int)(minx >> 4), x1 = (int)(maxx >> 4), y0 = (int)(miny >> 4), y1 = (int)(maxy >> 4);
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 >= W) x1 = W - 1;
  if (y1 >= H) y1 = H - 1;
  /* edge i runs from corner i+1 to corner i+2 and is opposite corner i */
  int64_t ex[3], ey[3];
  bool    own[3]; /* points exactly on this edge belong to this triangle */
  for (int i = 0; i < 3; i++) {
    int p = (i + 1) % 3, q = (i + 2) % 3;
    ex[i] = X[q] - X[p], ey[i] = Y[q] - Y[p];
    own[i] = ey[i] < 0 || (ey[i] == 0 && ex[i] < 0);
  }
  float inv = 1.0f / (float)area;
  for (int y = y0; y <= y1; y++) {
    int64_t py = (int64_t)y * 16 + 8;
    for (int x = x0; x <= x1; x++) {
      int64_t px = (int64_t)x * 16 + 8, w[3];
      bool    in = true;
      for (int i = 0; i < 3 && in; i++) {
        int p = (i + 1) % 3;
        w[i]  = ex[i] * (py - Y[p]) - ey[i] * (px - X[p]);
        in    = w[i] > 0 || (w[i] == 0 && own[i]);
      }
      if (!in) continue;
      float l0 = (float)w[0] * inv, l1 = (float)w[1] * inv, l2 = (float)w[2] * inv;
      float r = v[0]->c[0] * l0 + v[1]->c[0] * l1 + v[2]->c[0] * l2;
      float g = v[0]->c[1] * l0 + v[1]->c[1] * l1 + v[2]->c[1] * l2;
      float bl = v[0]->c[2] * l0 + v[1]->c[2] * l1 + v[2]->c[2] * l2;
      float al = v[0]->c[3] * l0 + v[1]->c[3] * l1 + v[2]->c[3] * l2;
      if (tex) {
        uint32_t t = tex_point(tex, v[0]->u * l0 + v[1]->u * l1 + v[2]->u * l2, v[0]->v * l0 + v[1]->v * l1 + v[2]->v * l2);
        r *= (float)(t >> 16 & 255) * (1.0f / 255.0f), g *= (float)(t >> 8 & 255) * (1.0f / 255.0f);
        bl *= (float)(t & 255) * (1.0f / 255.0f);
      }
      blend(&D[y * W + x], (int)r, (int)g, (int)bl, (int)al, add);
    }
  }
}

static void rect(float fx0, float fy0, float fx1, float fy1, Col c) {
  if (g_gl) {
    mgl_rect(floorf(fx0), floorf(fy0), floorf(fx1), floorf(fy1), (const int *)&c, false);
    return;
  }
  int x0 = (int)floorf(fx0), y0 = (int)floorf(fy0), x1 = (int)floorf(fx1), y1 = (int)floorf(fy1);
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > W) x1 = W;
  if (y1 > H) y1 = H;
  for (int y = y0; y < y1; y++)
    for (int x = x0; x < x1; x++) blend(&D[y * W + x], c.r, c.g, c.b, c.a, false);
}

/* From MilkDrop's -1..1 drawing space to pixels. */
static inline float px_of(float x) {
  return (x + 1) * 0.5f * (float)W;
}
static inline float py_of(float y) {
  return (y + 1) * 0.5f * (float)H;
}

/* Adds a point between each pair, on a smooth curve through its neighbours. */
static int smooth_wave(const float *xi, const float *yi, const Col *ci, int n, float *xo, float *yo, Col *co) {
  const float c1 = -0.15f, c2 = 1.15f, c3 = 1.15f, c4 = -0.15f, inv = 1.0f / (c1 + c2 + c3 + c4);
  int         j = 0, below = 0, above2 = 1;
  for (int i = 0; i < n - 1; i++) {
    int above = above2;
    above2    = i + 2 < n - 1 ? i + 2 : n - 1;
    xo[j] = xi[i], yo[j] = yi[i], co[j] = ci[i];
    xo[j + 1] = (c1 * xi[below] + c2 * xi[i] + c3 * xi[above] + c4 * xi[above2]) * inv;
    yo[j + 1] = (c1 * yi[below] + c2 * yi[i] + c3 * yi[above] + c4 * yi[above2]) * inv;
    co[j + 1] = ci[i];
    below     = i;
    j += 2;
  }
  xo[j] = xi[n - 1], yo[j] = yi[n - 1], co[j] = ci[n - 1];
  return j + 1;
}

/* Draws points given in -1..1 space as a strip of lines, or as dots. */
static void draw_strip(const float *x, const float *y, const Col *c, int n, bool dots, bool thick, bool add, bool flip_y) {
  static const int ox[4] = {0, 1, 1, 0}, oy[4] = {0, 0, 1, 1};
  int              passes = thick && !dots ? 4 : 1, size = (W >= 1024 ? 2 : 1) + (thick ? 1 : 0);
  for (int p = 0; p < passes; p++)
    for (int i = 0; i < n; i++) {
      float ax = px_of(x[i]) + (float)ox[p], ay = py_of(flip_y ? -y[i] : y[i]) + (float)oy[p];
      if (dots)
        dot(ax, ay, size, c[i], add);
      else if (i + 1 < n)
        line(ax, ay, px_of(x[i + 1]) + (float)ox[p], py_of(flip_y ? -y[i + 1] : y[i + 1]) + (float)oy[p], c[i], c[i + 1], add);
    }
}

static void draw_shapes(const uint32_t *prev) {
  for (int s = 0; s < NSHAPE; s++) {
    MShape *sh = &P.shape[s];
    if (!sh->enabled) continue;
    int count = (int)sh->base[SH_NUM_INST];
    if (count > 1024) count = 1024;
    for (int inst = 0; inst < count; inst++) {
      load_common(&sh->com);
      for (int k = 0; k < NQ; k++) *sh->com.q[k] = *P.pf_com.q[k];
      for (int k = 0; k < NT; k++) *sh->t[k] = sh->t_init[k];
      for (int k = 0; k < SH_N; k++) *sh->v[k] = sh->base[k];
      *sh->v_instance = inst;
      eel_run(sh->pf);
      #define SV(k) (isfinite(*sh->v[k]) ? (float)*sh->v[k] : 0.0f)
      int sides = (int)SV(SH_SIDES);
      sides     = sides < 3 ? 3 : sides > 100 ? 100 : sides;
      bool  add = (int)SV(SH_ADDITIVE) != 0, textured = (int)SV(SH_TEXTURED) != 0;
      float cx = SV(SH_X) * 2 - 1, cy = SV(SH_Y) * -2 + 1, rad = SV(SH_RAD), ang = SV(SH_ANG);
      float tang = SV(SH_TEX_ANG), tzoom = SV(SH_TEX_ZOOM);
      if (tzoom == 0) tzoom = 1;
      Col   inner = col_wrapped(*sh->v[SH_R], *sh->v[SH_G], *sh->v[SH_B], *sh->v[SH_A]);
      Col   outer = col_wrapped(*sh->v[SH_R2], *sh->v[SH_G2], *sh->v[SH_B2], *sh->v[SH_A2]);
      Vtx   v[102];
      float ex[102], ey[102];
      v[0].x = px_of(cx), v[0].y = py_of(cy), v[0].u = 0.5f, v[0].v = 0.5f;
      v[0].c[0] = (float)inner.r, v[0].c[1] = (float)inner.g, v[0].c[2] = (float)inner.b, v[0].c[3] = (float)inner.a;
      for (int j = 1; j <= sides + 1; j++) {
        float t = (float)((j - 1) % sides) / (float)sides * 6.2831853f + 0.7853982f;
        ex[j] = cx + rad * cosf(t + ang) * g_ay, ey[j] = cy + rad * sinf(t + ang);
        v[j].x = px_of(ex[j]), v[j].y = py_of(ey[j]);
        v[j].u = 0.5f + 0.5f * cosf(t + tang) / tzoom * g_ay, v[j].v = 0.5f + 0.5f * sinf(t + tang) / tzoom;
        v[j].c[0] = (float)outer.r, v[j].c[1] = (float)outer.g, v[j].c[2] = (float)outer.b, v[j].c[3] = (float)outer.a;
      }
      if (inner.a > 0 || outer.a > 0)
        for (int j = 1; j <= sides; j++) triangle(&v[0], &v[j], &v[j + 1], add, textured ? prev : NULL);
      Col border = col_wrapped(*sh->v[SH_BR], *sh->v[SH_BG], *sh->v[SH_BB], *sh->v[SH_BA]);
      if (*sh->v[SH_BA] > 0 && border.a > 0) {
        Col cols[102];
        for (int j = 0; j <= sides; j++) cols[j] = border;
        draw_strip(ex + 1, ey + 1, cols, sides + 1, false, (int)SV(SH_THICK) != 0, add, false);
      }
    }
  }
}

static void draw_custom_waves(void) {
  for (int s = 0; s < NWAVE; s++) {
    MWave *w = &P.wave[s];
    if (!w->enabled) continue;
    int max_samples = w->spectrum ? 512 : 480;
    load_common(&w->com);
    for (int k = 0; k < NQ; k++) *w->com.q[k] = *P.pf_com.q[k];
    for (int k = 0; k < NT; k++) *w->t[k] = w->t_init[k];
    *w->v_r = w->r, *w->v_g = w->g, *w->v_b = w->b, *w->v_a = w->a, *w->v_samples = w->samples;
    eel_run(w->pf);
    double asked = *w->v_samples;
    int    n     = isfinite(asked) ? (int)(asked < 512 ? asked : 512) : 0;
    if (n > max_samples) n = max_samples;
    if (n < 2 && !(w->dots && n >= 1)) continue;
    double keep[4] = {*w->v_r, *w->v_g, *w->v_b, *w->v_a};

    static float data[2][512], xs[512], ys[512], xo[1024], yo[1024];
    static Col   cs[512], co[1024];
    float        mult = (w->spectrum ? 0.15f : 0.004f) * w->scaling * P.wave_scale;
    const float *src  = w->spectrum ? s_spec : s_raw;
    int          limit = w->spectrum ? 512 : NSAMP;
    int          j0 = w->spectrum ? 0 : (max_samples - n) / 2 - w->sep / 2;
    int          j1 = w->spectrum ? 0 : (max_samples - n) / 2 + w->sep / 2;
    float        t  = w->spectrum ? (float)(max_samples - w->sep) / (float)n : 1;
    float        mix1 = sqrtf(clamp01(w->smoothing * 0.98f)), mix2 = 1 - mix1;
    #define AT(i) src[(i) < 0 ? 0 : (i) >= limit ? limit - 1 : (i)]
    data[0][0] = AT(j0), data[1][0] = AT(j1);
    for (int j = 1; j < n; j++) {
      data[0][j] = AT((int)((float)j * t) + j0) * mix2 + data[0][j - 1] * mix1;
      data[1][j] = AT((int)((float)j * t) + j1) * mix2 + data[1][j - 1] * mix1;
    }
    for (int j = n - 2; j >= 0; j--) {
      data[0][j] = data[0][j] * mix2 + data[0][j + 1] * mix1;
      data[1][j] = data[1][j] * mix2 + data[1][j + 1] * mix1;
    }
    for (int j = 0; j < n; j++) {
      *w->v_sample = n > 1 ? (double)j / (double)(n - 1) : 0;
      *w->v_value1 = data[0][j] * mult, *w->v_value2 = data[1][j] * mult;
      *w->v_x = 0.5 + data[0][j] * mult, *w->v_y = 0.5 + data[1][j] * mult;
      *w->v_r = keep[0], *w->v_g = keep[1], *w->v_b = keep[2], *w->v_a = keep[3];
      eel_run(w->pp);
      double x = *w->v_x, y = *w->v_y;
      xs[j] = isfinite(x) ? (float)(x * 2 - 1) * g_iax : 1e9f;
      ys[j] = isfinite(y) ? (float)(y * -2 + 1) * g_iay : 1e9f;
      cs[j] = col_wrapped(*w->v_r, *w->v_g, *w->v_b, *w->v_a);
    }
    if (w->dots)
      draw_strip(xs, ys, cs, n, true, w->thick, w->additive, false);
    else {
      int m = smooth_wave(xs, ys, cs, n, xo, yo, co);
      draw_strip(xo, yo, co, m, false, w->thick, w->additive, false);
    }
  }
}

/* MilkDrop's built-in waveform, in its eight shapes. */
static void draw_wave(void) {
  const float *fL = s_wave[0], *fR = s_wave[1];
  static float x[NSAMP + 1], y[NSAMP + 1], xo[2 * NSAMP + 8], yo[2 * NSAMP + 8];
  static Col   ci[NSAMP + 1], co[2 * NSAMP + 8];
  float cr = clamp01(pf(PF_WAVE_R)), cg = clamp01(pf(PF_WAVE_G)), cb = clamp01(pf(PF_WAVE_B));
  if (pf(PF_WAVE_BRIGHTEN) != 0) {
    float max = cr > cg ? (cr > cb ? cr : cb) : (cg > cb ? cg : cb);
    if (max > 0.01f) cr /= max, cg /= max, cb /= max;
  }
  float pos_x = pf(PF_WAVE_X) * 2 - 1, pos_y = pf(PF_WAVE_Y) * 2 - 1, param = pf(PF_WAVE_MYSTERY);
  int   mode = (int)pf(PF_WAVE_MODE) % 8, n = 480, brk = -1, off = 0;
  if (mode < 0) mode = 0;
  float alpha = pf(PF_WAVE_A), time = (float)g_time;
  if ((mode == 0 || mode == 1 || mode == 4) && (param < -1 || param > 1)) {
    param = param * 0.5f + 0.5f;
    param = fabsf(param - floorf(param)) * 2 - 1;
  }
  float vol_scale = 1;
  if (P.mod_alpha)
    vol_scale = ((s_imm_rel[0] + s_imm_rel[1] + s_imm_rel[2]) * 0.333f - P.mod_start) / (P.mod_end - P.mod_start);
  float by_size = W >= 1024 ? 1.0f : 0.82f; /* dimmer on a smaller picture, as MilkDrop does */
  switch (mode) {
  case 0:
    n /= 2, off = (480 - n) / 2;
    for (int i = 0; i < n; i++) {
      float rad = 0.5f + 0.4f * fR[i + off] + param, ang = (float)i / (float)(n - 1) * 6.28f + time * 0.2f;
      if (i < n / 10) {
        float mix = 0.5f - 0.5f * cosf((float)i / ((float)n * 0.1f) * 3.1416f);
        rad       = (0.5f + 0.4f * fR[i + n + off] + param) * (1 - mix) + rad * mix;
      }
      x[i] = rad * cosf(ang) * g_ay + pos_x, y[i] = rad * sinf(ang) * g_ax + pos_y;
    }
    x[n] = x[0], y[n] = y[0], n++;
    break;
  case 1:
    alpha *= 1.25f, n /= 2;
    for (int i = 0; i < n; i++) {
      float rad = 0.53f + 0.43f * fR[i] + param, ang = fL[i + 32] * 1.57f + time * 2.3f;
      x[i] = rad * cosf(ang) * g_ay + pos_x, y[i] = rad * sinf(ang) * g_ax + pos_y;
    }
    break;
  case 2:
  case 3:
    if (mode == 2) alpha *= 0.11f * by_size;
    else alpha = 0.22f * by_size * 1.3f * s_imm[2] * s_imm[2];
    for (int i = 0; i < n; i++) x[i] = fR[i] * g_ay + pos_x, y[i] = fL[i + 32] * g_ax + pos_y;
    break;
  case 4: {
    if (n > W / 3) n = W / 3;
    off = (480 - n) / 2;
    float w1 = 0.45f + 0.5f * (param * 0.5f + 0.5f), w2 = 1 - w1;
    for (int i = 0; i < n; i++) {
      x[i] = -1 + 2 * ((float)i / (float)n) + pos_x + fR[i + 25 + off] * 0.44f;
      y[i] = fL[i + off] * 0.47f + pos_y;
      if (i > 1) x[i] = x[i] * w2 + w1 * (x[i - 1] * 2 - x[i - 2]), y[i] = y[i] * w2 + w1 * (y[i - 1] * 2 - y[i - 2]);
    }
    break;
  }
  case 5: {
    alpha *= 0.11f * by_size;
    float cs = cosf(time * 0.3f), sn = sinf(time * 0.3f);
    for (int i = 0; i < n; i++) {
      float x0 = fR[i] * fL[i + 32] + fL[i] * fR[i + 32], y0 = fR[i] * fR[i] - fL[i + 32] * fL[i + 32];
      x[i] = (x0 * cs - y0 * sn) * g_ay + pos_x, y[i] = (x0 * sn + y0 * cs) * g_ax + pos_y;
    }
    break;
  }
  default: { /* 6 and 7: a line, or a pair, at an angle */
    n /= 2;
    if (n > W / 3) n = W / 3;
    off = (480 - n) / 2;
    float ang = 1.57f * param, dx = cosf(ang), dy = sinf(ang);
    float ex[2] = {pos_x * cosf(ang + 1.57f) - dx * 3, pos_x * cosf(ang + 1.57f) + dx * 3};
    float ey[2] = {pos_x * sinf(ang + 1.57f) - dy * 3, pos_x * sinf(ang + 1.57f) + dy * 3};
    for (int i = 0; i < 2; i++)
      for (int j = 0; j < 4; j++) {
        float t    = 0;
        bool  clip = false;
        if (j == 0 && ex[i] > 1.1f) t = (1.1f - ex[1 - i]) / (ex[i] - ex[1 - i]), clip = true;
        if (j == 1 && ex[i] < -1.1f) t = (-1.1f - ex[1 - i]) / (ex[i] - ex[1 - i]), clip = true;
        if (j == 2 && ey[i] > 1.1f) t = (1.1f - ey[1 - i]) / (ey[i] - ey[1 - i]), clip = true;
        if (j == 3 && ey[i] < -1.1f) t = (-1.1f - ey[1 - i]) / (ey[i] - ey[1 - i]), clip = true;
        if (clip) {
          float ddx = ex[i] - ex[1 - i], ddy = ey[i] - ey[1 - i];
          ex[i] = ex[1 - i] + ddx * t, ey[i] = ey[1 - i] + ddy * t;
        }
      }
    dx = (ex[1] - ex[0]) / (float)n, dy = (ey[1] - ey[0]) / (float)n;
    float ang2 = atan2f(dy, dx), pdx = cosf(ang2 + 1.57f), pdy = sinf(ang2 + 1.57f);
    if (mode == 6) {
      for (int i = 0; i < n; i++)
        x[i] = ex[0] + dx * (float)i + pdx * 0.25f * fL[i + off], y[i] = ey[0] + dy * (float)i + pdy * 0.25f * fL[i + off];
    } else {
      float sep = (pos_y * 0.5f + 0.5f) * (pos_y * 0.5f + 0.5f);
      for (int i = 0; i < n; i++) {
        x[i] = ex[0] + dx * (float)i + pdx * (0.25f * fL[i + off] + sep);
        y[i] = ey[0] + dy * (float)i + pdy * (0.25f * fL[i + off] + sep);
        x[i + n] = ex[0] + dx * (float)i + pdx * (0.25f * fR[i + off] - sep);
        y[i + n] = ey[0] + dy * (float)i + pdy * (0.25f * fR[i + off] - sep);
      }
      brk = n, n *= 2;
    }
    break;
  }
  }
  alpha = clamp01(alpha * vol_scale);
  if (alpha < 0.004f) return;
  Col c = col_clamped(cr, cg, cb, alpha);
  for (int i = 0; i < n; i++) ci[i] = c;
  bool dots = pf(PF_USEDOTS) != 0, thick = pf(PF_THICK) != 0 || dots, add = pf(PF_ADDITIVE) != 0;
  int  parts = brk < 0 ? 1 : 2;
  for (int p = 0; p < parts; p++) {
    int from = p ? brk : 0, count = brk < 0 ? n : p ? n - brk : brk;
    int m    = smooth_wave(x + from, y + from, ci, count, xo, yo, co);
    if (dots) {
      static const int ox[4] = {0, 1, 1, 0}, oy[4] = {0, 0, 1, 1};
      for (int k = 0; k < 4; k++)
        for (int i = 0; i < m; i++) dot(px_of(xo[i]) + (float)ox[k], py_of(-yo[i]) + (float)oy[k], 1, c, add);
    } else
      draw_strip(xo, yo, co, m, false, thick, add, true);
  }
}

static void draw_borders_and_centre(void) {
  if (pf(PF_DARKEN_CENTER) != 0) {
    float hw = 0.05f * g_ay, hh = 0.05f;
    Vtx   c = {px_of(0), py_of(0), 0, 0, {0, 0, 0, 24}};
    Vtx   e[5] = {{px_of(-hw), py_of(0), 0, 0, {0, 0, 0, 0}}, {px_of(0), py_of(-hh), 0, 0, {0, 0, 0, 0}},
                  {px_of(hw), py_of(0), 0, 0, {0, 0, 0, 0}},  {px_of(0), py_of(hh), 0, 0, {0, 0, 0, 0}}};
    e[4] = e[0];
    for (int i = 0; i < 4; i++) triangle(&c, &e[i], &e[i + 1], false, NULL);
  }
  float ob = pf(PF_OB_SIZE), ib = pf(PF_IB_SIZE);
  for (int it = 0; it < 2; it++) {
    float a = pf(it ? PF_IB_A : PF_OB_A);
    if (a <= 0.001f) continue;
    Col   c = col_clamped(pf(it ? PF_IB_R : PF_OB_R), pf(it ? PF_IB_G : PF_OB_G), pf(it ? PF_IB_B : PF_OB_B), a);
    float in = it ? 1 - ob - ib : 1 - ob, out = it ? 1 - ob : 1;
    rect(px_of(-out), py_of(-out), px_of(out), py_of(-in), c); /* top */
    rect(px_of(-out), py_of(in), px_of(out), py_of(out), c);   /* bottom */
    rect(px_of(-out), py_of(-in), px_of(-in), py_of(in), c);   /* left */
    rect(px_of(in), py_of(-in), px_of(out), py_of(in), c);     /* right */
  }
}

/* Short lines showing which way the picture is flowing. */
static void draw_motion_vectors(void) {
  float a = pf(PF_MV_A);
  if (a < 0.001f) return;
  int   nx = (int)pf(PF_MV_X), ny = (int)pf(PF_MV_Y);
  float fdx = pf(PF_MV_X) - (float)nx, fdy = pf(PF_MV_Y) - (float)ny;
  if (nx > 64) nx = 64, fdx = 0;
  if (ny > 48) ny = 48, fdy = 0;
  if (nx <= 0 || ny <= 0) return;
  float dx2 = pf(PF_MV_DX), dy2 = pf(PF_MV_DY), len = pf(PF_MV_L), min_len = 1.0f / (float)W;
  Col   c = col_clamped(pf(PF_MV_R), pf(PF_MV_G), pf(PF_MV_B), a);
  for (int j = 0; j < ny; j++) {
    float fy = ((float)j + 0.25f) / ((float)ny + clamp01(fdy) + 0.25f - 1.0f) - dy2;
    if (!(fy > 0.0001f && fy < 0.9999f)) continue;
    for (int i = 0; i < nx; i++) {
      float fx = ((float)i + 0.25f) / ((float)nx + clamp01(fdx) + 0.25f - 1.0f) + dx2;
      if (!(fx > 0.0001f && fx < 0.9999f)) continue;
      float sy = 1 - fy, gx = fx * GX, gy = sy * GY;
      int   x0 = (int)gx, y0 = (int)gy;
      float tx = gx - (float)x0, ty = gy - (float)y0;
      float u = (g_gu[y0][x0] * (1 - tx) + g_gu[y0][x0 + 1] * tx) * (1 - ty) + (g_gu[y0 + 1][x0] * (1 - tx) + g_gu[y0 + 1][x0 + 1] * tx) * ty;
      float v = (g_gv[y0][x0] * (1 - tx) + g_gv[y0][x0 + 1] * tx) * (1 - ty) + (g_gv[y0 + 1][x0] * (1 - tx) + g_gv[y0 + 1][x0 + 1] * tx) * ty;
      float ddx = (u - fx) * len, ddy = (v - sy) * len, l = sqrtf(ddx * ddx + ddy * ddy);
      if (l < min_len) {
        if (l > 1e-8f) ddx *= min_len / l, ddy *= min_len / l;
        else ddx = ddy = min_len;
      }
      line(fx * (float)W, sy * (float)H, (fx + ddx) * (float)W + 1, (sy + ddy) * (float)H + 1, c, c, false);
    }
  }
}

/* ------------------------------------------------------ the frame's steps */

static void run_frame_equations(void) {
  load_common(&P.pf_com);
  for (int i = 0; i < PF_N; i++) *P.v[i] = P.base[i];
  for (int i = 0; i < NQ; i++) *P.pf_com.q[i] = P.q_init[i];
  eel_run(P.pf);
  double g = *P.v[PF_GAMMA], z = *P.v[PF_ECHO_ZOOM];
  *P.v[PF_GAMMA]     = !(g > 0) ? 0 : g > 8 ? 8 : g;
  *P.v[PF_ECHO_ZOOM] = !(z > 0.001) ? 0.001 : z > 1000 ? 1000 : z;
}

/* Works out, for each grid point, where in the previous picture it reads from. */
static void compute_grid(void) {
  float wt = (float)(g_time - P.start) * P.warp_speed, ws = 1.0f / (P.warp_scale != 0 ? P.warp_scale : 1);
  float f[4] = {11.68f + 4.0f * cosf(wt * 1.413f + 10), 8.77f + 3.0f * cosf(wt * 1.113f + 7),
                10.54f + 3.0f * cosf(wt * 1.233f + 3), 11.49f + 4.0f * cosf(wt * 0.933f + 5)};
  load_common(&P.pv_com);
  for (int i = 0; i < NQ; i++) *P.pv_com.q[i] = *P.pf_com.q[i];
  float m[10];
  for (int i = 0; i < 10; i++) m[i] = pf(i);
  for (int j = 0; j <= GY; j++)
    for (int i = 0; i <= GX; i++) {
      float vx = (float)i / GX * 2 - 1, vy = 1 - (float)j / GY * 2; /* y up, as MilkDrop has it */
      float rad = sqrtf(vx * vx * g_ax * g_ax + vy * vy * g_ay * g_ay);
      if (P.pv) {
        *P.pv_x = vx * 0.5f * g_ax + 0.5f, *P.pv_y = vy * -0.5f * g_ay + 0.5f;
        *P.pv_rad = rad, *P.pv_ang = (j == GY / 2 && i == GX / 2) ? 0 : atan2f(vy * g_ay, vx * g_ax);
        for (int k = 0; k < 10; k++) *P.pv_m[k] = *P.v[k];
        eel_run(P.pv);
        for (int k = 0; k < 10; k++) m[k] = isfinite(*P.pv_m[k]) ? (float)*P.pv_m[k] : 0;
      }
      float zoom = m[PF_ZOOM], zexp = m[PF_ZOOMEXP], rot = m[PF_ROT], warp = m[PF_WARP];
      float cx = m[PF_CX], cy = m[PF_CY], sx = m[PF_SX] != 0 ? m[PF_SX] : 1, sy = m[PF_SY] != 0 ? m[PF_SY] : 1;
      float zoom2 = powf(zoom, powf(zexp, rad * 2 - 1));
      float inv   = zoom2 != 0 && isfinite(zoom2) ? 1.0f / zoom2 : 1;
      float u = vx * g_ax * 0.5f * inv + 0.5f, v = -vy * g_ay * 0.5f * inv + 0.5f;
      u = (u - cx) / sx + cx, v = (v - cy) / sy + cy;
      if (warp != 0) {
        u += warp * 0.0035f * sinf(wt * 0.333f + ws * (vx * f[0] - vy * f[3]));
        v += warp * 0.0035f * cosf(wt * 0.375f - ws * (vx * f[2] + vy * f[1]));
        u += warp * 0.0035f * cosf(wt * 0.753f - ws * (vx * f[1] - vy * f[2]));
        v += warp * 0.0035f * sinf(wt * 0.825f + ws * (vx * f[0] + vy * f[3]));
      }
      float u2 = u - cx, v2 = v - cy, cr = cosf(rot), sr = sinf(rot);
      u = u2 * cr - v2 * sr + cx - m[PF_DX], v = u2 * sr + v2 * cr + cy - m[PF_DY];
      u = (u - 0.5f) * g_iax + 0.5f, v = (v - 0.5f) * g_iay + 0.5f;
      g_gu[j][i] = u > -30 && u < 30 ? u : 0.5f, g_gv[j][i] = v > -30 && v < 30 ? v : 0.5f;
    }
}

/* Three ever smaller, ever blurrier copies of the previous picture. */
static void make_blurs(const uint32_t *src) {
  static const int wt[7] = {9, 28, 57, 68, 57, 28, 9}; /* adds up to 256 */
  const uint32_t  *from = src;
  int              fw = W, fh = H;
  for (int level = 0; level < 3; level++) {
    int       bw = g_bw[level], bh = g_bh[level];
    uint32_t *out = g_blur[level], *tmp = g_scratch;
    for (int y = 0; y < bh; y++)
      for (int x = 0; x < bw; x++) {
        const uint32_t *p = from + (y * 2) * fw + x * 2;
        uint32_t        a = p[0], b = p[1], c = p[fw], d = p[fw + 1];
        uint32_t rb = ((a & 0xFF00FF) + (b & 0xFF00FF) + (c & 0xFF00FF) + (d & 0xFF00FF)) >> 2 & 0xFF00FF;
        uint32_t g  = ((a & 0xFF00) + (b & 0xFF00) + (c & 0xFF00) + (d & 0xFF00)) >> 2 & 0xFF00;
        tmp[y * bw + x] = rb | g;
      }
    for (int pass = 0; pass < 2; pass++) {
      const uint32_t *in  = pass ? out : tmp;
      uint32_t       *dst = pass ? tmp : out;
      for (int y = 0; y < bh; y++)
        for (int x = 0; x < bw; x++) {
          uint32_t r = 0, g = 0, b = 0;
          for (int k = -3; k <= 3; k++) {
            int xx = pass ? x : x + k, yy = pass ? y + k : y;
            xx = xx < 0 ? 0 : xx >= bw ? bw - 1 : xx, yy = yy < 0 ? 0 : yy >= bh ? bh - 1 : yy;
            uint32_t p = in[yy * bw + xx];
            r += (p >> 16 & 255) * (uint32_t)wt[k + 3], g += (p >> 8 & 255) * (uint32_t)wt[k + 3], b += (p & 255) * (uint32_t)wt[k + 3];
          }
          dst[y * bw + x] = 0xFF000000u | (r >> 8) << 16 | (g >> 8) << 8 | (b >> 8);
        }
    }
    memcpy(out, tmp, (size_t)bw * (size_t)bh * 4);
    from = out, fw = bw, fh = bh;
  }
  (void)fh;
}

typedef struct {
  const uint32_t *src;
  uint32_t       *dst;
  int             decay; /* 0..256 */
  bool            wrap;
  ShaderEnv      *env;
  const Shader   *sh;
  int             lut[256], echo_alpha, echo_orient;
  float           echo_zoom;
  const int      *echo_x; /* for each column, the column its echo comes from */
} Pass;

/* Pulls the previous picture through the grid, fading it. */
static void warp_rows(void *ctx, int worker, int y0, int y1) {
  (void)worker;
  const Pass *p  = ctx;
  const int   cw = W / GX, ch = H / GY, mx = W - 1, my = H - 1;
  for (int y = y0; y < y1; y++) {
    int   j  = y / ch;
    float wy = (float)(y % ch) / (float)ch;
    uint32_t *out = p->dst + y * W;
    for (int i = 0; i < GX; i++) {
      float lu = g_gu[j][i] + (g_gu[j + 1][i] - g_gu[j][i]) * wy, lv = g_gv[j][i] + (g_gv[j + 1][i] - g_gv[j][i]) * wy;
      float ru = g_gu[j][i + 1] + (g_gu[j + 1][i + 1] - g_gu[j][i + 1]) * wy;
      float rv = g_gv[j][i + 1] + (g_gv[j + 1][i + 1] - g_gv[j][i + 1]) * wy;
      int sx = (int)(lu * (float)W * 65536.0f), sy = (int)(lv * (float)H * 65536.0f);
      int dx = (int)((ru - lu) * (float)W * 65536.0f) / cw, dy = (int)((rv - lv) * (float)H * 65536.0f) / cw;
      for (int k = 0; k < cw; k++, sx += dx, sy += dy) {
        int      ix = sx >> 16, iy = sy >> 16, ix1 = ix + 1, iy1 = iy + 1;
        uint32_t fx = (uint32_t)(sx >> 8) & 255, fy = (uint32_t)(sy >> 8) & 255;
        if (p->wrap)
          ix &= mx, ix1 &= mx, iy &= my, iy1 &= my;
        else {
          ix = ix < 0 ? 0 : ix > mx ? mx : ix, ix1 = ix1 < 0 ? 0 : ix1 > mx ? mx : ix1;
          iy = iy < 0 ? 0 : iy > my ? my : iy, iy1 = iy1 < 0 ? 0 : iy1 > my ? my : iy1;
        }
        uint32_t a = p->src[iy * W + ix], b = p->src[iy * W + ix1], c = p->src[iy1 * W + ix], d = p->src[iy1 * W + ix1];
        /* red and blue together in one number, green in another */
        uint32_t trb = ((a & 0xFF00FF) * (256 - fx) + (b & 0xFF00FF) * fx + 0x800080) >> 8 & 0xFF00FF;
        uint32_t tg  = ((a >> 8 & 0xFF) * (256 - fx) + (b >> 8 & 0xFF) * fx + 0x80) >> 8;
        uint32_t brb = ((c & 0xFF00FF) * (256 - fx) + (d & 0xFF00FF) * fx + 0x800080) >> 8 & 0xFF00FF;
        uint32_t bg  = ((c >> 8 & 0xFF) * (256 - fx) + (d >> 8 & 0xFF) * fx + 0x80) >> 8;
        uint32_t rb  = (trb * (256 - fy) + brb * fy + 0x800080) >> 8 & 0xFF00FF;
        uint32_t g   = (tg * (256 - fy) + bg * fy + 0x80) >> 8;
        if (p->decay < 256) rb = (rb * (uint32_t)p->decay) >> 8 & 0xFF00FF, g = (g * (uint32_t)p->decay) >> 8;
        out[i * cw + k] = 0xFF000000u | rb | g << 8;
      }
    }
  }
}

/* The same step for presets with a warp shader, and the final step for
   presets with a composite shader (p->src is then the finished picture). */
static void shader_rows(void *ctx, int worker, int y0, int y1) {
  const Pass *p    = ctx;
  bool        warp = p->sh == P.warp_sh;
  const int   cw = W / GX, ch = H / GY;
  bool        need_rad = shader_uses(p->sh, "rad"), need_ang = shader_uses(p->sh, "ang");
  float       u[SH_BATCH], v[SH_BATCH], uo[SH_BATCH], vo[SH_BATCH], rad[SH_BATCH], ang[SH_BATCH];
  for (int y = y0; y < y1; y++) {
    int   j  = y / ch;
    float wy = (float)(y % ch) / (float)ch, sv = ((float)y + 0.5f) / (float)H;
    for (int x0 = 0; x0 < W; x0 += SH_BATCH) {
      int n = W - x0 < SH_BATCH ? W - x0 : SH_BATCH;
      for (int k = 0; k < n; k++) {
        int x = x0 + k;
        uo[k] = ((float)x + 0.5f) / (float)W, vo[k] = sv;
        if (warp) {
          int   i  = x / cw;
          float wx = (float)(x % cw) / (float)cw;
          float lu = g_gu[j][i] + (g_gu[j + 1][i] - g_gu[j][i]) * wy, ru = g_gu[j][i + 1] + (g_gu[j + 1][i + 1] - g_gu[j][i + 1]) * wy;
          float lv = g_gv[j][i] + (g_gv[j + 1][i] - g_gv[j][i]) * wy, rv = g_gv[j][i + 1] + (g_gv[j + 1][i + 1] - g_gv[j][i + 1]) * wy;
          u[k] = lu + (ru - lu) * wx + 0.5f / (float)W, v[k] = lv + (rv - lv) * wx + 0.5f / (float)H;
        } else
          u[k] = uo[k], v[k] = vo[k];
        if (need_rad || need_ang) {
          float vx = (uo[k] * 2 - 1) * g_ax, vy = (1 - sv * 2) * g_ay;
          rad[k] = sqrtf(vx * vx + vy * vy);
          if (need_ang) ang[k] = atan2f(vy, vx);
        }
      }
      shader_run(p->sh, p->env, worker, n, u, v, uo, vo, rad, ang, p->dst + y * W + x0);
    }
  }
}

/* The final step without a shader: the echo, gamma and colour switches. */
static void show_rows(void *ctx, int worker, int y0, int y1) {
  (void)worker;
  const Pass *p = ctx;
  for (int y = y0; y < y1; y++) {
    const uint32_t *in = p->src + y * W, *echo = NULL;
    uint32_t       *out = p->dst + y * W;
    if (p->echo_alpha > 0) {
      float v = 0.5f + (((float)y + 0.5f) / (float)H - 0.5f) / p->echo_zoom;
      if (p->echo_orient >= 2) v = 1 - v;
      echo = p->src + ((int)floorf(v * (float)H) & (H - 1)) * W;
    }
    for (int x = 0; x < W; x++) {
      uint32_t c = in[x];
      if (echo) {
        uint32_t e = echo[p->echo_x[x]], a = (uint32_t)p->echo_alpha;
        uint32_t rb = ((c & 0xFF00FF) * (256 - a) + (e & 0xFF00FF) * a) >> 8 & 0xFF00FF;
        uint32_t g  = ((c & 0xFF00) * (256 - a) + (e & 0xFF00) * a) >> 8 & 0xFF00;
        c = rb | g;
      }
      out[x] = 0xFF000000u | (uint32_t)p->lut[c >> 16 & 255] << 16 | (uint32_t)p->lut[c >> 8 & 255] << 8 | (uint32_t)p->lut[c & 255];
    }
  }
}

static void rot_matrix(float *m, float ax, float ay, float az, const float *shift) {
  float cx = cosf(ax), sx = sinf(ax), cy = cosf(ay), sy = sinf(ay), cz = cosf(az), sz = sinf(az);
  m[0] = cy * cz, m[1] = cy * sz, m[2] = -sy;
  m[3] = sx * sy * cz - cx * sz, m[4] = sx * sy * sz + cx * cz, m[5] = sx * cy;
  m[6] = cx * sy * cz + sx * sz, m[7] = cx * sy * sz - sx * cz, m[8] = cx * cy;
  m[9] = shift[0], m[10] = shift[1], m[11] = shift[2];
}

static void fill_env(ShaderEnv *e, const uint32_t *main) {
  float t = (float)(g_time - P.start);
  e->time = t, e->fps = (float)g_fps, e->frame = (float)g_frame;
  double span = P.next_at - P.start;
  e->progress = span > 0 ? (float)((g_time - P.start) / span) : 0;
  e->bass = s_imm_rel[0], e->mid = s_imm_rel[1], e->treb = s_imm_rel[2];
  e->vol = (e->bass + e->mid + e->treb) / 3;
  e->bass_att = s_avg_rel[0], e->mid_att = s_avg_rel[1], e->treb_att = s_avg_rel[2];
  e->vol_att = (e->bass_att + e->mid_att + e->treb_att) / 3;
  for (int i = 0; i < NQ; i++) e->q[i] = isfinite(*P.pf_com.q[i]) ? (float)*P.pf_com.q[i] : 0;
  e->aspect[0] = g_ax, e->aspect[1] = g_ay, e->aspect[2] = g_iax, e->aspect[3] = g_iay;
  e->texsize[0] = (float)W, e->texsize[1] = (float)H, e->texsize[2] = 1.0f / (float)W, e->texsize[3] = 1.0f / (float)H;
  static const float fast[4] = {0.3f, 1.3f, 5.0f, 20.0f}, slow[4] = {0.005f, 0.008f, 0.013f, 0.022f};
  for (int i = 0; i < 4; i++) {
    e->rand_frame[i] = frand(), e->rand_preset[i] = P.rand_preset[i];
    e->roam_cos[i] = 0.5f + 0.5f * cosf(t * fast[i]), e->roam_sin[i] = 0.5f + 0.5f * sinf(t * fast[i]);
    e->slow_roam_cos[i] = 0.5f + 0.5f * cosf(t * slow[i]), e->slow_roam_sin[i] = 0.5f + 0.5f * sinf(t * slow[i]);
  }
  float shade[3] = {0.6f + 0.3f * sinf(t * 0.429f + 3), 0.6f + 0.3f * sinf(t * 0.321f + 1), 0.6f + 0.3f * sinf(t * 0.387f + 6)};
  float max = shade[0] > shade[1] ? (shade[0] > shade[2] ? shade[0] : shade[2]) : (shade[1] > shade[2] ? shade[1] : shade[2]);
  for (int k = 0; k < 3; k++) e->hue_shader[k] = 0.5f + 0.5f * shade[k] / max;
  static const float speed[6] = {0, 0.05f, 0.4f, 1.7f, 6.0f, 0};
  for (int i = 0; i < 24; i++) {
    int   grp = i / 4;
    float a[3];
    for (int k = 0; k < 3; k++) a[k] = grp == 5 ? frand() * 6.2832f : P.rot_base[i][k] + t * speed[grp] * P.rot_rate[i][k];
    rot_matrix(e->rot[i], a[0], a[1], a[2], P.rot_shift[i]);
  }
  static float peak;
  float        loudest = 0;
  for (int i = 0; i < 512; i++) loudest = s_spec[i] > loudest ? s_spec[i] : loudest;
  peak = peak * 0.997f > loudest ? peak * 0.997f : loudest;
  for (int i = 0; i < 512; i++) e->fft[i] = peak > 0 ? s_spec[i] / peak : 0;
  e->main = main, e->w = W, e->h = H;
  for (int i = 0; i < 3; i++) e->blur[i] = g_blur[i], e->bw[i] = g_bw[i], e->bh[i] = g_bh[i];
}

/* ---------------------------------------------------- the list of presets */

typedef struct {
  char       *name, *path;
  const char *text; /* built in */
  bool        slow; /* found too heavy for this machine: not picked again */
} Entry;

static bool   g_keep; /* the user asked to stay on this preset */
static Entry *g_list;
static int    g_count, g_cap, g_at = -1;
static bool   g_scanned;

/* A few presets of GuZic's own, so there is something to show before any
   preset files have been put on the console. */
static const char *const BUILTIN[][2] = {
    {"GuZic - Aurora",
     "fDecay=0.97\nfGammaAdj=1.6\nnWaveMode=7\nbAdditiveWaves=1\nfWaveAlpha=1.2\nfWaveScale=1.2\nzoom=1.02\nwarp=0.6\n"
     "wave_r=0.9\nwave_g=0.4\nwave_b=0.7\nwave_x=0.5\nwave_y=0.5\n"
     "per_frame_1=wave_r = 0.6 + 0.4*sin(time*1.13);\nper_frame_2=wave_g = 0.5 + 0.4*sin(time*0.91+2);\n"
     "per_frame_3=wave_b = 0.6 + 0.4*sin(time*1.37+4);\nper_frame_4=rot = 0.02*sin(time*0.31);\n"
     "per_frame_5=zoom = 1.01 + 0.02*bass_att;\nper_frame_6=wave_mystery = 0.3*sin(time*0.2);\n"
     "per_pixel_1=zoom = zoom + 0.04*sin(rad*6 - time*1.5);\nper_pixel_2=rot = rot + 0.03*(rad-0.4)*sin(time*0.4);\n"},
    {"GuZic - Lanterns",
     "fDecay=0.95\nfGammaAdj=1.8\nfVideoEchoAlpha=0.5\nfVideoEchoZoom=1.2\nnVideoEchoOrientation=1\nfWaveAlpha=0\n"
     "zoom=0.985\nwarp=0.2\nwave_x=0.5\nwave_y=0.5\n"
     "shapecode_0_enabled=1\nshapecode_0_sides=24\nshapecode_0_additive=1\nshapecode_0_num_inst=12\n"
     "shapecode_0_rad=0.05\nshapecode_0_a=0.9\nshapecode_0_a2=0\nshapecode_0_border_a=0\n"
     "shape_0_per_frame1=t = time*0.4 + instance*0.5236;\n"
     "shape_0_per_frame2=x = 0.5 + (0.22+0.06*bass_att)*cos(t);\n"
     "shape_0_per_frame3=y = 0.5 + (0.22+0.06*bass_att)*sin(t);\n"
     "shape_0_per_frame4=rad = 0.02 + 0.03*treb_att;\n"
     "shape_0_per_frame5=r = 0.5+0.5*sin(instance*0.9+time); g = 0.5+0.5*sin(instance*0.9+time+2); b = 0.5+0.5*sin(instance*0.9+time+4);\n"
     "shape_0_per_frame6=r2 = r*0.3; g2 = g*0.3; b2 = b*0.3;\n"
     "per_frame_1=rot = 0.01;\n"},
    {"GuZic - Ribbon",
     "fDecay=0.96\nfGammaAdj=2\nfWaveAlpha=0\nzoom=1.03\nwarp=0.4\nwave_x=0.5\nwave_y=0.5\n"
     "wavecode_0_enabled=1\nwavecode_0_samples=256\nwavecode_0_bAdditive=1\nwavecode_0_bDrawThick=1\n"
     "wavecode_0_scaling=1\nwavecode_0_smoothing=0.6\n"
     "wave_0_per_point1=a1 = sample*6.2832*2 + time;\n"
     "wave_0_per_point2=rr = 0.2 + 0.1*sin(sample*6.2832*3 + time*0.7) + value1*0.5;\n"
     "wave_0_per_point3=x = 0.5 + rr*cos(a1); y = 0.5 + rr*sin(a1);\n"
     "wave_0_per_point4=r = 0.5+0.5*sin(sample*6.28+time); g = 0.5+0.5*sin(sample*6.28+time+2.1);\n"
     "wave_0_per_point5=b = 0.5+0.5*sin(sample*6.28+time+4.2); a = 1;\n"
     "per_frame_1=rot = 0.03*sin(time*0.2); dx = 0.002*sin(time*0.5);\n"},
};

static void add_entry(const char *name, const char *path, const char *text) {
  if (g_count == g_cap) g_cap = g_cap ? g_cap * 2 : 64, g_list = realloc(g_list, (size_t)g_cap * sizeof(Entry));
  g_list[g_count].name = strdup(name);
  g_list[g_count].path = path ? strdup(path) : NULL;
  g_list[g_count].text = text;
  g_list[g_count].slow = false;
  g_count++;
}

static void scan_dir(const char *dir, int depth) {
  DIR *d = opendir(dir);
  if (!d) return;
  for (struct dirent *e; (e = readdir(d));) {
    if (e->d_name[0] == '.') continue;
    char path[900];
    snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
    size_t len = strlen(e->d_name);
    if (len > 5 && !strcasecmp(e->d_name + len - 5, ".milk")) {
      char name[200];
      snprintf(name, sizeof name, "%.*s", (int)(len - 5 < 199 ? len - 5 : 199), e->d_name);
      add_entry(name, path, NULL);
    } else if (depth < 2 && !strchr(e->d_name, '.'))
      scan_dir(path, depth + 1);
  }
  closedir(d);
}

static void scan(void) {
  g_scanned = true;
  char dir[600];
  data_path(dir, sizeof dir, "presets");
  make_dir(dir);
  scan_dir(dir, 0);
  snprintf(dir, sizeof dir, "%s/presets", g_cfg.assets_dir);
  scan_dir(dir, 0);
  /* presets found too slow on an earlier run */
  char slow_path[600];
  data_path(slow_path, sizeof slow_path, "milk-slow.txt");
  char *slow = read_file(slow_path, NULL);
  for (char *line = slow; line && *line;) {
    char *eol = line + strcspn(line, "\n"), *next = *eol ? eol + 1 : NULL;
    *eol      = 0;
    for (int i = 0; i < g_count; i++)
      if (!strcmp(g_list[i].name, line)) g_list[i].slow = true;
    line = next;
  }
  free(slow);
  int files = g_count;
  for (size_t i = 0; i < sizeof BUILTIN / sizeof BUILTIN[0]; i++) add_entry(BUILTIN[i][0], NULL, BUILTIN[i][1]);
  log_msg("milk: %d preset files, %d presets in all", files, g_count);
}

static bool load_entry(int i) {
  char *text = g_list[i].path ? read_file(g_list[i].path, NULL) : strdup(g_list[i].text);
  if (!text) return false;
  char why[400] = "", dir[900] = "";
  if (g_list[i].path) {
    snprintf(dir, sizeof dir, "%s", g_list[i].path);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0;
  }
  bool ok = preset_load(g_list[i].name, g_list[i].path ? dir : NULL, text, why, sizeof why);
  free(text);
  g_kv = (free(g_kv), NULL), g_nkv = 0;
  if (!ok) log_msg("milk: skipping \"%s\": %s", g_list[i].name, why);
  return ok;
}

void milk_next_preset(void) {
  if (!g_scanned) scan();
  for (int tries = 0; tries < 40 && g_count; tries++) {
    int i = g_count > 1 ? (int)(rnd() % (uint32_t)g_count) : 0;
    if ((i == g_at && g_count > 1) || (g_list[i].slow && tries < 30)) continue;
    if (load_entry(i)) {
      g_at = i;
      return;
    }
  }
  g_at = -1;
}

/* For tests: load the preset with this exact name, or the file at this path. */
bool milk_load_named(const char *name) {
  if (!g_scanned) scan();
  for (int i = 0; i < g_count; i++)
    if (!strcmp(g_list[i].name, name) && load_entry(i)) return g_at = i, true;
  char *text = read_file(name, NULL);
  if (!text) return false;
  char        why[400] = "", dir[900];
  const char *base     = strrchr(name, '/');
  snprintf(dir, sizeof dir, "%.*s", base ? (int)(base - name) : 1, base ? name : ".");
  bool        ok       = preset_load(base ? base + 1 : name, dir, text, why, sizeof why);
  free(text);
  g_kv = (free(g_kv), NULL), g_nkv = 0;
  if (!ok) log_msg("milk: \"%s\": %s", name, why);
  P.next_at = 1e18;
  return ok;
}

/* Keeping the preset: it stays until this is turned off or another is asked for. */
bool milk_keep(int set) { /* 0 or 1 to set, -1 to switch over; gives the new state */
  if (set >= 0) g_keep = set != 0;
  else g_keep = !g_keep;
  if (!g_keep && P.loaded) P.next_at = g_time + 24 + 10 * frand(); /* a fresh spell before the next change */
  return g_keep;
}
bool milk_kept(void) {
  return g_keep;
}

const char *milk_preset_name(void) {
  return P.loaded ? P.name : "";
}

int milk_preset_count(void) {
  if (!g_scanned) scan();
  return g_count;
}

/* ---------------------------------------------------------------- a frame */

static double g_fixed_dt; /* for tests: pretend each frame took this long */

void milk_set_frame_time(double seconds) {
  g_fixed_dt = seconds;
}

const uint32_t *milk_render(float aspect, int *w, int *h) {
  static Uint64 last;
  Uint64        now = SDL_GetPerformanceCounter();
  double        dt  = last ? (double)(now - last) / (double)SDL_GetPerformanceFrequency() : 1.0 / 60;
  last              = now;
  if (dt > 0.1) dt = 0.1;
  if (dt < 0.004) dt = 0.004;
  if (g_fixed_dt > 0) dt = g_fixed_dt;
  g_time += dt;
  g_fps = g_fps * 0.9 + 0.1 / dt;
  shader_init();
  sound_update();

  bool beat = s_imm_rel[0] > 1.6f && g_time - P.start > 16;
  if (!P.loaded || (!g_keep && (g_time > P.next_at || beat))) milk_next_preset();
  if (!P.loaded) return NULL;
  g_ay = aspect > 0.05f && aspect < 1 ? aspect : 0.5625f, g_iay = 1 / g_ay;

  run_frame_equations();
  compute_grid();
  uint32_t *src = g_tex[g_cur], *dst = g_tex[g_cur ^ 1];
  bool      blur = false;
  for (int k = 1; k <= 3; k++) {
    char name[8];
    snprintf(name, sizeof name, "blur%d", k);
    blur = blur || (P.warp_sh && shader_uses(P.warp_sh, name)) || (P.comp_sh && shader_uses(P.comp_sh, name));
  }
  if (g_gl) {
    static ShaderEnv genv;
    fill_env(&genv, NULL);
    mgl_onto_previous();
    draw_motion_vectors();
    float gdecay = pf(PF_DECAY);
    mgl_warp(&g_gu[0][0], &g_gv[0][0], GX, GY, &genv, blur, gdecay > 1 ? 1 : gdecay < 0 ? 0 : gdecay, pf(PF_WRAP) != 0);
    float gscale = P.wave_scale / 128.0f, gmix2 = P.wave_smoothing, gmix1 = gscale * (1 - gmix2);
    s_wave[0][0] = s_wave[1][0] = s_raw[0] * gscale;
    for (int i = 1; i < NSAMP; i++) s_wave[0][i] = s_wave[1][i] = s_raw[i] * gmix1 + s_wave[0][i - 1] * gmix2;
    draw_shapes(src);
    draw_custom_waves();
    draw_wave();
    draw_borders_and_centre();
    float ea = pf(PF_ECHO_ALPHA);
    float plain[8] = {pf(PF_GAMMA), ea > 0.001f ? clamp01(ea) : 0, pf(PF_ECHO_ZOOM), (float)((int)pf(PF_ECHO_ORIENT) & 3),
                      pf(PF_BRIGHTEN) != 0, pf(PF_DARKEN) != 0, pf(PF_SOLARIZE) != 0, pf(PF_INVERT) != 0};
    g_gl_tex = mgl_show(&genv, plain);
    g_frame += 1;
    *w = W, *h = H;
    return g_out;
  }
  if (blur) make_blurs(src);
  D = src;
  draw_motion_vectors();

  static ShaderEnv env;
  Pass             pass = {0};
  pass.src = src, pass.dst = dst;
  if (P.warp_sh) {
    fill_env(&env, src);
    pass.env = &env, pass.sh = P.warp_sh;
    par_rows(shader_rows, &pass, H);
  } else {
    float decay = pf(PF_DECAY);
    pass.decay  = decay >= 1 ? 256 : decay <= 0 ? 0 : (int)(decay * 256);
    pass.wrap   = pf(PF_WRAP) != 0;
    par_rows(warp_rows, &pass, H);
  }

  D = dst;
  float scale = P.wave_scale / 128.0f, mix2 = P.wave_smoothing, mix1 = scale * (1 - mix2);
  s_wave[0][0] = s_wave[1][0] = s_raw[0] * scale;
  for (int i = 1; i < NSAMP; i++) s_wave[0][i] = s_wave[1][i] = s_raw[i] * mix1 + s_wave[0][i - 1] * mix2;
  draw_shapes(src);
  draw_custom_waves();
  draw_wave();
  draw_borders_and_centre();

  pass.src = dst, pass.dst = g_out;
  if (P.comp_sh) {
    fill_env(&env, dst);
    pass.env = &env, pass.sh = P.comp_sh;
    par_rows(shader_rows, &pass, H);
  } else {
    float gamma = pf(PF_GAMMA), ea = pf(PF_ECHO_ALPHA);
    bool  brighten = pf(PF_BRIGHTEN) != 0, darken = pf(PF_DARKEN) != 0;
    bool  solarize = pf(PF_SOLARIZE) != 0, invert = pf(PF_INVERT) != 0;
    for (int i = 0; i < 256; i++) {
      float v = (float)i / 255.0f * gamma;
      v       = v > 1 ? 1 : v;
      if (brighten) v = 1 - (1 - v) * (1 - v);
      if (darken) v = v * v;
      if (solarize) v = 2 * v * (1 - v);
      if (invert) v = 1 - v;
      pass.lut[i] = (int)(clamp01(v) * 255.0f + 0.5f);
    }
    pass.echo_alpha  = ea > 0.001f ? (int)(clamp01(ea) * 256) : 0;
    pass.echo_zoom   = pf(PF_ECHO_ZOOM);
    pass.echo_orient = (int)pf(PF_ECHO_ORIENT) & 3;
    static int echo_x[2048];
    for (int x = 0; x < W && pass.echo_alpha > 0; x++) {
      float u = 0.5f + (((float)x + 0.5f) / (float)W - 0.5f) / pass.echo_zoom;
      if (pass.echo_orient % 2) u = 1 - u;
      echo_x[x] = (int)floorf(u * (float)W) & (W - 1);
    }
    pass.echo_x = echo_x;
    par_rows(show_rows, &pass, H);
  }
  g_cur ^= 1;
  g_frame += 1;
  *w = W, *h = H;

  /* A preset that cannot keep up is noted and not picked again. */
  static double spent;
  static int    counted, counted_for = -2;
  if (counted_for != g_at) spent = 0, counted = 0, counted_for = g_at;
  spent += (double)(SDL_GetPerformanceCounter() - now) / (double)SDL_GetPerformanceFrequency();
  if (++counted == 120 && g_at >= 0 && g_fixed_dt == 0) {
    double ms = spent / counted * 1000;
    log_msg("milk: \"%s\" takes %.1f ms a frame", P.name, ms);
    if (ms > 36 && g_list[g_at].path) {
      g_list[g_at].slow = true;
      char path[600];
      data_path(path, sizeof path, "milk-slow.txt");
      FILE *f = fopen(path, "a");
      if (f) fprintf(f, "%s\n", g_list[g_at].name), fclose(f);
      P.next_at = g_time; /* move on */
    }
  }
  return g_out;
}

/* Developer aid: times some presets and writes the results to the log. */
void milk_benchmark(int presets, int frames) {
  if (!g_scanned) scan();
  double saved = g_fixed_dt;
  g_fixed_dt   = 1.0 / 60;
  int    done = 0, w, h;
  double all  = 0;
  for (int i = 0; i < g_count && done < presets; i += g_count / presets > 0 ? g_count / presets : 1) {
    if (!load_entry(i)) continue;
    g_at      = i;
    P.next_at = 1e18;
    Uint64 t0 = SDL_GetPerformanceCounter();
    for (int f = 0; f < frames; f++) milk_render(0.5625f, &w, &h);
    double ms = (double)(SDL_GetPerformanceCounter() - t0) * 1000.0 / (double)SDL_GetPerformanceFrequency() / frames;
    log_msg("milk bench: %6.1f ms a frame  %s", ms, P.name);
    all += ms, done++;
  }
  log_msg("milk bench: %d presets, %.1f ms a frame on average, %d helper threads", done, done ? all / done : 0, g_pool.n);
  g_fixed_dt = saved;
  P.next_at  = g_time;
}

/* Developer aid: tries every preset in a folder and the folders inside it,
   the way the app would. Each is loaded, run for a few seconds of made-up
   sound, and the picture it ends on is measured, so presets that do not
   load, that show nothing, or that are too slow can be told from the rest.
   One line a preset goes to `out`:
     verdict <tab> brightness <tab> spread <tab> movement <tab> ms a frame <tab> path
   Returns how many loaded. */
#ifndef DT_APP
#include "glx.h"

static int small_picture(unsigned char *px, int room) {
  glBindTexture(GL_TEXTURE_2D, g_gl_tex);
  glGenerateMipmap(GL_TEXTURE_2D);
#ifndef DT_GLES
  int w = 0, h = 0, level = 0;
  for (; level < 12; level++) { /* the first reduction that is small enough */
    glGetTexLevelParameteriv(GL_TEXTURE_2D, level, GL_TEXTURE_WIDTH, &w);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, level, GL_TEXTURE_HEIGHT, &h);
    if (w <= 64 && h <= 64) break;
  }
  if (w <= 0 || h <= 0 || w * h * 4 > room) return 0;
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glGetTexImage(GL_TEXTURE_2D, level, GL_RGBA, GL_UNSIGNED_BYTE, px);
#else
  /* OpenGL ES cannot hand a texture back, only what a framebuffer holds.
     This reads differently enough that its verdicts are not to be compared
     with the ones above: use it to compare one OpenGL ES build with another. */
  int w = GL_W, h = GL_H, level = 0;
  for (; level < 12 && (w > 64 || h > 64); level++) w = w > 1 ? w / 2 : 1, h = h > 1 ? h / 2 : 1;
  if (w * h * 4 > room) return 0;
  GLuint fbo = 0;
  GLint  was = 0;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &was);
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_gl_tex, level);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
  glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)was);
  glDeleteFramebuffers(1, &fbo);
#endif
  return w * h;
}

static bool check_one(const char *path, FILE *out) {
  fprintf(out, "BEGIN\t%s\n", path);
  fflush(out);
  if (!milk_load_named(path)) {
    fprintf(out, "noload\t0\t0\t0\t0\t%s\n", path);
    return false;
  }
  P.next_at = 1e18;
  int    w, h;
  Uint64 t0 = SDL_GetPerformanceCounter();
  for (int f = 0; f < 45; f++) milk_render(0.5625f, &w, &h);
  glFinish();
  double ms = (double)(SDL_GetPerformanceCounter() - t0) * 1000.0 / (double)SDL_GetPerformanceFrequency() / 45;
  static unsigned char a[64 * 64 * 4], b[64 * 64 * 4];
  int n = small_picture(a, sizeof a);
  for (int f = 0; f < 8; f++) milk_render(0.5625f, &w, &h);
  small_picture(b, sizeof b);
  double sum = 0, sq = 0, moved = 0;
  for (int i = 0; i < n; i++) {
    double l = 0.3 * b[i * 4] + 0.59 * b[i * 4 + 1] + 0.11 * b[i * 4 + 2];
    sum += l, sq += l * l;
    for (int k = 0; k < 3; k++) moved += abs(b[i * 4 + k] - a[i * 4 + k]) / 3.0;
  }
  double mean = n ? sum / n : 0, sd = n ? sqrt(fabs(sq / n - mean * mean)) : 0;
  moved = n ? moved / n : 0;
  const char *verdict = mean < 3 ? "dark" : mean > 249 ? "white" : sd < 1.5 ? "flat" : "ok";
  fprintf(out, "%s\t%.1f\t%.1f\t%.2f\t%.2f\t%s\n", verdict, mean, sd, moved, ms, path);
  return true;
}

static void check_dir(const char *dir, FILE *out, int *ok, int *bad) {
  DIR *d = opendir(dir);
  for (struct dirent *e; d && (e = readdir(d));) {
    if (e->d_name[0] == '.') continue;
    char path[1400];
    snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
    size_t len = strlen(e->d_name);
    if (len > 5 && !strcasecmp(e->d_name + len - 5, ".milk")) {
      if (check_one(path, out)) ++*ok;
      else ++*bad;
    } else if (!strchr(e->d_name, '.')) {
      check_dir(path, out, ok, bad);
    }
  }
  if (d) closedir(d);
}

int milk_check_dir(const char *dir) {
  int   ok = 0, bad = 0;
  FILE *out = getenv("GUZIC_MILKCHECK_OUT") ? fopen(getenv("GUZIC_MILKCHECK_OUT"), "w") : NULL;
  g_test_sound = true, g_keep = true, g_fixed_dt = 1.0 / 20;
  GL_W = 320, GL_H = 180;
  check_dir(dir, out ? out : stdout, &ok, &bad);
  if (out) fclose(out);
  log_msg("milk check: %d load, %d do not", ok, bad);
  return ok;
}
#else
int milk_check_dir(const char *dir) {
  (void)dir;
  return 0;
}
#endif
