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

static void track_free(Track *t) {
  free(t->name);
  free(t->dir);
  free(t->path);
  free(t->title);
  free(t->artist);
  free(t->album);
}

void lib_free(Library *lib) {
  if (!lib) return;
  for (int i = 0; i < lib->count; i++) track_free(&lib->tracks[i]);
  free(lib->tracks);
  free(lib);
}

/* The file name without its extension: the title of an untagged track. */
static char *name_title(const char *name) {
  char *t   = strdup(name);
  char *dot = strrchr(t, '.');
  if (dot && dot != t) *dot = 0;
  return t;
}

Track *lib_add(Library *lib, const char *id, const char *name, const char *dir,
               const char *path, int64_t size) {
  if (lib->count == lib->cap) {
    lib->cap    = lib->cap ? lib->cap * 2 : 256;
    lib->tracks = realloc(lib->tracks, (size_t)lib->cap * sizeof(Track));
  }
  Track *t = &lib->tracks[lib->count++];
  memset(t, 0, sizeof *t);
  snprintf(t->id, sizeof t->id, "%s", id);
  t->name = strdup(name);
  t->dir  = strdup(dir);
  t->size = size;
  if (path) {
    t->path = strdup(path);
  } else {
    char p[700];
    snprintf(p, sizeof p, "%s/music/%s.%s", g_cfg.data_dir, id, file_ext(name));
    t->path = strdup(p);
  }
  t->title  = name_title(name);
  t->artist = strdup("unknown artist");
  t->album  = strdup("unknown album");
  return t;
}

static void set_str(char **dst, const char *value) {
  if (!value || !*value) return;
  free(*dst);
  *dst = strdup(value);
}

void track_set_tags(Track *t, const Tags *tags) {
  set_str(&t->title, tags->title);
  set_str(&t->artist, tags->artist);
  set_str(&t->album, tags->album);
  t->track_no = tags->track;
  t->disc_no  = tags->disc;
  t->scanned  = true;
}

void track_scan(Track *t) {
  Tags tags;
  tags_read(t->path, &tags); /* on failure the tags are empty and the fallbacks stay */
  track_set_tags(t, &tags);
}

static int cmp_id(const void *a, const void *b) {
  return strcmp(((const Track *)a)->id, ((const Track *)b)->id);
}

void lib_sort_by_id(Library *lib) {
  qsort(lib->tracks, (size_t)lib->count, sizeof(Track), cmp_id);
}

const Track *lib_find(const Library *lib, const char *id) {
  Track key;
  snprintf(key.id, sizeof key.id, "%s", id);
  return bsearch(&key, lib->tracks, (size_t)lib->count, sizeof(Track), cmp_id);
}

static void copy_meta(Track *dst, const Track *src) {
  set_str(&dst->title, src->title);
  set_str(&dst->artist, src->artist);
  set_str(&dst->album, src->album);
  dst->track_no = src->track_no;
  dst->disc_no  = src->disc_no;
  dst->scanned  = src->scanned;
}

Library *lib_clone(const Library *lib) {
  Library *c = lib_new();
  for (int i = 0; i < lib->count; i++) {
    const Track *t = &lib->tracks[i];
    copy_meta(lib_add(c, t->id, t->name, t->dir, t->path, t->size), t);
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
    cJSON_AddStringToObject(o, "path", t->path);
    cJSON_AddNumberToObject(o, "size", (double)t->size);
    if (t->scanned) {
      cJSON_AddStringToObject(o, "title", t->title);
      cJSON_AddStringToObject(o, "artist", t->artist);
      cJSON_AddStringToObject(o, "album", t->album);
      cJSON_AddNumberToObject(o, "track", t->track_no);
      cJSON_AddNumberToObject(o, "disc", t->disc_no);
    }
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

static const char *jstr(const cJSON *o, const char *key) {
  const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
  return cJSON_IsString(v) ? v->valuestring : NULL;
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
    const char  *id = jstr(o, "id"), *name = jstr(o, "name"), *dir = jstr(o, "dir");
    const cJSON *size = cJSON_GetObjectItemCaseSensitive(o, "size");
    if (!id || !name || !dir) continue;
    Track *t = lib_add(lib, id, name, dir, jstr(o, "path"),
                       cJSON_IsNumber(size) ? (int64_t)size->valuedouble : 0);
    if (jstr(o, "title")) {
      const cJSON *tr = cJSON_GetObjectItemCaseSensitive(o, "track");
      const cJSON *ds = cJSON_GetObjectItemCaseSensitive(o, "disc");
      set_str(&t->title, jstr(o, "title"));
      set_str(&t->artist, jstr(o, "artist"));
      set_str(&t->album, jstr(o, "album"));
      t->track_no = cJSON_IsNumber(tr) ? tr->valueint : 0;
      t->disc_no  = cJSON_IsNumber(ds) ? ds->valueint : 0;
      t->scanned  = true;
    }
  }
  cJSON_Delete(root);
  return lib;
}

bool track_is_local(const Track *t) {
  struct stat st;
  return stat(t->path, &st) == 0 && (t->size <= 0 || st.st_size == t->size);
}
