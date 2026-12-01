/* GuZic - a music player for jailbroken PS5s (and Linux) that plays a library
 * mirrored from Google Drive or read from a local folder. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gx.h" /* drawing through the graphics chip; also brings in SDL */

#define APP_NAME    "GuZic"
#define APP_VERSION "0.9.2"

/* ---------------------------------------------------------------- util.c */

typedef struct {
  char assets_dir[512];     /* read-only: fonts, CA bundle */
  char data_dir[512];       /* writable: token, library index, music, art */
  char client_id[256];      /* Google OAuth "Web application" client */
  char client_secret[128];
  char redirect_uri[256];   /* hosted redirect page, or http://localhost:PORT/cb */
  char root_folder[256];    /* optional: only sync this Drive folder path */
  char host[64];            /* optional: override the LAN address in the QR */
  int  port;                /* sign-in server port (default 8765) */
} Config;

extern Config g_cfg;

enum { SOURCE_DRIVE, SOURCE_LOCAL };
#define EQ_BANDS 10
enum { VIZ_ZUNE, VIZ_SPECTRUM, VIZ_SCOPE, VIZ_FIRE, VIZ_WARP, VIZ_RADIAL, VIZ_LYRICS, VIZ_MILK, VIZ_RIBBON, VIZ_NEBULA,
       VIZ_EARTH, VIZ_COUNT };

/* Choices made on screen, kept in <data>/settings.json. */
typedef struct {
  int  source;           /* SOURCE_DRIVE or SOURCE_LOCAL */
  bool chosen;           /* a Drive folder (or the whole Drive) has been picked */
  char root_id[64];      /* Drive folder id; "" = the whole Drive */
  char root_path[512];   /* for display, e.g. "My Drive / Music" */
  char local_path[512];  /* music folder on this device; "" = not picked */
  int  visualizer;       /* VIZ_* */
  bool viz_full;         /* the visualizer fills the screen */
  bool online_lyrics;    /* may ask lrclib.net for lyrics (sends title, artist, album) */
  int  theme;            /* index into the UI's theme table */
  int  volume;           /* 0..100 */
  int  eq_preset;        /* index into the UI's equalizer presets; the last is "custom" */
  int  eq[EQ_BANDS];     /* the custom equalizer, in dB, -12..12 */
} Settings;

extern Settings g_settings;

bool  config_load(const char *path);
void  settings_load(void);
bool  settings_save(void);
bool  source_ready(void);  /* the current source has a folder picked */
void  log_open(void);
void  log_msg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
char *read_file(const char *path, size_t *len);          /* malloc'd, NUL-terminated */
bool  write_file(const char *path, const char *data);
void  data_path(char *out, size_t n, const char *name);  /* <data_dir>/<name> */
void  make_dir(const char *path);
const char *file_ext(const char *name);                  /* "mp3", "flac" or "" */
uint64_t hash_str(const char *s);                        /* FNV-1a */

#ifdef DT_APP
/* In a PS5 app the C library's opendir is refused, and the system wants a
   large buffer when a folder is read. util.c reads folders in a way that
   works; these names send every opendir/readdir/closedir in the app to it. */
#include <dirent.h>
typedef struct XDir XDir;
XDir          *x_opendir(const char *path);
struct dirent *x_readdir(XDir *d);
int            x_closedir(XDir *d);
#define DIR      XDir
#define opendir  x_opendir
#define readdir  x_readdir
#define closedir x_closedir
#endif

/* ---------------------------------------------------------------- http.c */

typedef struct {
  char  *data;
  size_t len;
} Buf;

extern bool g_http_trace;
void  http_init(void);
long  http_get(const char *url, const char *bearer, Buf *out);
long  http_post_form(const char *url, const char *body, Buf *out);
long  http_download(const char *url, const char *bearer, const char *path,
                    volatile int64_t *progress, volatile bool *cancel);
char *http_escape(const char *s);                        /* malloc'd */
bool  http_random(unsigned char *out, size_t n);         /* cryptographically strong bytes */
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

/* ---------------------------------------------------------------- tags.c */

typedef struct {
  char title[256], artist[256], album[256];
  char performer[256]; /* the track's own artist, where artist is the album's */
  int  track, disc;
} Tags;

bool tags_read(const char *path, Tags *out);  /* ID3v2/ID3v1 or FLAC comments */
bool tags_read_art(const char *path, unsigned char **data, size_t *len); /* malloc'd image file */
char *tags_read_lyrics(const char *path);    /* malloc'd text stored in the file, or NULL */

/* ------------------------------------------------------------- library.c */

typedef struct {
  char    id[64];   /* Drive file id, or a hash of the path for local files */
  char   *name;     /* file name, e.g. "01 Song.flac" */
  char   *dir;      /* folder path for display ("" = top) */
  char   *path;     /* where the file is, or will be, on this device */
  int64_t size;
  bool    scanned;  /* tags have been read */
  char   *title, *artist, *album; /* never NULL; fall back to name / "unknown" */
  int     track_no, disc_no;
} Track;

typedef struct {
  Track *tracks;
  int    count, cap;
} Library;

Library *lib_new(void);
void     lib_free(Library *lib);
Track   *lib_add(Library *lib, const char *id, const char *name, const char *dir,
                 const char *path, int64_t size); /* path NULL = Drive download path */
