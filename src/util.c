#include "app.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include <SDL.h>

#include "cJSON.h"

Config g_cfg;

static FILE      *g_log;
static SDL_mutex *g_log_lock;

void make_dir(const char *path) {
  mkdir(path, 0777);
}

void data_path(char *out, size_t n, const char *name) {
  snprintf(out, n, "%s/%s", g_cfg.data_dir, name);
}

void log_open(void) {
  char path[600];
  g_log_lock = SDL_CreateMutex();
  data_path(path, sizeof path, "log.txt");
  g_log = fopen(path, "w");
}

void log_msg(const char *fmt, ...) {
  char    line[1024];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);

  if (g_log_lock) SDL_LockMutex(g_log_lock);
  fprintf(stderr, "%s\n", line);
  if (g_log) {
    fprintf(g_log, "%s\n", line);
    fflush(g_log);
  }
  if (g_log_lock) SDL_UnlockMutex(g_log_lock);
}

char *read_file(const char *path, size_t *len) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (n < 0) {
    fclose(f);
    return NULL;
  }
  char *buf = malloc((size_t)n + 1);
  if (buf) {
    n = (long)fread(buf, 1, (size_t)n, f);
    buf[n] = 0;
    if (len) *len = (size_t)n;
  }
  fclose(f);
  return buf;
}

bool write_file(const char *path, const char *data) {
  char tmp[700];
  snprintf(tmp, sizeof tmp, "%s.tmp", path);
  FILE *f = fopen(tmp, "wb");
  if (!f) return false;
  size_t n  = strlen(data);
  bool   ok = fwrite(data, 1, n, f) == n;
  ok = fclose(f) == 0 && ok;
  if (ok) ok = rename(tmp, path) == 0;
  if (!ok) remove(tmp);
  return ok;
}

const char *file_ext(const char *name) {
  const char *dot = strrchr(name, '.');
  if (!dot) return "";
  if (!strcasecmp(dot, ".mp3")) return "mp3";
  if (!strcasecmp(dot, ".flac")) return "flac";
  return "";
}

static void copy_str(const cJSON *root, const char *key, char *out, size_t n) {
  const cJSON *v = cJSON_GetObjectItemCaseSensitive(root, key);
  if (cJSON_IsString(v) && v->valuestring)
    snprintf(out, n, "%s", v->valuestring);
}

bool config_load(const char *path) {
  g_cfg.port = 8765;

  char *text = read_file(path, NULL);
  if (!text) return false;
  cJSON *root = cJSON_Parse(text);
  free(text);
  if (!root) return false;

  copy_str(root, "client_id", g_cfg.client_id, sizeof g_cfg.client_id);
  copy_str(root, "client_secret", g_cfg.client_secret, sizeof g_cfg.client_secret);
  copy_str(root, "redirect_uri", g_cfg.redirect_uri, sizeof g_cfg.redirect_uri);
  copy_str(root, "root_folder", g_cfg.root_folder, sizeof g_cfg.root_folder);
  copy_str(root, "host", g_cfg.host, sizeof g_cfg.host);
  const cJSON *port = cJSON_GetObjectItemCaseSensitive(root, "port");
  if (cJSON_IsNumber(port) && port->valueint > 0) g_cfg.port = port->valueint;
  cJSON_Delete(root);

  /* Trim slashes around the root folder so prefix matching is simple. */
  char *r = g_cfg.root_folder;
  while (*r == '/') memmove(r, r + 1, strlen(r));
  size_t n = strlen(r);
  while (n && r[n - 1] == '/') r[--n] = 0;

  return g_cfg.client_id[0] && g_cfg.client_secret[0] && g_cfg.redirect_uri[0];
}

Settings g_settings;

uint64_t hash_str(const char *s) {
  uint64_t h = 1469598103934665603ull;
  for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211ull;
  return h;
}

static int get_int(const cJSON *root, const char *key, int fallback) {
  const cJSON *v = cJSON_GetObjectItemCaseSensitive(root, key);
  return cJSON_IsNumber(v) ? v->valueint : fallback;
}

