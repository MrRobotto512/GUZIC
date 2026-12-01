/*
 * Plays a queue of local MP3/FLAC files.
 *
 * Decoding happens inside the SDL audio callback: files are local, so reads
 * are fast, and it keeps all decoder state on one thread. The main thread
 * changes state only between SDL_LockAudioDevice/SDL_UnlockAudioDevice.
 */
#include "app.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#include "dr_flac.h"
#include "dr_mp3.h"

#define CHUNK_FRAMES 4096
#define TAP_SIZE 4096
#define MAX_CH 8

typedef struct {
  float b0, b1, b2, a1, a2;
} Biquad;

static struct {
  SDL_AudioDeviceID dev;
  SDL_AudioSpec     spec;

  char **paths, **titles, **artists, **albums;
  int    count, index;
  bool   active, paused, eof;

  drmp3            mp3;
  drflac          *flac;
  bool             is_mp3, open;
  SDL_AudioStream *stream;
  int              channels, rate;
  uint64_t         frames_total, frames_done;
  int16_t          buf[CHUNK_FRAMES * 8];

  float tap[TAP_SIZE]; /* what is being heard, mono, for the visualizer */
  int   tap_pos;

  /* The equalizer: one peaking filter a band, run one after another on what
     goes to the device, and a gain that leaves room for what they add. */
  bool   eq_on;
  Biquad eq[EQ_BANDS];
  float  eq_z[EQ_BANDS][MAX_CH][2];
  float  eq_pre;
  float  vol, vol_now; /* asked for, and where the glide towards it has got to */
} P = {.vol = 1, .vol_now = 1, .eq_pre = 1};

static void close_track(void) {
  if (!P.open) return;
  if (P.is_mp3)
    drmp3_uninit(&P.mp3);
  else
    drflac_close(P.flac);
  P.flac = NULL;
  if (P.stream) SDL_FreeAudioStream(P.stream);
  P.stream = NULL;
  P.open   = false;
}

static bool open_track(int index) {
  close_track();
  const char *path = P.paths[index];
  P.is_mp3 = !strcmp(file_ext(path), "mp3");

  if (P.is_mp3) {
    if (!drmp3_init_file(&P.mp3, path, NULL)) return false;
    P.channels     = (int)P.mp3.channels;
    P.rate         = (int)P.mp3.sampleRate;
    P.frames_total = drmp3_get_pcm_frame_count(&P.mp3);
  } else {
    P.flac = drflac_open_file(path, NULL);
    if (!P.flac) return false;
    P.channels     = P.flac->channels;
    P.rate         = (int)P.flac->sampleRate;
    P.frames_total = P.flac->totalPCMFrameCount;
  }
  P.open = true;

  if (P.channels < 1 || P.channels > 8 || P.rate < 1) {
    close_track();
    return false;
  }
  P.stream = SDL_NewAudioStream(AUDIO_S16SYS, (Uint8)P.channels, P.rate, P.spec.format,
                                P.spec.channels, P.spec.freq);
  if (!P.stream) {
    close_track();
    return false;
  }
  P.index       = index;
  P.frames_done = 0;
  P.eof         = false;
  return true;
}

/* Opens `index`, skipping forward past files that fail to open. */
static void start_from(int index) {
  for (; index >= 0 && index < P.count; index++) {
    if (open_track(index)) {
      P.active = true;
      return;
    }
    log_msg("player: cannot play %s", P.paths[index]);
  }
  close_track();
  P.active = false;
}

