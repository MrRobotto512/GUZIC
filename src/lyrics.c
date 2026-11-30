/*
 * Song lyrics for the lyrics visualizer.
 *
 * For the track being played, lyrics are looked for in this order:
 *   1. a .lrc file beside the audio file (same name),
 *   2. lyrics stored inside the file (ID3 USLT, FLAC LYRICS comments),
 *   3. lyrics fetched earlier, kept in <data>/lyrics/,
 *   4. the LRCLIB service (lrclib.net), only if online lyrics are switched on
 *      in settings, because that sends the song's title, artist, album and
 *      length to that service.
 * Text in LRC form ("[01:23.45] words") gives timed lines; anything else is
 * shown as plain text that scrolls with the song.
 *
 * The search runs on a worker thread. Everything the UI reads is owned by
 * the main thread: the worker only hands over a finished result.
 */
#include "app.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#include "cJSON.h"

typedef struct {
  LyricLine *lines;
  int        count;
  bool       synced;
  char       source[48];
} Result;

static struct {
  char   path[700], title[256], artist[256], album[256];
  double dur;
  bool   online;
} g_job;

static Result        g_now;            /* what the UI shows (main thread) */
static Result        g_done;           /* finished by the worker, not yet adopted */
static volatile int  g_state = LYRICS_NONE;
static volatile bool g_has_done;
static SDL_Thread   *g_thread;
static char          g_current[700];   /* path the current state belongs to */
static bool          g_current_online;

static void result_free(Result *r) {
  for (int i = 0; i < r->count; i++) free(r->lines[i].text);
  free(r->lines);
  memset(r, 0, sizeof *r);
}

static void add_line(Result *r, int *cap, double t, const char *text, size_t len) {
  while (len && isspace((unsigned char)text[len - 1])) len--;
  while (len && isspace((unsigned char)*text)) text++, len--;
  if (r->count == *cap) {
    *cap     = *cap ? *cap * 2 : 64;
    r->lines = realloc(r->lines, (size_t)*cap * sizeof(LyricLine));
  }
  r->lines[r->count].t    = t;
  r->lines[r->count].text = malloc(len + 1);
  memcpy(r->lines[r->count].text, text, len);
  r->lines[r->count].text[len] = 0;
  r->count++;
}

static int cmp_line(const void *a, const void *b) {
  double x = ((const LyricLine *)a)->t, y = ((const LyricLine *)b)->t;
  return x < y ? -1 : x > y;
}

/* Reads "[mm:ss.xx]" at s; returns the seconds and moves *end past it, or -1. */
static double stamp(const char *s, const char **end) {
  if (*s != '[' || !isdigit((unsigned char)s[1])) return -1;
  char  *e;
  long   mm = strtol(s + 1, &e, 10);
  if (*e != ':') return -1;
  double ss = strtod(e + 1, &e);
  if (*e != ']') return -1;
  *end = e + 1;
  return (double)mm * 60.0 + ss;
}

/* Turns lyric text into lines: timed if it carries LRC time stamps. */
static void parse(const char *text, Result *r) {
  int cap = 0, timed = 0, plain = 0;
  for (const char *p = text; *p;) {
    const char *eol = p + strcspn(p, "\r\n");
    const char *q   = p, *after;
    double      times[16];
    int         n = 0;
    while (n < 16 && (times[n] = stamp(q, &after)) >= 0) q = after, n++;
    if (n > 0) {
      for (int i = 0; i < n; i++) add_line(r, &cap, times[i], q, (size_t)(eol - q));
      timed++;
    } else if (*p == '[' && memchr(p, ':', (size_t)(eol - p)) && eol > p && eol[-1] == ']') {
      /* an LRC header such as [ar:Artist]: not a lyric */
    } else {
      add_line(r, &cap, -1, p, (size_t)(eol - p));
      if (eol > p) plain++;
    }
    p = eol;
    if (*p == '\r') p++;
    if (*p == '\n') p++;
  }
  r->synced = timed > 0 && timed >= plain;
  if (r->synced) {
    /* drop untimed leftovers and put the lines in order */
    int k = 0;
    for (int i = 0; i < r->count; i++) {
      if (r->lines[i].t < 0)
        free(r->lines[i].text);
      else
        r->lines[k++] = r->lines[i];
    }
    r->count = k;
    qsort(r->lines, (size_t)r->count, sizeof(LyricLine), cmp_line);
  } else {
    /* trim blank lines from both ends */
    while (r->count && !r->lines[r->count - 1].text[0]) free(r->lines[--r->count].text);
    int lead = 0;
    while (lead < r->count && !r->lines[lead].text[0]) free(r->lines[lead++].text);
    memmove(r->lines, r->lines + lead, (size_t)(r->count - lead) * sizeof(LyricLine));
    r->count -= lead;
  }
}

static bool has_words(const char *text) {
  for (; text && *text; text++)
    if (isalnum((unsigned char)*text) || (unsigned char)*text >= 0x80) return true;
  return false;
}

static void cache_path(char *out, size_t n) {
  char key[800];
  snprintf(key, sizeof key, "%s\x01%s\x01%s", g_job.artist, g_job.title, g_job.album);
  snprintf(out, n, "%s/lyrics/%016llx.lrc", g_cfg.data_dir, (unsigned long long)hash_str(key));
}

/* Asks LRCLIB. Returns malloc'd lyric text (timed if it has it), "" when the
   service knows of none, or NULL when it could not be asked. */