void     track_set_tags(Track *t, const Tags *tags);
void     track_scan(Track *t);                    /* read tags from t->path */
const Track *lib_find(const Library *lib, const char *id); /* needs lib_sort_by_id */
void     lib_sort_by_id(Library *lib);
Library *lib_clone(const Library *lib);
bool     lib_save(const Library *lib);
Library *lib_load(void);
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
Library *sync_take_library(void);   /* a newer library, or NULL */

/* -------------------------------------------------------------- picker.c */

void        picker_open(bool local);  /* Drive folders, or folders on this device */
void        picker_close(void);
bool        picker_is_local(void);
bool        picker_loading(void);
const char *picker_error(void);
int         picker_count(void);
const char *picker_name(int i);
void        picker_enter(int i);
bool        picker_up(void);          /* false when already at the top */
void        picker_retry(void);
const char *picker_current_id(void);  /* Drive id or local path; "" at the top */
void        picker_path(char *out, size_t n);

/* -------------------------------------------------------------- player.c */

typedef struct {
  bool   active, paused;
  int    index, count;
  char   title[256], artist[256], album[256];
  char   path[700];
  double pos, dur;   /* seconds */
} PlayerInfo;

typedef struct {
  const char *path, *title, *artist, *album;
} QueueItem;

bool player_init(void);
void player_shutdown(void);
void player_set_queue(const QueueItem *items, int count, int start); /* copies */
void player_toggle_pause(void);
void player_next(void);
void player_prev(void);
void player_seek_rel(double seconds);
void player_info(PlayerInfo *info);
int  player_tap(float *out, int n);   /* the most recent n mono samples being heard */
void player_set_volume(int percent);  /* 0..100 */
void player_set_eq(const int *db);    /* EQ_BANDS gains in dB, an octave apart from 31 Hz; NULL = off */

/* ----------------------------------------------------------------- viz.c */

#define VIZ_BANDS 40

void viz_update(void);                /* call once per frame */
const float *viz_bands(void);         /* VIZ_BANDS levels, 0..1 */
const float *viz_peaks(void);         /* falling peak caps, 0..1 */
const float *viz_wave(int *count);    /* recent waveform, -1..1 */

/* ---------------------------------------------------------------- warp.c */

const uint32_t *warp_render(int w, int h, const unsigned char a[3], const unsigned char b[3]);
const char     *warp_preset_name(void);
void            warp_next_preset(void);

/* ---------------------------------------------------------------- milk.c */

/* Draws a frame of the current MilkDrop preset; aspect = height / width of
   where it will be shown. NULL when there is nothing to show. */
const uint32_t *milk_render(float aspect, int *w, int *h);
void            milk_use_gl(bool on);      /* draw on the graphics chip from now on */
unsigned        milk_gl_texture(void);     /* then: the finished frame, as an OpenGL texture */
const char     *milk_preset_name(void);
void            milk_next_preset(void);
bool            milk_keep(int set);        /* stay on this preset: 0/1 to set, -1 to switch; gives the state */
bool            milk_kept(void);
int             milk_preset_count(void);
bool            milk_load_named(const char *name_or_path);
void            milk_set_frame_time(double seconds);
void            milk_benchmark(int presets, int frames); /* results go to the log */
int             milk_check_dir(const char *dir);         /* results go to the log */
void            milk_shutdown(void);

/* ------------------------------------------------------------- glbench.c */

void gl_benchmark(int screen_w, int screen_h); /* times OpenGL work; results go to the log */

/* --------------------------------------------------------------- vizgl.c */

/* Shader visualizers: 0 ribbon, 1 nebula, 2 earth. a, b: the theme's colours. */
bool vizgl_draw(int which, const SDL_Rect *where, const unsigned char a[3], const unsigned char b[3]);

/* -------------------------------------------------------------- lyrics.c */

enum { LYRICS_NONE, LYRICS_LOADING, LYRICS_READY, LYRICS_MISSING };

typedef struct {
  double t;    /* seconds into the song, or -1 when the lyrics are not timed */
  char  *text;
} LyricLine;

void             lyrics_request(const char *path, const char *title, const char *artist,
                                const char *album, double dur); /* call every frame it is shown */
int              lyrics_state(void);
int              lyrics_count(void);
const LyricLine *lyrics_line(int i);
bool             lyrics_synced(void);
const char      *lyrics_source(void);
void             lyrics_shutdown(void);

/* -------------------------------------------------------------- update.c */

enum { UPDATE_IDLE, UPDATE_CHECKING, UPDATE_CURRENT, UPDATE_AVAILABLE, UPDATE_DOWNLOADING,
       UPDATE_INSTALLED, UPDATE_ERROR };

void        update_check(void);     /* ask GitHub for the latest release */
void        update_activate(void);  /* check, or install what the check found */
int         update_state(void);
const char *update_text(void);      /* one line for the settings screen */
void        update_shutdown(void);

/* ----------------------------------------------------------------- art.c */

void         art_init(SDL_Renderer *ren);
SDL_Texture *art_get(const char *key, const char *track_path); /* NULL until loaded */
void                art_pump(void);        /* main thread, once per frame */
void                art_clear_cache(void); /* forget everything, on disk too */
void                art_shutdown(void);