static void audio_cb(void *user, Uint8 *out, int len) {
  (void)user;
  int filled = 0;
  while (filled < len) {
    if (!P.active || P.paused || !P.open) break;

    int got = SDL_AudioStreamGet(P.stream, out + filled, len - filled);
    if (got > 0) {
      filled += got;
      continue;
    }
    if (P.eof) {
      start_from(P.index + 1);
      continue;
    }

    uint64_t frames = P.is_mp3 ? drmp3_read_pcm_frames_s16(&P.mp3, CHUNK_FRAMES, P.buf)
                               : drflac_read_pcm_frames_s16(P.flac, CHUNK_FRAMES, P.buf);
    if (frames == 0) {
      P.eof = true;
      SDL_AudioStreamFlush(P.stream);
      continue;
    }
    P.frames_done += frames;
    SDL_AudioStreamPut(P.stream, P.buf, (int)(frames * (uint64_t)P.channels * sizeof(int16_t)));
  }
  if (filled < len) memset(out + filled, P.spec.silence, (size_t)(len - filled));

  /* The device was opened as 16-bit, so the output can be worked on directly:
     equalizer, then the visualizer's copy, then the volume (so a quiet room
     still gets a lively picture). */
  int16_t *pcm    = (int16_t *)out;
  int      ch     = P.spec.channels;
  int      frames = len / (int)sizeof(int16_t) / ch;
  bool     eq     = P.eq_on && ch <= MAX_CH;
  for (int i = 0; i < frames; i++) {
    float sum = 0;
    P.vol_now += (P.vol - P.vol_now) * 0.002f;
    for (int c = 0; c < ch; c++) {
      float x = (float)pcm[i * ch + c] / 32768.0f;
      if (eq) {
        x *= P.eq_pre;
        for (int b = 0; b < EQ_BANDS; b++) {
          const Biquad *q = &P.eq[b];
          float        *z = P.eq_z[b][c];
          float         y = q->b0 * x + z[0];
          z[0] = q->b1 * x - q->a1 * y + z[1];
          z[1] = q->b2 * x - q->a2 * y;
          if (fabsf(z[0]) < 1e-18f) z[0] = 0; /* very small numbers are very slow */
          if (fabsf(z[1]) < 1e-18f) z[1] = 0;
          x = y;
        }
        /* what still goes over the top is bent rather than cut off */
        float mag = fabsf(x);
        if (mag > 0.8f) x = copysignf(0.8f + 0.2f * tanhf((mag - 0.8f) / 0.2f), x);
      }
      sum += x;
      x *= P.vol_now * 32767.0f;
      pcm[i * ch + c] = (int16_t)(x > 32767.0f ? 32767.0f : x < -32768.0f ? -32768.0f : x);
    }
    P.tap[P.tap_pos] = sum / (float)ch;
    P.tap_pos        = (P.tap_pos + 1) % TAP_SIZE;
  }
}

void player_set_volume(int percent) {
  float v = (float)(percent < 0 ? 0 : percent > 100 ? 100 : percent) / 100.0f;
  if (P.dev) SDL_LockAudioDevice(P.dev);
  P.vol = v * v; /* nearer to how loudness is heard than a straight line */
  if (P.dev) SDL_UnlockAudioDevice(P.dev);
}

void player_set_eq(const int *db) {
  static const float hz[EQ_BANDS] = {31.25f, 62.5f, 125, 250, 500, 1000, 2000, 4000, 8000, 16000};
  Biquad             eq[EQ_BANDS];
  bool               on   = false;
  double             rate = P.spec.freq > 0 ? P.spec.freq : 48000;
  for (int b = 0; b < EQ_BANDS; b++) {
    double gain = db ? (db[b] < -12 ? -12 : db[b] > 12 ? 12 : db[b]) : 0;
    eq[b] = (Biquad){1, 0, 0, 0, 0};
    if (gain == 0 || hz[b] >= rate * 0.45) continue;
    on = true;
    double A = pow(10.0, gain / 40.0), w = 2.0 * M_PI * hz[b] / rate;
    double alpha = sin(w) / (2.0 * 1.41), a0 = 1.0 + alpha / A; /* an octave wide */
    eq[b].b0 = (float)((1.0 + alpha * A) / a0);
    eq[b].b1 = (float)(-2.0 * cos(w) / a0);
    eq[b].b2 = (float)((1.0 - alpha * A) / a0);
    eq[b].a1 = eq[b].b1;
    eq[b].a2 = (float)((1.0 - alpha / A) / a0);
  }
  /* How much louder the loudest pitch comes out; most of that is taken off
     everything so boosted music stays clear of the top. */
  double peak = 0;
  for (int k = 0; on && k < 96; k++) {
    double f = 20.0 * pow(1000.0, k / 95.0), w = 2.0 * M_PI * f / rate, total = 0;
    if (f >= rate * 0.5) break;
    for (int b = 0; b < EQ_BANDS; b++) {
      double c1 = cos(w), s1 = sin(w), c2 = cos(2 * w), s2 = sin(2 * w);
      double nr = eq[b].b0 + eq[b].b1 * c1 + eq[b].b2 * c2, ni = -(eq[b].b1 * s1 + eq[b].b2 * s2);
      double dr = 1.0 + eq[b].a1 * c1 + eq[b].a2 * c2, di = -(eq[b].a1 * s1 + eq[b].a2 * s2);
      total += 10.0 * log10((nr * nr + ni * ni) / (dr * dr + di * di));
    }
    if (total > peak) peak = total;
  }
  log_msg("player: equalizer %s, loudest pitch %+.1f dB", on ? "on" : "off", peak);
  if (P.dev) SDL_LockAudioDevice(P.dev);
  memcpy(P.eq, eq, sizeof eq);
  if (on && !P.eq_on) memset(P.eq_z, 0, sizeof P.eq_z);
  P.eq_on  = on;
  P.eq_pre = (float)pow(10.0, -0.7 * peak / 20.0);
  if (P.dev) SDL_UnlockAudioDevice(P.dev);
}

