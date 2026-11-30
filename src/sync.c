/*
 * Mirrors the Drive music library to local storage.
 *
 * One query lists every folder and audio file the account can see; folder
 * paths are rebuilt from the parent links. Missing files are then downloaded
 * one at a time into <data>/music/<file id>.<ext>.
 */
#include "app.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#include "cJSON.h"

#define FILES_URL   "https://www.googleapis.com/drive/v3/files"
#define FOLDER_MIME "application/vnd.google-apps.folder"

SyncStatus g_sync;

static SDL_Thread   *g_thread;
static SDL_mutex    *g_lock;
static Library      *g_pending;
static volatile bool g_running;

typedef struct {
  char  id[64];
  char  parent[64];
  char *name;
} Node;

typedef struct {
  Node *v;
  int   n, cap;
} Nodes;

static Node *nodes_push(Nodes *a) {
  if (a->n == a->cap) {
    a->cap = a->cap ? a->cap * 2 : 512;
    a->v   = realloc(a->v, (size_t)a->cap * sizeof(Node));
  }
  Node *x = &a->v[a->n++];
  memset(x, 0, sizeof *x);
  return x;
}

static void nodes_free(Nodes *a) {
  for (int i = 0; i < a->n; i++) free(a->v[i].name);
  free(a->v);
}

static int cmp_node(const void *a, const void *b) {
  return strcmp(((const Node *)a)->id, ((const Node *)b)->id);
}

/* Drive ids become file names, so accept only the characters Drive uses. */
static bool safe_id(const char *id) {
  if (!*id || strlen(id) >= 64) return false;
  for (; *id; id++)
    if (!isalnum((unsigned char)*id) && *id != '-' && *id != '_') return false;
  return true;
}

static void fail(const char *msg) {
  snprintf(g_sync.error, sizeof g_sync.error, "%s", msg);
  log_msg("sync: %s", msg);
  g_sync.phase = SYNC_ERROR;
}

/* GET with one retry on a fresh token if Google answers 401. */
long drive_get(const char *url, Buf *out) {
  char token[2048];
  out->data = NULL;
  out->len  = 0;
  if (!auth_access_token(token, sizeof token, false)) return 401;
  long code = http_get(url, token, out);
  if (code == 401) {
    free(out->data);
    out->data = NULL;
    if (!auth_access_token(token, sizeof token, true)) return 401;
    code = http_get(url, token, out);
  }
  return code;
}

static bool list_drive(Nodes *folders, Nodes *files, Library *sizes) {
  char *q = http_escape("trashed=false and (mimeType='" FOLDER_MIME
                        "' or mimeType contains 'audio/')");
  char *fields = http_escape("nextPageToken,files(id,name,mimeType,parents,size)");
  char  page[512] = "";
  bool  ok = true;

  do {
    char url[2048];
    snprintf(url, sizeof url, FILES_URL "?pageSize=1000&q=%s&fields=%s%s%s", q, fields,
             page[0] ? "&pageToken=" : "", page);
    Buf  reply;
    long code = drive_get(url, &reply);
    if (code != 200) {
      char msg[200];
      if (code == 401)
        snprintf(msg, sizeof msg, "Google sign-in expired. Sign in again.");
      else if (code == 403)
        snprintf(msg, sizeof msg, "Google refused the request (403). Is the Drive API enabled?");
      else if (code < 0)
        snprintf(msg, sizeof msg, "Could not reach Google Drive. Check the network.");
      else
        snprintf(msg, sizeof msg, "Google Drive returned HTTP %ld.", code);
      if (reply.data) log_msg("sync: %.300s", reply.data);
      fail(msg);
      free(reply.data);
      ok = false;
      break;
    }

    cJSON *root = cJSON_Parse(reply.data ? reply.data : "");
    free(reply.data);
    const cJSON *next = cJSON_GetObjectItemCaseSensitive(root, "nextPageToken");
    char        *tok  = cJSON_IsString(next) ? http_escape(next->valuestring) : NULL;
    snprintf(page, sizeof page, "%s", tok ? tok : "");
    free(tok);

    const cJSON *f;
    cJSON_ArrayForEach(f, cJSON_GetObjectItemCaseSensitive(root, "files")) {
      const cJSON *id      = cJSON_GetObjectItemCaseSensitive(f, "id");
      const cJSON *name    = cJSON_GetObjectItemCaseSensitive(f, "name");
      const cJSON *mime    = cJSON_GetObjectItemCaseSensitive(f, "mimeType");
      const cJSON *parents = cJSON_GetObjectItemCaseSensitive(f, "parents");
      const cJSON *size    = cJSON_GetObjectItemCaseSensitive(f, "size");
      if (!cJSON_IsString(id) || !cJSON_IsString(name) || !cJSON_IsString(mime)) continue;
      if (!safe_id(id->valuestring)) continue;

      bool is_folder = !strcmp(mime->valuestring, FOLDER_MIME);
      if (!is_folder && !file_ext(name->valuestring)[0]) continue; /* not MP3/FLAC */

      Node *x = nodes_push(is_folder ? folders : files);
      snprintf(x->id, sizeof x->id, "%s", id->valuestring);
      x->name = strdup(name->valuestring);
      for (char *p = x->name; *p; p++)
        if (*p == '/') *p = '_';
      const cJSON *p0 = cJSON_GetArrayItem(parents, 0);
      if (cJSON_IsString(p0) && safe_id(p0->valuestring))
        snprintf(x->parent, sizeof x->parent, "%s", p0->valuestring);

      if (!is_folder) {
        /* Sizes ride along in a scratch library, index-aligned with `files`. */
        lib_add(sizes, x->id, "", "",
                cJSON_IsString(size) ? strtoll(size->valuestring, NULL, 10) : 0);
        g_sync.listed = files->n;
      }
    }
    cJSON_Delete(root);
  } while (page[0] && !g_sync.cancel);

  free(q);
  free(fields);
  return ok && !g_sync.cancel;
}

