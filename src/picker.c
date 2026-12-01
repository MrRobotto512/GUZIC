/*
 * Browses the folders of the signed-in Google Drive so the music folder can
 * be chosen with the controller. Each folder's sub-folders are fetched on a
 * worker thread; the UI reads the list only while nothing is loading.
 */
#include "app.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include <SDL.h>

#include "cJSON.h"

#if defined(__ANDROID__)
#include <jni.h>
#endif

#define MAX_DEPTH 32

typedef struct {
  char  id[600]; /* Drive folder id, or a path on this device */
  char *name;
} Folder;

static bool g_local;

static Folder        g_stack[MAX_DEPTH]; /* path from the top; [0] is My Drive */
static int           g_depth;
static Folder       *g_list;
static int           g_count;
static char          g_error[200];
static volatile bool g_loading;
static SDL_Thread   *g_thread;

static void clear_list(void) {
  for (int i = 0; i < g_count; i++) free(g_list[i].name);
  free(g_list);
  g_list  = NULL;
  g_count = 0;
}

static void add_entry(int *cap, const char *id, const char *name);

static int load_thread(void *arg) {
  (void)arg;
  const char *parent = g_depth > 1 ? g_stack[g_depth - 1].id : "root";
  char        query[256];
  snprintf(query, sizeof query,
           "'%s' in parents and mimeType='application/vnd.google-apps.folder' and trashed=false",
           parent);
  char *q      = http_escape(query);
  char *fields = http_escape("nextPageToken,files(id,name)");
  char  page[4096] = ""; /* Drive's page tokens run to several hundred characters */
  int   cap = 0;

  do {
    char url[8192];
    snprintf(url, sizeof url,
             "https://www.googleapis.com/drive/v3/files?pageSize=1000&orderBy=name&q=%s&fields=%s%s%s",
             q, fields, page[0] ? "&pageToken=" : "", page);
    Buf  reply;
    long code = drive_get(url, &reply);
    if (code != 200) {
      if (code == 401)
        snprintf(g_error, sizeof g_error, "Google sign-in expired.");
      else if (code < 0)
        snprintf(g_error, sizeof g_error, "Could not reach Google Drive. Check the network.");
      else
        snprintf(g_error, sizeof g_error, "Google Drive returned HTTP %ld.", code);
      log_msg("picker: %s", g_error);
      free(reply.data);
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
      const cJSON *id   = cJSON_GetObjectItemCaseSensitive(f, "id");
      const cJSON *name = cJSON_GetObjectItemCaseSensitive(f, "name");
      if (!cJSON_IsString(id) || !cJSON_IsString(name) || strlen(id->valuestring) >= 64) continue;
      add_entry(&cap, id->valuestring, name->valuestring);
    }
    cJSON_Delete(root);
  } while (page[0]);

  free(q);
  free(fields);
  g_loading = false;
  return 0;
}

static void add_entry(int *cap, const char *id, const char *name) {
  if (g_count == *cap) {
    *cap   = *cap ? *cap * 2 : 64;
    g_list = realloc(g_list, (size_t)*cap * sizeof(Folder));
  }
  snprintf(g_list[g_count].id, sizeof g_list[g_count].id, "%s", id);
  g_list[g_count].name = strdup(name);
  g_count++;
}

static int cmp_folder(const void *a, const void *b) {
  return strcasecmp(((const Folder *)a)->name, ((const Folder *)b)->name);
}