void settings_load(void) {
  char path[600];
  memset(&g_settings, 0, sizeof g_settings);
  g_settings.volume = 100;
  data_path(path, sizeof path, "settings.json");
  char *text = read_file(path, NULL);
  if (!text) return;
  cJSON *root = cJSON_Parse(text);
  free(text);
  const cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "root_id");
  if (cJSON_IsString(id)) {
    g_settings.chosen = true;
    copy_str(root, "root_id", g_settings.root_id, sizeof g_settings.root_id);
    copy_str(root, "root_path", g_settings.root_path, sizeof g_settings.root_path);
  }
  copy_str(root, "local_path", g_settings.local_path, sizeof g_settings.local_path);
  g_settings.source     = get_int(root, "source", SOURCE_LOCAL) == SOURCE_DRIVE ? SOURCE_DRIVE : SOURCE_LOCAL;
  g_settings.visualizer = get_int(root, "visualizer", 0);
  g_settings.theme      = get_int(root, "theme", 0);
  g_settings.viz_full   = get_int(root, "viz_full", 0) != 0;
  g_settings.online_lyrics = get_int(root, "online_lyrics", 0) != 0;
  if (g_settings.visualizer < 0 || g_settings.visualizer >= VIZ_COUNT) g_settings.visualizer = 0;
  if (g_settings.theme < 0) g_settings.theme = 0;
  g_settings.volume    = get_int(root, "volume", 100);
  g_settings.eq_preset = get_int(root, "eq_preset", 0);
  if (g_settings.volume < 0 || g_settings.volume > 100) g_settings.volume = 100;
  const cJSON *eq = cJSON_GetObjectItemCaseSensitive(root, "eq");
  for (int i = 0; i < EQ_BANDS; i++) {
    const cJSON *v  = cJSON_IsArray(eq) ? cJSON_GetArrayItem(eq, i) : NULL;
    int          db = cJSON_IsNumber(v) ? v->valueint : 0;
    g_settings.eq[i] = db < -12 ? -12 : db > 12 ? 12 : db;
  }
  cJSON_Delete(root);
}

bool settings_save(void) {
  char   path[600];
  cJSON *root = cJSON_CreateObject();
  if (g_settings.chosen) {
    cJSON_AddStringToObject(root, "root_id", g_settings.root_id);
    cJSON_AddStringToObject(root, "root_path", g_settings.root_path);
  }
  cJSON_AddStringToObject(root, "local_path", g_settings.local_path);
  cJSON_AddNumberToObject(root, "source", g_settings.source);
  cJSON_AddNumberToObject(root, "visualizer", g_settings.visualizer);
  cJSON_AddNumberToObject(root, "theme", g_settings.theme);
  cJSON_AddNumberToObject(root, "viz_full", g_settings.viz_full ? 1 : 0);
  cJSON_AddNumberToObject(root, "online_lyrics", g_settings.online_lyrics ? 1 : 0);
  cJSON_AddNumberToObject(root, "volume", g_settings.volume);
  cJSON_AddNumberToObject(root, "eq_preset", g_settings.eq_preset);
  cJSON_AddItemToObject(root, "eq", cJSON_CreateIntArray(g_settings.eq, EQ_BANDS));
  char *text = cJSON_PrintUnformatted(root);
  data_path(path, sizeof path, "settings.json");
  bool ok = text && write_file(path, text);
  free(text);
  cJSON_Delete(root);
  return ok;
}

bool source_ready(void) {
  return g_settings.source == SOURCE_LOCAL ? g_settings.local_path[0] != 0 : g_settings.chosen;
}

#ifdef DT_APP
/* ------------------------------------------------- folders, in a PS5 app */

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#define XDIR_BUF (256 * 1024) /* the system refuses buffers smaller than a folder's block */

struct XDir {
  int   fd, len, pos;
  char *buf;
};

XDir *x_opendir(const char *path) {
  int fd = open(path, O_RDONLY | O_DIRECTORY);
  if (fd < 0) return NULL;
  XDir *d = calloc(1, sizeof *d);
  if (d) d->buf = malloc(XDIR_BUF);
  if (!d || !d->buf) {
    free(d);
    close(fd);
    errno = ENOMEM;
    return NULL;
  }
  d->fd = fd;
  return d;
}

struct dirent *x_readdir(XDir *d) {
  for (;;) {
    if (d->pos >= d->len) {
      d->len = (int)getdents(d->fd, d->buf, XDIR_BUF);
      d->pos = 0;
      if (d->len <= 0) return NULL;
    }
    struct dirent *e = (struct dirent *)(d->buf + d->pos);
    if (e->d_reclen == 0) return NULL;
    d->pos += e->d_reclen;
    if (e->d_fileno != 0) return e; /* 0 marks a deleted entry */
  }
}

int x_closedir(XDir *d) {
  close(d->fd);
  free(d->buf);
  free(d);
  return 0;
}
#endif
