/* DriveTunes - a Google Drive music player for jailbroken PS5s (and Linux). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define APP_NAME "DriveTunes"

/* ---------------------------------------------------------------- util.c */

typedef struct {
  char assets_dir[512];     /* read-only: fonts, CA bundle */
  char data_dir[512];       /* writable: token, library index, music */
  char client_id[256];      /* Google OAuth "Web application" client */
  char client_secret[128];
  char redirect_uri[256];   /* hosted redirect page, or http://localhost:PORT/cb */
  char root_folder[256];    /* optional: only sync this Drive folder path */
  char host[64];            /* optional: override the LAN address in the QR */
  int  port;                /* sign-in server port (default 8765) */
} Config;

extern Config g_cfg;

bool  config_load(const char *path);
void  log_open(void);
void  log_msg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
char *read_file(const char *path, size_t *len);          /* malloc'd, NUL-terminated */
bool  write_file(const char *path, const char *data);
void  data_path(char *out, size_t n, const char *name);  /* <data_dir>/<name> */
void  make_dir(const char *path);
const char *file_ext(const char *name);                  /* "mp3", "flac" or "" */

/* Choices made on screen, kept in <data>/settings.json. */
typedef struct {
  bool chosen;          /* a music folder (or the whole Drive) has been picked */
  char root_id[64];     /* Drive folder id; "" = the whole Drive */
  char root_path[512];  /* for display, e.g. "My Drive / Music" */
} Settings;

extern Settings g_settings;

void settings_load(void);
bool settings_save(void);

/* ---------------------------------------------------------------- http.c */

typedef struct {
  char  *data;
  size_t len;
} Buf;

void  http_init(void);
long  http_get(const char *url, const char *bearer, Buf *out);
long  http_post_form(const char *url, const char *body, Buf *out);
long  http_download(const char *url, const char *bearer, const char *path,
                    volatile int64_t *progress, volatile bool *cancel);
char *http_escape(const char *s);                        /* malloc'd */
void  url_decode(char *s);                               /* in place */

/* ---------------------------------------------------------------- auth.c */

typedef enum { AUTH_NONE, AUTH_WAITING, AUTH_OK, AUTH_ERROR } AuthState;

bool        auth_load(void);          /* true when a refresh token is stored */
bool        auth_start_signin(void);  /* start the LAN sign-in server */
void        auth_stop(void);
AuthState   auth_state(void);
const char *auth_signin_url(void);    /* what the QR code points at */
const char *auth_error(void);
bool        auth_access_token(char *out, size_t n, bool force_refresh);
void        auth_signout(void);

/* ------------------------------------------------------------- library.c */

typedef struct {
  char    id[64];   /* Drive file id */
  char   *name;     /* file name, e.g. "01 Song.flac" */
  char   *dir;      /* Drive folder path, e.g. "Artist/Album" ("" = top) */
  int64_t size;
} Track;

typedef struct {
  Track *tracks;
  int    count, cap;
} Library;

Library *lib_new(void);
void     lib_free(Library *lib);
void     lib_add(Library *lib, const char *id, const char *name,
                 const char *dir, int64_t size);
void     lib_sort(Library *lib);
Library *lib_clone(const Library *lib);
bool     lib_save(const Library *lib);
Library *lib_load(void);
void     track_path(const Track *t, char *out, size_t n);
bool     track_is_local(const Track *t);

/* ---------------------------------------------------------------- sync.c */

enum { SYNC_IDLE, SYNC_LISTING, SYNC_DOWNLOADING, SYNC_DONE, SYNC_ERROR };

typedef struct {
  volatile int     phase;
  volatile int     total, done, failed;      /* files to download */
  volatile int64_t bytes_total, bytes_done;
  volatile int     listed;                   /* tracks found so far */
  volatile bool    cancel;
  char             error[256];
} SyncStatus;

extern SyncStatus g_sync;

long     drive_get(const char *url, Buf *out);  /* authorised GET, retries once on 401 */
void     sync_start(void);          /* no-op while a sync is running */
bool     sync_running(void);
void     sync_stop(void);           /* cancel and join */
Library *sync_take_library(void);   /* new index from the last listing, or NULL */

/* -------------------------------------------------------------- picker.c */

void        picker_open(void);       /* start at the top of My Drive */
void        picker_close(void);
bool        picker_loading(void);
const char *picker_error(void);
int         picker_count(void);
const char *picker_name(int i);
void        picker_enter(int i);
bool        picker_up(void);         /* false when already at the top */
void        picker_retry(void);
const char *picker_current_id(void); /* "" at the top */
void        picker_path(char *out, size_t n);

/* -------------------------------------------------------------- player.c */

typedef struct {
  bool   active, paused;
  int    index, count;
  char   title[256];
  double pos, dur;   /* seconds */
} PlayerInfo;

bool player_init(void);
void player_shutdown(void);
void player_set_queue(char **paths, char **titles, int count, int start);
void player_toggle_pause(void);
void player_next(void);
void player_prev(void);
void player_seek_rel(double seconds);
void player_info(PlayerInfo *info);