/* Builds "A/B/C" for the folder `parent` by walking up to the Drive root, or
   up to the chosen music folder `root_id` when one is set. Returns false when
   a music folder is set and `parent` is not inside it. */
static bool build_dir(const Nodes *folders, const char *parent, const char *root_id, char *out,
                      size_t n) {
  const char *chain[32];
  int         depth  = 0;
  bool        inside = !*root_id;
  Node        key;
  while (*parent && depth < 32) {
    if (*root_id && !strcmp(parent, root_id)) {
      inside = true;
      break;
    }
    snprintf(key.id, sizeof key.id, "%s", parent);
    const Node *x = bsearch(&key, folders->v, (size_t)folders->n, sizeof(Node), cmp_node);
    if (!x) break; /* reached "My Drive", which the listing does not include */
    chain[depth++] = x->name;
    parent         = x->parent;
  }
  out[0] = 0;
  for (int i = depth - 1; i >= 0; i--) {
    size_t used = strlen(out);
    snprintf(out + used, n - used, "%s%s", chain[i], i ? "/" : "");
  }
  return inside;
}

/* Applies the optional root_folder filter; returns false to skip the track. */
static bool under_root(char *dir) {
  const char *root = g_cfg.root_folder;
  size_t      n    = strlen(root);
  if (!n) return true;
  if (strncasecmp(dir, root, n) != 0 || (dir[n] && dir[n] != '/')) return false;
  memmove(dir, dir + n + (dir[n] == '/'), strlen(dir + n + (dir[n] == '/')) + 1);
  return true;
}

/* Deletes local files whose track is no longer in the library. */
static void prune(const Library *lib) {
  char dirpath[600];
  data_path(dirpath, sizeof dirpath, "music");
  DIR *d = opendir(dirpath);
  if (!d) return;
  struct dirent *e;
  while ((e = readdir(d))) {
    const char *dot = strrchr(e->d_name, '.');
    if (e->d_name[0] == '.' || !dot) continue;
    bool keep = false;
    for (int i = 0; i < lib->count && !keep; i++) {
      size_t n = strlen(lib->tracks[i].id);
      keep = (size_t)(dot - e->d_name) == n && !strncmp(e->d_name, lib->tracks[i].id, n) &&
             !strcmp(dot + 1, file_ext(lib->tracks[i].name));
    }
    if (!keep) {
      char path[1100];
      snprintf(path, sizeof path, "%s/%s", dirpath, e->d_name);
      log_msg("sync: removing %s", e->d_name);
      remove(path);
    }
  }
  closedir(d);
}

