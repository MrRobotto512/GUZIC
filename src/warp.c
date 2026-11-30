/*
 * "Warp": a feedback visualizer in the spirit of MilkDrop.
 *
 * Each frame the previous picture is drawn back into itself through a warp
 * (zoom, rotation, ripples and drift, worked out on a coarse grid and
 * interpolated between its points) and slightly faded, and then the music is
 * drawn on top as a waveform or a ring of spectrum dots. What makes one
 * "preset" differ from another is only the set of numbers below. The engine
 * moves on to a new preset every so often, gliding from one set of numbers to
 * the next, and kicks the zoom on strong bass beats.
 *
 * The presets here are GuZic's own; none is taken from MilkDrop.
 */
#include "app.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define GW 33 /* warp grid points across */
#define GH 19 /* and down */

enum { WAVE_LINE, WAVE_CIRCLE, WAVE_TWIN, WAVE_RING, WAVE_BURST };
enum { COL_THEME, COL_RAINBOW, COL_FIRE, COL_ICE };
enum { SYM_NONE, SYM_MIRROR, SYM_QUAD };

typedef struct {
  const char *name;
  float       zoom;      /* <1 pulls the picture toward the viewer, >1 pushes it away */
  float       zoom_bass; /* extra zoom with bass */
  float       zoom_beat; /* kick on a beat */
  float       zoom_r;    /* zoom that grows with distance from the centre */
  float       rot;       /* constant turn, radians per frame */
  float       rot_wob;   /* turn that swings back and forth */
  float       warp;      /* ripple strength */
  float       warp_scale;
  float       dx, dy;    /* drift */
  float       decay;     /* how much of the old picture is kept, 0..1 */
  float       wave_size;
  int         wave, colour, symmetry;
} Preset;

static const Preset g_presets[] = {
    {"tunnel",  0.965f, -0.030f, -0.030f,  0.000f,  0.000f, 0.012f, 0.25f, 1.0f, 0, 0, 0.955f, 0.30f, WAVE_CIRCLE, COL_RAINBOW, SYM_NONE},
    {"liquid",  1.004f,  0.006f, -0.012f,  0.000f,  0.002f, 0.006f, 1.40f, 2.2f, 0, 0, 0.965f, 0.55f, WAVE_LINE,   COL_THEME,   SYM_NONE},
    {"kaleido", 0.980f, -0.015f, -0.020f,  0.010f,  0.009f, 0.010f, 0.50f, 1.6f, 0, 0, 0.950f, 0.42f, WAVE_TWIN,   COL_RAINBOW, SYM_QUAD},
    {"bloom",   1.022f,  0.020f,  0.030f, -0.012f, -0.003f, 0.004f, 0.35f, 1.2f, 0, 0, 0.940f, 0.26f, WAVE_RING,   COL_FIRE,    SYM_NONE},
    {"vortex",  0.990f, -0.010f, -0.015f,  0.025f,  0.022f, 0.000f, 0.20f, 1.0f, 0, 0, 0.960f, 0.50f, WAVE_BURST,  COL_ICE,     SYM_NONE},
    {"drift",   1.000f,  0.000f, -0.010f,  0.000f,  0.000f, 0.003f, 0.80f, 3.0f, 0.006f, 0.0015f, 0.968f, 0.60f, WAVE_TWIN, COL_THEME, SYM_MIRROR},
    {"nova",    0.955f, -0.040f, -0.045f,  0.030f,  0.004f, 0.018f, 0.60f, 1.4f, 0, 0, 0.945f, 0.34f, WAVE_RING,   COL_RAINBOW, SYM_MIRROR},
    {"embers",  1.010f,  0.010f,  0.012f,  0.000f,  0.000f, 0.004f, 1.10f, 2.6f, 0, -0.006f, 0.955f, 0.50f, WAVE_LINE, COL_FIRE, SYM_NONE},
};
#define PRESETS ((int)(sizeof g_presets / sizeof g_presets[0]))

static uint32_t *g_buf[2];
static int       g_w, g_h, g_cur;
static int       g_from, g_to;      /* presets being blended */
static float     g_blend = 1;       /* 0 = all `from`, 1 = all `to` */
static float     g_time, g_since;   /* seconds; since the last preset change */
static float     g_bass_avg, g_pulse, g_beat_gap;

const char *warp_preset_name(void) {
  return g_presets[g_blend < 0.5f ? g_from : g_to].name;
}

void warp_next_preset(void) {
  g_from  = g_blend < 0.5f ? g_from : g_to;
  g_to    = (g_from + 1 + rand() % (PRESETS - 1)) % PRESETS;
  g_blend = 0;
  g_since = 0;
}

