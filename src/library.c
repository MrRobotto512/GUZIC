#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "cJSON.h"

Library *lib_new(void) {
  return calloc(1, sizeof(Library));
}

void lib_free(Library *lib) {
  if (!lib) return;
  for (int i = 0; i < lib->count; i++) {
    free(lib->tracks[i].name);
    free(lib->tracks[i].dir);
  }
  free(lib->tracks);
  free(lib);
}

void lib_add(Library *lib, const char *id, const char *name, const char *dir, int64_t size) {
  if (lib->count == lib->cap) {
    lib->cap    = lib->cap ? lib->cap * 2 : 256;
    lib->tracks = realloc(lib->tracks, (size_t)lib->cap * sizeof(Track));
  }
  Track *t = &lib->tracks[lib->count++];
  snprintf(t->id, sizeof t->id, "%s", id);
  t->name = strdup(name);
  t->dir  = strdup(dir);
  t->size = size;
}

static int cmp_track(const void *a, const void *b) {
  const Track *x = a, *y = b;
  int          c = strcasecmp(x->dir, y->dir);
  if (!c) c = strcasecmp(x->name, y->name);
  if (!c) c = strcmp(x->id, y->id);
  return c;
}

void lib_sort(Library *lib) {
  qsort(lib->tracks, (size_t)lib->count, sizeof(Track), cmp_track);
}

Library *lib_clone(const Library *lib) {
  Library *c = lib_new();
  for (int i = 0; i < lib->count; i++) {
    const Track *t = &lib->tracks[i];
    lib_add(c, t->id, t->name, t->dir, t->size);
  }
  return c;
}

bool lib_save(const Library *lib) {
  cJSON *root = cJSON_CreateArray();
  for (int i = 0; i < lib->count; i++) {
    const Track *t = &lib->tracks[i];
    cJSON       *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", t->id);
    cJSON_AddStringToObject(o, "name", t->name);
    cJSON_AddStringToObject(o, "dir", t->dir);
    cJSON_AddNumberToObject(o, "size", (double)t->size);
    cJSON_AddItemToArray(root, o);
  }
  char *text = cJSON_PrintUnformatted(root);
  char  path[600];
  data_path(path, sizeof path, "library.json");
  bool ok = text && write_file(path, text);
  free(text);
  cJSON_Delete(root);
  return ok;
}

Library *lib_load(void) {
  char path[600];
  data_path(path, sizeof path, "library.json");
  char *text = read_file(path, NULL);
  if (!text) return NULL;
  cJSON *root = cJSON_Parse(text);
  free(text);
  if (!cJSON_IsArray(root)) {
    cJSON_Delete(root);
    return NULL;
  }
  Library     *lib = lib_new();
  const cJSON *o;
  cJSON_ArrayForEach(o, root) {
    const cJSON *id   = cJSON_GetObjectItemCaseSensitive(o, "id");
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(o, "name");
    const cJSON *dir  = cJSON_GetObjectItemCaseSensitive(o, "dir");
    const cJSON *size = cJSON_GetObjectItemCaseSensitive(o, "size");
    if (cJSON_IsString(id) && cJSON_IsString(name) && cJSON_IsString(dir))
      lib_add(lib, id->valuestring, name->valuestring, dir->valuestring,
              cJSON_IsNumber(size) ? (int64_t)size->valuedouble : 0);
  }
  cJSON_Delete(root);
  lib_sort(lib);
  return lib;
}

void track_path(const Track *t, char *out, size_t n) {
  snprintf(out, n, "%s/music/%s.%s", g_cfg.data_dir, t->id, file_ext(t->name));
}

bool track_is_local(const Track *t) {
  char        path[700];
  struct stat st;
  track_path(t, path, sizeof path);
  return stat(path, &st) == 0 && (t->size <= 0 || st.st_size == t->size);
}