static void download_all(const Library *lib) {
  int     total = 0;
  int64_t bytes = 0;
  bool   *need  = calloc((size_t)lib->count + 1, 1);
  for (int i = 0; i < lib->count; i++) {
    need[i] = !track_is_local(&lib->tracks[i]);
    if (need[i]) {
      total++;
      bytes += lib->tracks[i].size;
    }
  }
  g_sync.done = g_sync.failed = 0;
  g_sync.bytes_done  = 0;
  g_sync.bytes_total = bytes;
  g_sync.total       = total;
  g_sync.phase       = SYNC_DOWNLOADING;
  log_msg("sync: %d of %d tracks to download", total, lib->count);

  for (int i = 0; i < lib->count && !g_sync.cancel; i++) {
    if (!need[i]) continue;
    const Track *t = &lib->tracks[i];
    char         path[700], part[720], url[256], token[2048];
    track_path(t, path, sizeof path);
    snprintf(part, sizeof part, "%s.part", path);
    snprintf(url, sizeof url, FILES_URL "/%s?alt=media", t->id);

    long code = 401;
    for (int attempt = 0; attempt < 2 && code == 401; attempt++) {
      if (!auth_access_token(token, sizeof token, attempt > 0)) break;
      code = http_download(url, token, part, &g_sync.bytes_done, &g_sync.cancel);
    }
    if (code == 200 && rename(part, path) == 0) {
      g_sync.done++;
    } else if (!g_sync.cancel) {
      remove(part);
      g_sync.failed++;
      log_msg("sync: failed to download %s/%s (HTTP %ld)", t->dir, t->name, code);
    }
  }
  free(need);
}

static int sync_thread(void *arg) {
  (void)arg;
  Nodes    folders = {0}, files = {0};
  Library *sizes = lib_new();
  Library *lib   = NULL;

  if (list_drive(&folders, &files, sizes)) {
    qsort(folders.v, (size_t)folders.n, sizeof(Node), cmp_node);
    lib = lib_new();
    for (int i = 0; i < files.n; i++) {
      char dir[1024];
      if (!build_dir(&folders, files.v[i].parent, g_settings.root_id, dir, sizeof dir)) continue;
      /* config.json's root_folder is the older, name-based way to do the same */
      if (g_settings.root_id[0] || under_root(dir))
        lib_add(lib, files.v[i].id, files.v[i].name, dir, sizes->tracks[i].size);
    }
    lib_sort(lib);
    log_msg("sync: found %d tracks in %d folders", lib->count, folders.n);

    if (!lib_save(lib)) log_msg("sync: could not save the library index");
    SDL_LockMutex(g_lock);
    lib_free(g_pending);
    g_pending = lib_clone(lib);
    SDL_UnlockMutex(g_lock);

    /* An empty listing more likely means a problem than an emptied Drive. */
    if (lib->count > 0) prune(lib);
    download_all(lib);
    if (!g_sync.cancel) g_sync.phase = SYNC_DONE;
  }

  lib_free(lib);
  lib_free(sizes);
  nodes_free(&folders);
  nodes_free(&files);
  g_running = false;
  return 0;
}

bool sync_running(void) {
  return g_running;
}

void sync_start(void) {
  if (g_running) return;
  if (g_thread) SDL_WaitThread(g_thread, NULL);
  if (!g_lock) g_lock = SDL_CreateMutex();

  char music[600];
  data_path(music, sizeof music, "music");
  make_dir(music);

  g_sync.cancel = false;
  g_sync.listed = g_sync.total = g_sync.done = g_sync.failed = 0;
  g_sync.bytes_total = g_sync.bytes_done = 0;
  g_sync.error[0] = 0;
  g_sync.phase    = SYNC_LISTING;
  g_running       = true;
  g_thread        = SDL_CreateThread(sync_thread, "sync", NULL);
}

void sync_stop(void) {
  g_sync.cancel = true;
  if (g_thread) SDL_WaitThread(g_thread, NULL);
  g_thread = NULL;
}

Library *sync_take_library(void) {
  if (!g_lock) return NULL;
  SDL_LockMutex(g_lock);
  Library *lib = g_pending;
  g_pending    = NULL;
  SDL_UnlockMutex(g_lock);
  return lib;
}