static char *fetch_online(void) {
  char *ar = http_escape(g_job.artist), *ti = http_escape(g_job.title), *al = http_escape(g_job.album);
  char  url[2048];
  Buf   reply;
  char *found = NULL;

  snprintf(url, sizeof url, "https://lrclib.net/api/get?artist_name=%s&track_name=%s&album_name=%s&duration=%d",
           ar, ti, al, (int)(g_job.dur + 0.5));
  long   code = http_get(url, NULL, &reply);
  cJSON *root = code == 200 ? cJSON_Parse(reply.data ? reply.data : "") : NULL;
  cJSON *hit  = root;
  free(reply.data);

  if (code == 404) { /* no exact match: take the closest search result */
    snprintf(url, sizeof url, "https://lrclib.net/api/search?artist_name=%s&track_name=%s", ar, ti);
    code = http_get(url, NULL, &reply);
    root = code == 200 ? cJSON_Parse(reply.data ? reply.data : "") : NULL;
    free(reply.data);
    hit = NULL;
    double       best = 1e9;
    const cJSON *e;
    cJSON_ArrayForEach(e, root) {
      const cJSON *d    = cJSON_GetObjectItemCaseSensitive(e, "duration");
      const cJSON *sync = cJSON_GetObjectItemCaseSensitive(e, "syncedLyrics");
      double       off  = cJSON_IsNumber(d) ? d->valuedouble - g_job.dur : 60;
      if (off < 0) off = -off;
      if (!cJSON_IsString(sync)) off += 30; /* prefer timed lyrics */
      if (off < best) best = off, hit = (cJSON *)e;
    }
    if (best > 45) hit = NULL; /* a different recording: its timing would be wrong */
  }

  if (hit) {
    const cJSON *sync  = cJSON_GetObjectItemCaseSensitive(hit, "syncedLyrics");
    const cJSON *plain = cJSON_GetObjectItemCaseSensitive(hit, "plainLyrics");
    if (cJSON_IsString(sync) && has_words(sync->valuestring))
      found = strdup(sync->valuestring);
    else if (cJSON_IsString(plain) && has_words(plain->valuestring))
      found = strdup(plain->valuestring);
    else
      found = strdup("");
  } else if (code == 200 || code == 404) {
    found = strdup("");
  }
  cJSON_Delete(root);
  free(ar), free(ti), free(al);
  return found;
}

static int worker(void *arg) {
  (void)arg;
  Result      r = {0};
  char       *text = NULL;
  const char *source = "";

  /* 1. a .lrc file beside the song */
  char side[720];
  snprintf(side, sizeof side, "%s", g_job.path);
  char *dot = strrchr(side, '.');
  if (dot && strlen(side) + 1 < sizeof side) {
    strcpy(dot, ".lrc");
    text = read_file(side, NULL);
    if (text) source = "from the .lrc file";
  }
  /* 2. inside the song file */
  if (!has_words(text)) {
    free(text);
    text = tags_read_lyrics(g_job.path);
    if (text) source = "from the song file";
  }
  /* 3. fetched before; an empty file records that the service had none */
  char cache[700];
  cache_path(cache, sizeof cache);
  bool known_missing = false;
  if (!has_words(text)) {
    free(text);
    text = read_file(cache, NULL);
    if (text && !has_words(text)) known_missing = true;
    if (text) source = "from lrclib.net";
  }
  /* 4. the online service */
  if (!has_words(text) && g_job.online && !known_missing) {
    free(text);
    text = fetch_online();
    if (text) {
      char dir[600];
      data_path(dir, sizeof dir, "lyrics");
      make_dir(dir);
      write_file(cache, text);
      source = "from lrclib.net";
    } else {
      log_msg("lyrics: could not ask lrclib.net about \"%s\"", g_job.title);
    }
  }

  if (has_words(text)) {
    parse(text, &r);
    snprintf(r.source, sizeof r.source, "%s", source);
  }
  free(text);
  g_done     = r;
  g_has_done = true;
  return 0;
}

void lyrics_request(const char *path, const char *title, const char *artist, const char *album, double dur) {
  /* adopt a finished search */
  if (g_has_done) {
    SDL_WaitThread(g_thread, NULL);
    g_thread   = NULL;
    g_has_done = false;
    result_free(&g_now);
    g_now   = g_done;
    g_state = g_now.count ? LYRICS_READY : LYRICS_MISSING;
    memset(&g_done, 0, sizeof g_done);
  }
  if (g_thread) return; /* still searching; a changed song is picked up afterwards */

  bool online = g_settings.online_lyrics;
  if (!strcmp(path, g_current) && (g_state != LYRICS_MISSING || online == g_current_online)) return;

  snprintf(g_current, sizeof g_current, "%s", path);
  g_current_online = online;
  result_free(&g_now);
  snprintf(g_job.path, sizeof g_job.path, "%s", path);
  snprintf(g_job.title, sizeof g_job.title, "%s", title);
  snprintf(g_job.album, sizeof g_job.album, "%s", album);
  /* the library lists a song under its album's artist; the lookup wants the
     performer of this track, which the file's own tags name */
  Tags tags;
  if (tags_read(path, &tags) && tags.performer[0])
    snprintf(g_job.artist, sizeof g_job.artist, "%s", tags.performer);
  else
    snprintf(g_job.artist, sizeof g_job.artist, "%s", artist);
  g_job.dur    = dur;
  g_job.online = online;
  g_state      = LYRICS_LOADING;
  g_thread     = SDL_CreateThread(worker, "lyrics", NULL);
}

int lyrics_state(void) {
  return g_state;
}

int lyrics_count(void) {
  return g_state == LYRICS_READY ? g_now.count : 0;
}

const LyricLine *lyrics_line(int i) {
  return i >= 0 && i < g_now.count ? &g_now.lines[i] : NULL;
}

bool lyrics_synced(void) {
  return g_now.synced;
}

const char *lyrics_source(void) {
  return g_now.source;
}

void lyrics_shutdown(void) {
  if (g_thread) SDL_WaitThread(g_thread, NULL);
  g_thread = NULL;
}