static float lerp(float a, float b, float t) {
  return a + (b - a) * t;
}

static uint32_t hsv(float h, float s, float v) {
  h -= floorf(h);
  float f = h * 6.0f;
  int   i = (int)f;
  f -= (float)i;
  float p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
  float r, g, b;
  switch (i % 6) {
  case 0:  r = v, g = t, b = p; break;
  case 1:  r = q, g = v, b = p; break;
  case 2:  r = p, g = v, b = t; break;
  case 3:  r = p, g = q, b = v; break;
  case 4:  r = t, g = p, b = v; break;
  default: r = v, g = p, b = q; break;
  }
  return (uint32_t)(r * 255) << 16 | (uint32_t)(g * 255) << 8 | (uint32_t)(b * 255);
}

/* Adds a colour to a pixel without overflowing: light piles up toward white. */
static void plot(uint32_t *buf, int x, int y, uint32_t c) {
  if (x < 0 || y < 0 || x >= g_w || y >= g_h) return;
  uint32_t p = buf[y * g_w + x];
  uint32_t r = (p >> 16 & 255) + (c >> 16 & 255), g = (p >> 8 & 255) + (c >> 8 & 255), b = (p & 255) + (c & 255);
  buf[y * g_w + x] = 0xFF000000u | (r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 | (b > 255 ? 255 : b);
}

static void line(uint32_t *buf, float x0, float y0, float x1, float y1, uint32_t c) {
  float dx = x1 - x0, dy = y1 - y0;
  int   steps = (int)(fabsf(dx) > fabsf(dy) ? fabsf(dx) : fabsf(dy)) + 1;
  if (steps > 2000) return;
  for (int i = 0; i <= steps; i++) {
    int x = (int)(x0 + dx * (float)i / (float)steps), y = (int)(y0 + dy * (float)i / (float)steps);
    plot(buf, x, y, c);
    plot(buf, x + 1, y, c);
    plot(buf, x, y + 1, c);
  }
}

static uint32_t colour(int mode, float at, float bright, const unsigned char a[3], const unsigned char b[3]) {
  float r, g, bl;
  switch (mode) {
  case COL_RAINBOW: {
    uint32_t c = hsv(g_time * 0.05f + at * 0.5f, 0.85f, 1.0f);
    r = (float)(c >> 16 & 255), g = (float)(c >> 8 & 255), bl = (float)(c & 255);
    break;
  }
  case COL_FIRE:
    r = 255, g = 90 + 150 * at, bl = 20 + 60 * at * at;
    break;
  case COL_ICE:
    r = 60 + 120 * at, g = 170 + 70 * at, bl = 255;
    break;
  default: {
    float t = 0.5f + 0.5f * sinf(g_time * 0.6f + at * 3.0f);
    r = lerp(a[0], b[0], t), g = lerp(a[1], b[1], t), bl = lerp(a[2], b[2], t);
    break;
  }
  }
  if (bright > 1) bright = 1;
  return (uint32_t)(r * bright) << 16 | (uint32_t)(g * bright) << 8 | (uint32_t)(bl * bright);
}

static void draw_wave(uint32_t *buf, const Preset *p, float strength, const unsigned char a[3],
                      const unsigned char b[3]) {
  int          n;
  const float *wave = viz_wave(&n);
  const float *band = viz_bands();
  float        cx = (float)g_w / 2, cy = (float)g_h / 2, size = p->wave_size * (float)g_h;
  float        bright = 0.55f * strength + 0.25f * g_pulse * strength;
  const int    pts = 180;

  switch (p->wave) {
  case WAVE_CIRCLE:
  case WAVE_BURST: {
    float px = 0, py = 0;
    for (int i = 0; i <= pts; i++) {
      float f = (float)i / pts, ang = f * 6.2832f + g_time * 0.3f;
      float v = wave[(i % pts) * (n - 1) / pts];
      float r = p->wave == WAVE_CIRCLE ? size * (0.55f + v * 0.9f) : size * (0.15f + fabsf(v) * 1.6f);
      float x = cx + cosf(ang) * r, y = cy + sinf(ang) * r;
      if (i) {
        if (p->wave == WAVE_CIRCLE)
          line(buf, px, py, x, y, colour(p->colour, f, bright, a, b));
        else
          line(buf, cx, cy, x, y, colour(p->colour, f, bright * 0.35f, a, b));
      }
      px = x, py = y;
    }
    break;
  }
  case WAVE_RING: /* spectrum as dots around a ring */
    for (int k = 0; k < VIZ_BANDS * 2; k++) {
      int   bi = k < VIZ_BANDS ? k : VIZ_BANDS * 2 - 1 - k;
      float ang = (float)k / (VIZ_BANDS * 2) * 6.2832f + g_time * 0.15f;
      float r = size * (0.5f + band[bi] * 1.3f);
      uint32_t c = colour(p->colour, (float)bi / VIZ_BANDS, bright + band[bi] * 0.5f, a, b);
      int x = (int)(cx + cosf(ang) * r), y = (int)(cy + sinf(ang) * r);
      for (int oy = -1; oy <= 1; oy++)
        for (int ox = -1; ox <= 1; ox++) plot(buf, x + ox, y + oy, c);
    }
    break;
  default: { /* WAVE_LINE and WAVE_TWIN */
    int   lines = p->wave == WAVE_TWIN ? 2 : 1;
    for (int l = 0; l < lines; l++) {
      float base = lines == 2 ? cy + (l ? 0.22f : -0.22f) * (float)g_h : cy;
      float px = 0, py = base;
      for (int i = 0; i <= pts; i++) {
        float f = (float)i / pts, v = wave[i * (n - 1) / pts] * (l ? -1.0f : 1.0f);
        float x = f * (float)(g_w - 1), y = base + v * size;
        if (i) line(buf, px, py, x, y, colour(p->colour, f, bright, a, b));
        px = x, py = y;
      }
    }
    break;
  }
  }
}

/* Draws one frame of w x h ARGB pixels and returns it. `a` and `b` are the
   theme's two accent colours (r, g, b). */
const uint32_t *warp_render(int w, int h, const unsigned char a[3], const unsigned char b[3]) {
  if (w != g_w || h != g_h || !g_buf[0]) {
    free(g_buf[0]);
    free(g_buf[1]);
    g_w      = w;
    g_h      = h;
    g_buf[0] = calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    g_buf[1] = calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    if (!g_buf[0] || !g_buf[1]) return NULL;
  }

  /* time, bass and beats */
  const float  dt = 1.0f / 60.0f;
  const float *band = viz_bands();
  float        bass = 0;
  for (int k = 0; k < 6; k++) bass += band[k];
  bass /= 6.0f;
  g_time += dt;
  g_since += dt;
  g_beat_gap += dt;
  g_bass_avg = lerp(g_bass_avg, bass, 0.03f);
  if (bass > g_bass_avg * 1.3f + 0.04f && bass > 0.22f && g_beat_gap > 0.22f) {
    g_pulse    = 1;
    g_beat_gap = 0;
    if (g_since > 14.0f && g_blend >= 1) warp_next_preset(); /* change on a beat when it's time */
  }
  g_pulse *= 0.90f;
  if (g_since > 26.0f && g_blend >= 1) warp_next_preset();
  if (g_blend < 1) g_blend += dt / 2.5f;
  if (g_blend > 1) g_blend = 1;

  /* the numbers in force: a blend of two presets */
  const Preset *pa = &g_presets[g_from], *pb = &g_presets[g_to];
  float         t = g_blend * g_blend * (3 - 2 * g_blend);
  Preset        p = *(t < 0.5f ? pa : pb);
  p.zoom      = lerp(pa->zoom, pb->zoom, t);
  p.zoom_bass = lerp(pa->zoom_bass, pb->zoom_bass, t);
  p.zoom_beat = lerp(pa->zoom_beat, pb->zoom_beat, t);
  p.zoom_r    = lerp(pa->zoom_r, pb->zoom_r, t);
  p.rot       = lerp(pa->rot, pb->rot, t);
  p.rot_wob   = lerp(pa->rot_wob, pb->rot_wob, t);
  p.warp      = lerp(pa->warp, pb->warp, t);
  p.warp_scale = lerp(pa->warp_scale, pb->warp_scale, t);
  p.dx        = lerp(pa->dx, pb->dx, t);
  p.dy        = lerp(pa->dy, pb->dy, t);
  p.decay     = lerp(pa->decay, pb->decay, t);

  /* where each grid point's colour comes from in the old picture (16.16 fixed point) */
  static int gx[GH][GW], gy[GH][GW];
  float      aspect = (float)w / (float)h;
  float      zoom = p.zoom + p.zoom_bass * bass + p.zoom_beat * g_pulse;
  float      ang = p.rot + p.rot_wob * sinf(g_time * 0.37f);
  float      ca = cosf(ang), sa = sinf(ang);
  for (int j = 0; j < GH; j++)
    for (int i = 0; i < GW; i++) {
      float u = ((float)i / (GW - 1) * 2 - 1) * aspect, v = (float)j / (GH - 1) * 2 - 1;
      float r = sqrtf(u * u + v * v);
      float z = zoom + p.zoom_r * r;
      float su = (u * ca - v * sa) * z, sv = (u * sa + v * ca) * z;
      su += p.warp * 0.035f * sinf(g_time * 0.9f + v * p.warp_scale * 3.1f + u * 1.3f);
      sv += p.warp * 0.035f * cosf(g_time * 0.7f + u * p.warp_scale * 2.7f - v * 1.1f);
      su += p.dx, sv += p.dy;
      gx[j][i] = (int)((su / aspect * 0.5f + 0.5f) * (float)(w - 1) * 65536.0f);
      gy[j][i] = (int)((sv * 0.5f + 0.5f) * (float)(h - 1) * 65536.0f);
    }

  /* pull the old picture through the warp, smoothly, fading it a little */
  uint32_t *src = g_buf[g_cur], *dst = g_buf[g_cur ^ 1];
  int       keep = (int)(p.decay * 256.0f);
  for (int y = 0; y < h; y++) {
    float fy = (float)y * (GH - 1) / (float)h;
    int   j = (int)fy;
    int   wy = (int)((fy - (float)j) * 256.0f);
    for (int i = 0; i < GW - 1; i++) {
      int x0 = i * w / (GW - 1), x1 = (i + 1) * w / (GW - 1);
      /* this cell's left and right edges at this row */
      int lx = gx[j][i] + (int)(((int64_t)(gx[j + 1][i] - gx[j][i]) * wy) >> 8);
      int ly = gy[j][i] + (int)(((int64_t)(gy[j + 1][i] - gy[j][i]) * wy) >> 8);
      int rx = gx[j][i + 1] + (int)(((int64_t)(gx[j + 1][i + 1] - gx[j][i + 1]) * wy) >> 8);
      int ry = gy[j][i + 1] + (int)(((int64_t)(gy[j + 1][i + 1] - gy[j][i + 1]) * wy) >> 8);
      int span = x1 - x0;
      int sxs = (rx - lx) / span, sys = (ry - ly) / span;
      for (int x = x0; x < x1; x++, lx += sxs, ly += sys) {
        int ix = lx >> 16, iy = ly >> 16;
        if (ix < 0 || iy < 0 || ix >= w - 1 || iy >= h - 1) {
          dst[y * w + x] = 0xFF000000u;
          continue;
        }
        unsigned fx = (unsigned)(lx >> 8) & 255, fyy = (unsigned)(ly >> 8) & 255;
        const uint32_t *s0 = src + iy * w + ix, *s1 = s0 + w;
        uint32_t        out = 0xFF000000u;
        for (int sh = 0; sh <= 16; sh += 8) {
          unsigned c00 = s0[0] >> sh & 255, c10 = s0[1] >> sh & 255;
          unsigned c01 = s1[0] >> sh & 255, c11 = s1[1] >> sh & 255;
          unsigned top = c00 * (256 - fx) + c10 * fx, bot = c01 * (256 - fx) + c11 * fx;
          unsigned c = (top * (256 - fyy) + bot * fyy) >> 16;
          out |= ((c * (unsigned)keep) >> 8) << sh;
        }
        dst[y * w + x] = out;
      }
    }
  }

  /* the music on top; while two presets blend, both waves show, cross-faded */
  if (g_blend < 1 && pa->wave != pb->wave) {
    Preset qa = p, qb = p;
    qa.wave = pa->wave, qa.colour = pa->colour, qa.wave_size = pa->wave_size;
    qb.wave = pb->wave, qb.colour = pb->colour, qb.wave_size = pb->wave_size;
    draw_wave(dst, &qa, 1 - t, a, b);
    draw_wave(dst, &qb, t, a, b);
  } else {
    p.wave_size = lerp(pa->wave_size, pb->wave_size, t);
    draw_wave(dst, &p, 1, a, b);
  }

  /* mirrors */
  int sym = t < 0.5f ? pa->symmetry : pb->symmetry;
  if (sym != SYM_NONE)
    for (int y = 0; y < h; y++)
      for (int x = 0; x < w / 2; x++) dst[y * w + (w - 1 - x)] = dst[y * w + x];
  if (sym == SYM_QUAD)
    for (int y = 0; y < h / 2; y++) memcpy(dst + (h - 1 - y) * w, dst + y * w, (size_t)w * sizeof(uint32_t));

  g_cur ^= 1;
  return dst;
}
