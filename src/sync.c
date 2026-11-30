/*
 * Builds the library from the chosen source.
 *
 * Google Drive: one query lists every folder and audio file the account can
 * see; folder paths are rebuilt from the parent links, and missing files are
 * downloaded one at a time into <data>/music/<file id>.<ext>.
 *
 * Local folder: the folder is walked for MP3 and FLAC files, which are played
 * where they are.
 *
 * Either way each file's tags are read once and kept in the library index.
 */
#include "app.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include <SDL.h>

#include "cJSON.h"

#define FILES_URL   "https://www.googleapis.com/drive/v3/files"
#define FOLDER_MIME "application/vnd.google-apps.folder"

SyncStatus g_sync;

static SDL_Thread   *g_thread;
static SDL_mutex    *g_lock;
static Library      *g_pending;
static volatile bool g_running;
static Uint32        g_last_publish;

typedef struct {
  char    id[64];
  char    parent[64];
  char   *name;
  int64_t size;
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

/* Hands the UI a copy of the library as it stands. */
static void publish(const Library *lib) {
  Library *copy = lib_clone(lib);
  SDL_LockMutex(g_lock);
  lib_free(g_pending);
  g_pending = copy;
  SDL_UnlockMutex(g_lock);
  g_last_publish = SDL_GetTicks();
}

/* Tags read on an earlier run are kept, so files are only scanned once. */
static void carry_over(Library *lib) {
  Library *old = lib_load();
  if (!old) return;
  lib_sort_by_id(old);
  for (int i = 0; i < lib->count; i++) {
    Track       *t = &lib->tracks[i];
    const Track *o = lib_find(old, t->id);
    if (o && o->scanned && o->size == t->size) {
      Tags tags = {0};
      snprintf(tags.title, sizeof tags.title, "%s", o->title);
      snprintf(tags.artist, sizeof tags.artist, "%s", o->artist);
      snprintf(tags.album, sizeof tags.album, "%s", o->album);
      tags.track = o->track_no;
      tags.disc  = o->disc_no;
      track_set_tags(t, &tags);
    }
  }
  lib_free(old);
}

/* Reads tags of files that are present but not yet scanned. */
static void scan_present(Library *lib) {
  for (int i = 0; i < lib->count && !g_sync.cancel; i++) {
    Track *t = &lib->tracks[i];
    if (t->scanned || !track_is_local(t)) continue;
    track_scan(t);
    if (SDL_GetTicks() - g_last_publish > 3000) publish(lib);
  }
}

/* ------------------------------------------------------------ Google Drive */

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

static bool list_drive(Nodes *folders, Nodes *files) {
  char *q = http_escape("trashed=false and (mimeType='" FOLDER_MIME
                        "' or mimeType contains 'audio/')");
  char *fields = http_escape("nextPageToken,files(id,name,mimeType,parents,size)");
  char  page[4096] = ""; /* Drive's page tokens run to several hundred characters */
  bool  ok = true;

  do {
    char url[8192];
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
        x->size       = cJSON_IsString(size) ? strtoll(size->valuestring, NULL, 10) : 0;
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

/* config.json's root_folder: the older, name-based way to limit the sync. */
static bool under_root(char *dir) {
  const char *root = g_cfg.root_folder;
  size_t      n    = strlen(root);
  if (!n) return true;
  if (strncasecmp(dir, root, n) != 0 || (dir[n] && dir[n] != '/')) return false;
  memmove(dir, dir + n + (dir[n] == '/'), strlen(dir + n + (dir[n] == '/')) + 1);
  return true;
}

/* Deletes downloaded files whose track is no longer in the library. */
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

static void download_all(Library *lib) {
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
    Track *t = &lib->tracks[i];
    char   part[720], url[256], token[2048];
    snprintf(part, sizeof part, "%s.part", t->path);
    snprintf(url, sizeof url, FILES_URL "/%s?alt=media", t->id);

    long code = 401;
    for (int attempt = 0; attempt < 2 && code == 401; attempt++) {
      if (!auth_access_token(token, sizeof token, attempt > 0)) break;
      code = http_download(url, token, part, &g_sync.bytes_done, &g_sync.cancel);
    }
    if (code == 200 && rename(part, t->path) == 0) {
      track_scan(t);
      g_sync.done++;
      if (SDL_GetTicks() - g_last_publish > 3000) publish(lib);
    } else if (!g_sync.cancel) {
      remove(part);
      g_sync.failed++;
      log_msg("sync: failed to download %s/%s (HTTP %ld)", t->dir, t->name, code);
    }
  }
  free(need);
}

static Library *sync_drive(void) {
  Nodes    folders = {0}, files = {0};
  Library *lib = NULL;

  if (list_drive(&folders, &files)) {
    qsort(folders.v, (size_t)folders.n, sizeof(Node), cmp_node);
    lib = lib_new();
    for (int i = 0; i < files.n; i++) {
      char dir[1024];
      if (!build_dir(&folders, files.v[i].parent, g_settings.root_id, dir, sizeof dir)) continue;
      if (g_settings.root_id[0] || under_root(dir))
        lib_add(lib, files.v[i].id, files.v[i].name, dir, NULL, files.v[i].size);
    }
    log_msg("sync: found %d tracks in Google Drive", lib->count);
    carry_over(lib);
    publish(lib);

    /* An empty listing more likely means a problem than an emptied Drive. */
    if (lib->count > 0) prune(lib);
    scan_present(lib);
    lib_save(lib);
    download_all(lib);
  }
  nodes_free(&folders);
  nodes_free(&files);
  return lib;
}

/* ------------------------------------------------------------ local folder */

static void walk(Library *lib, const char *base, const char *rel, int depth) {
  char dirpath[1100];
  snprintf(dirpath, sizeof dirpath, "%s%s%s", base, rel[0] ? "/" : "", rel);
  DIR *d = opendir(dirpath);
  if (!d) {
    if (depth == 0) log_msg("sync: cannot open %s", dirpath);
    return;
  }
  struct dirent *e;
  while ((e = readdir(d)) && !g_sync.cancel) {
    if (e->d_name[0] == '.') continue;
    char        path[1400], sub[1100];
    struct stat st;
    snprintf(path, sizeof path, "%s/%s", dirpath, e->d_name);
    if (stat(path, &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      if (depth < 12) {
        snprintf(sub, sizeof sub, "%s%s%s", rel, rel[0] ? "/" : "", e->d_name);
        walk(lib, base, sub, depth + 1);
      }
    } else if (file_ext(e->d_name)[0]) {
      char id[64];
      snprintf(id, sizeof id, "L%016llx", (unsigned long long)hash_str(path));
      lib_add(lib, id, e->d_name, rel, path, (int64_t)st.st_size);
      g_sync.listed = lib->count;
    }
  }
  closedir(d);
}

static Library *sync_local(void) {
  Library *lib = lib_new();
  walk(lib, g_settings.local_path, "", 0);
  log_msg("sync: found %d tracks in %s", lib->count, g_settings.local_path);
  carry_over(lib);
  publish(lib);
  scan_present(lib);
  return lib;
}

/* ------------------------------------------------------------------ thread */

static int sync_thread(void *arg) {
  (void)arg;
  Library *lib = g_settings.source == SOURCE_LOCAL ? sync_local() : sync_drive();
  if (lib) {
    if (!lib_save(lib)) log_msg("sync: could not save the library index");
    publish(lib);
    if (!g_sync.cancel) g_sync.phase = SYNC_DONE;
    lib_free(lib);
  }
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