/* Folders on this device. Listing is quick, so it runs on the caller. */
static void load_local(void) {
  int cap = 0;
  if (g_depth <= 1) {
#if defined(__ANDROID__)
    /* The tablet's own storage, then any memory cards beside it. */
    static const char *const roots[] = {"/storage/emulated/0"};
    /* An app may not list /storage itself, so Android is asked where the
       cards are (one path per line). */
    JNIEnv   *env  = SDL_AndroidGetJNIEnv();
    jobject   act  = SDL_AndroidGetActivity();
    jclass    cls  = (*env)->GetObjectClass(env, act);
    jmethodID m    = (*env)->GetMethodID(env, cls, "cardRoots", "()Ljava/lang/String;");
    jstring   js   = m ? (jstring)(*env)->CallObjectMethod(env, act, m) : NULL;
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    const char *all = js ? (*env)->GetStringUTFChars(env, js, NULL) : NULL;
    for (const char *p = all; p && *p;) {
      char   path[600];
      size_t n = strcspn(p, "\n");
      if (n > 0 && n < sizeof path) {
        memcpy(path, p, n);
        path[n] = 0;
        DIR *d = opendir(path);
        if (d) {
          char label[640];
          closedir(d);
          snprintf(label, sizeof label, "memory card  %s", path);
          add_entry(&cap, path, label);
        } else {
          log_msg("picker: cannot open the card at %s", path);
        }
      }
      p += n;
      if (*p) p++;
    }
    if (all) (*env)->ReleaseStringUTFChars(env, js, all);
    if (js) (*env)->DeleteLocalRef(env, js);
    (*env)->DeleteLocalRef(env, cls);
    (*env)->DeleteLocalRef(env, act);
#elif defined(__linux__)
    static const char *const roots[] = {"/home", "/mnt", "/media", "/"};
#else
    /* A PS5 app cannot list "/", so offer the places music can live. */
    static const char *const roots[] = {"/data",     "/mnt/usb0", "/mnt/usb1", "/mnt/usb2",
                                        "/mnt/usb3", "/mnt/usb4", "/mnt/usb5", "/mnt/usb6",
                                        "/mnt/usb7", "/mnt/ext0", "/mnt/ext1"};
#endif
    for (size_t i = 0; i < sizeof roots / sizeof roots[0]; i++) {
      DIR *d = opendir(roots[i]);
      if (!d) continue;
      closedir(d);
      add_entry(&cap, roots[i], roots[i]);
    }
    if (g_count == 0) snprintf(g_error, sizeof g_error, "No storage this app can read was found.");
    return;
  }
  const char *dir = g_stack[g_depth - 1].id;
  DIR        *d   = opendir(dir);
  if (!d) {
    snprintf(g_error, sizeof g_error, "This folder cannot be opened.");
    return;
  }
  struct dirent *e;
  while ((e = readdir(d))) {
    if (e->d_name[0] == '.') continue;
    char        path[600];
    struct stat st;
    if (snprintf(path, sizeof path, "%s%s%s", dir, strcmp(dir, "/") ? "/" : "", e->d_name) >=
        (int)sizeof path)
      continue;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) add_entry(&cap, path, e->d_name);
  }
  closedir(d);
  qsort(g_list, (size_t)g_count, sizeof(Folder), cmp_folder);
}

static void start_load(void) {
  if (g_thread) SDL_WaitThread(g_thread, NULL);
  g_thread = NULL;
  clear_list();
  g_error[0] = 0;
  if (g_local) {
    load_local();
    return;
  }
  g_loading = true;
  g_thread  = SDL_CreateThread(load_thread, "picker", NULL);
}

void picker_open(bool local) {
  if (g_loading) return;
  for (int i = 0; i < g_depth; i++) free(g_stack[i].name);
  g_local          = local;
  g_depth          = 1;
  g_stack[0].id[0] = 0;
  g_stack[0].name  = strdup(local ? "This device" : "My Drive");
  start_load();
}

bool picker_is_local(void) {
  return g_local;
}

void picker_close(void) {
  if (g_thread) SDL_WaitThread(g_thread, NULL);
  g_thread = NULL;
}

bool        picker_loading(void) { return g_loading; }
const char *picker_error(void)   { return g_error; }
int         picker_count(void)   { return g_loading ? 0 : g_count; }

const char *picker_name(int i) {
  return !g_loading && i >= 0 && i < g_count ? g_list[i].name : "";
}

void picker_enter(int i) {
  if (g_loading || i < 0 || i >= g_count || g_depth >= MAX_DEPTH) return;
  snprintf(g_stack[g_depth].id, sizeof g_stack[g_depth].id, "%s", g_list[i].id);
  g_stack[g_depth].name = strdup(g_list[i].name);
  g_depth++;
  start_load();
}

bool picker_up(void) {
  if (g_loading || g_depth <= 1) return false;
  g_depth--;
  free(g_stack[g_depth].name);
  g_stack[g_depth].name = NULL;
  start_load();
  return true;
}

void picker_retry(void) {
  if (!g_loading && g_depth > 0) start_load();
}

/* "" at the top, meaning the whole Drive. */
const char *picker_current_id(void) {
  return g_depth > 1 ? g_stack[g_depth - 1].id : "";
}

void picker_path(char *out, size_t n) {
  out[0] = 0;
  if (g_local && g_depth > 1) {
    snprintf(out, n, "%s", g_stack[g_depth - 1].id);
    return;
  }
  for (int i = 0; i < g_depth; i++) {
    size_t used = strlen(out);
    snprintf(out + used, n - used, "%s%s", i ? " / " : "", g_stack[i].name);
  }
}
