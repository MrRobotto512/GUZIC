/*
 * Browses the folders of the signed-in Google Drive so the music folder can
 * be chosen with the controller. Each folder's sub-folders are fetched on a
 * worker thread; the UI reads the list only while nothing is loading.
 */
#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#include "cJSON.h"

#define MAX_DEPTH 32

typedef struct {
  char  id[64];
  char *name;
} Folder;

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

static int load_thread(void *arg) {
  (void)arg;
  const char *parent = g_depth > 1 ? g_stack[g_depth - 1].id : "root";
  char        query[256];
  snprintf(query, sizeof query,
           "'%s' in parents and mimeType='application/vnd.google-apps.folder' and trashed=false",
           parent);
  char *q      = http_escape(query);
  char *fields = http_escape("nextPageToken,files(id,name)");
  char  page[512] = "";
  int   cap = 0;

  do {
    char url[2048];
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
      if (g_count == cap) {
        cap    = cap ? cap * 2 : 64;
        g_list = realloc(g_list, (size_t)cap * sizeof(Folder));
      }
      snprintf(g_list[g_count].id, sizeof g_list[g_count].id, "%s", id->valuestring);
      g_list[g_count].name = strdup(name->valuestring);
      g_count++;
    }
    cJSON_Delete(root);
  } while (page[0]);

  free(q);
  free(fields);
  g_loading = false;
  return 0;
}

static void start_load(void) {
  if (g_thread) SDL_WaitThread(g_thread, NULL);
  clear_list();
  g_error[0] = 0;
  g_loading  = true;
  g_thread   = SDL_CreateThread(load_thread, "picker", NULL);
}

void picker_open(void) {
  if (g_loading) return;
  for (int i = 0; i < g_depth; i++) free(g_stack[i].name);
  g_depth         = 1;
  g_stack[0].id[0] = 0;
  g_stack[0].name  = strdup("My Drive");
  start_load();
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
  for (int i = 0; i < g_depth; i++) {
    size_t used = strlen(out);
    snprintf(out + used, n - used, "%s%s", i ? " / " : "", g_stack[i].name);
  }
}
