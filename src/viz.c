/*
 * Spectrum analysis for the visualizers: a 1024-point FFT of the audio being
 * heard, folded into logarithmically spaced bands with falling peak caps.
 */
#include "app.h"

#include <math.h>
#include <string.h>

#define FFT_N 1024
#define WAVE_N 512

static float g_band[VIZ_BANDS], g_peak[VIZ_BANDS], g_wave[WAVE_N];
static float g_window[FFT_N];
static bool  g_ready;

static void fft(float *re, float *im) {
  for (int i = 1, j = 0; i < FFT_N; i++) { /* bit reversal */
    int bit = FFT_N >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) {
      float t = re[i];
      re[i] = re[j], re[j] = t;
      t = im[i];
      im[i] = im[j], im[j] = t;
    }
  }
  for (int len = 2; len <= FFT_N; len <<= 1) {
    float ang = -2.0f * (float)M_PI / (float)len;
    float wr = cosf(ang), wi = sinf(ang);
    for (int i = 0; i < FFT_N; i += len) {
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

void viz_update(void) {
  static float re[FFT_N], im[FFT_N];
  if (!g_ready) {
    for (int i = 0; i < FFT_N; i++)
      g_window[i] = 0.5f - 0.5f * cosf(2.0f * (float)M_PI * (float)i / (FFT_N - 1));
    g_ready = true;
  }

  float level[VIZ_BANDS] = {0};
  if (player_tap(re, FFT_N) == FFT_N) {
    memcpy(g_wave, re + FFT_N - WAVE_N, sizeof g_wave);
    for (int i = 0; i < FFT_N; i++) re[i] *= g_window[i], im[i] = 0;
    fft(re, im);
    /* Bands from about 45 Hz to 16 kHz at a 48 kHz output rate. */
    const float lo = 1.0f, hi = (float)(FFT_N / 2) * 0.68f;
    for (int b = 0; b < VIZ_BANDS; b++) {
      int from = (int)(lo * powf(hi / lo, (float)b / VIZ_BANDS));
      int to   = (int)(lo * powf(hi / lo, (float)(b + 1) / VIZ_BANDS));
      if (to <= from) to = from + 1;
      float peak = 0;
      for (int k = from; k < to && k < FFT_N / 2; k++) {
        float m = sqrtf(re[k] * re[k] + im[k] * im[k]);
        if (m > peak) peak = m;
      }
      /* to decibels, then map roughly -60..0 dB onto 0..1 */
      float db = 20.0f * log10f(peak / (FFT_N / 4.0f) + 1e-6f);
      float v  = (db + 60.0f) / 60.0f;
      level[b] = v < 0 ? 0 : v > 1 ? 1 : v;
    }
  } else {
    memset(g_wave, 0, sizeof g_wave);
  }

  for (int b = 0; b < VIZ_BANDS; b++) {
    g_band[b] = level[b] > g_band[b] ? level[b] : g_band[b] * 0.82f; /* fast up, slow down */
    if (g_band[b] > g_peak[b])
      g_peak[b] = g_band[b];
    else
      g_peak[b] = g_peak[b] > 0.012f ? g_peak[b] - 0.012f : 0;
  }
}

const float *viz_bands(void) { return g_band; }
const float *viz_peaks(void) { return g_peak; }

const float *viz_wave(int *count) {
  *count = WAVE_N;
  return g_wave;
}