int player_tap(float *out, int n) {
  if (!P.dev || n > TAP_SIZE) return 0;
  SDL_LockAudioDevice(P.dev);
  int start = (P.tap_pos - n + TAP_SIZE) % TAP_SIZE;
  for (int i = 0; i < n; i++) out[i] = P.tap[(start + i) % TAP_SIZE];
  bool playing = P.active && !P.paused;
  SDL_UnlockAudioDevice(P.dev);
  return playing ? n : 0;
}

bool player_init(void) {
  SDL_AudioSpec want = {0};
  want.freq     = 48000;
  want.format   = AUDIO_S16SYS;
  want.channels = 2;
  want.samples  = 2048;
  want.callback = audio_cb;
  P.dev = SDL_OpenAudioDevice(NULL, 0, &want, &P.spec, 0);
  if (!P.dev) {
    log_msg("player: no audio device: %s", SDL_GetError());
    return false;
  }
  SDL_PauseAudioDevice(P.dev, 0);
  return true;
}

static void free_queue(void) {
  for (int i = 0; i < P.count; i++) {
    free(P.paths[i]);
    free(P.titles[i]);
    free(P.artists[i]);
    free(P.albums[i]);
  }
  free(P.paths);
  free(P.titles);
  free(P.artists);
  free(P.albums);
  P.paths = P.titles = P.artists = P.albums = NULL;
  P.count = 0;
}

void player_shutdown(void) {
  if (!P.dev) return;
  SDL_CloseAudioDevice(P.dev);
  P.dev = 0;
  close_track();
  free_queue();
}

void player_set_queue(const QueueItem *items, int count, int start) {
  if (!P.dev || count <= 0) return;
  SDL_LockAudioDevice(P.dev);
  close_track();
  free_queue();
  P.paths   = calloc((size_t)count, sizeof(char *));
  P.titles  = calloc((size_t)count, sizeof(char *));
  P.artists = calloc((size_t)count, sizeof(char *));
  P.albums  = calloc((size_t)count, sizeof(char *));
  for (int i = 0; i < count; i++) {
    P.paths[i]   = strdup(items[i].path);
    P.titles[i]  = strdup(items[i].title);
    P.artists[i] = strdup(items[i].artist);
    P.albums[i]  = strdup(items[i].album);
  }
  P.count  = count;
  P.paused = false;
  start_from(start);
  SDL_UnlockAudioDevice(P.dev);
}

void player_toggle_pause(void) {
  if (!P.dev) return;
  SDL_LockAudioDevice(P.dev);
  if (P.active) P.paused = !P.paused;
  SDL_UnlockAudioDevice(P.dev);
}

void player_next(void) {
  if (!P.dev) return;
  SDL_LockAudioDevice(P.dev);
  if (P.active && P.index + 1 < P.count) start_from(P.index + 1);
  SDL_UnlockAudioDevice(P.dev);
}

static void seek_to(uint64_t frame) {
  if (P.is_mp3)
    drmp3_seek_to_pcm_frame(&P.mp3, frame);
  else
    drflac_seek_to_pcm_frame(P.flac, frame);
  SDL_AudioStreamClear(P.stream);
  P.frames_done = frame;
  P.eof         = false;
}

void player_prev(void) {
  if (!P.dev) return;
  SDL_LockAudioDevice(P.dev);
  if (P.active && P.open) {
    /* Like most players: restart the track unless it has only just begun. */
    if (P.frames_done > (uint64_t)P.rate * 3 || P.index == 0)
      seek_to(0);
    else
      start_from(P.index - 1);
  }
  SDL_UnlockAudioDevice(P.dev);
}

void player_seek_rel(double seconds) {
  if (!P.dev) return;
  SDL_LockAudioDevice(P.dev);
  if (P.active && P.open) {
    double target = (double)P.frames_done + seconds * P.rate;
    if (target < 0) target = 0;
    if (P.frames_total && target > (double)P.frames_total) target = (double)P.frames_total;
    seek_to((uint64_t)target);
  }
  SDL_UnlockAudioDevice(P.dev);
}

void player_info(PlayerInfo *info) {
  memset(info, 0, sizeof *info);
  if (!P.dev) return;
  SDL_LockAudioDevice(P.dev);
  info->active = P.active;
  info->paused = P.paused;
  info->index  = P.index;
  info->count  = P.count;
  if (P.active && P.open) {
    snprintf(info->title, sizeof info->title, "%s", P.titles[P.index]);
    snprintf(info->artist, sizeof info->artist, "%s", P.artists[P.index]);
    snprintf(info->album, sizeof info->album, "%s", P.albums[P.index]);
    snprintf(info->path, sizeof info->path, "%s", P.paths[P.index]);
    info->pos = (double)P.frames_done / P.rate;
    info->dur = (double)P.frames_total / P.rate;
  }
  SDL_UnlockAudioDevice(P.dev);
}
