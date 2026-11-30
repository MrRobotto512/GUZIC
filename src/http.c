#include "app.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <curl/curl.h>

static char g_ca_path[600];

#ifdef DT_APP
/*
 * Inside a PS5 app OpenSSL may find no source of randomness (it looks for
 * getentropy, a sysctl and /dev/urandom, which an app's sandbox may not
 * offer), and then every HTTPS request fails before it starts. When that
 * happens OpenSSL is pointed at the console's own secure random generator.
 */
#include <openssl/err.h>
#include <openssl/rand.h>

extern int sceRandomGetRandomNumber(void *buf, size_t len) __attribute__((weak));

static int sys_rand_bytes(unsigned char *buf, int num) {
  while (num > 0) {
    int k = num > 64 ? 64 : num; /* the system call gives at most 64 bytes */
    if (sceRandomGetRandomNumber(buf, (size_t)k) != 0) return 0;
    buf += k;
    num -= k;
  }
  return 1;
}
static int  sys_rand_seed(const void *b, int n) { (void)b, (void)n; return 1; }
static int  sys_rand_add(const void *b, int n, double e) { (void)b, (void)n, (void)e; return 1; }
static int  sys_rand_status(void) { return 1; }
static void sys_rand_cleanup(void) {}

static void fix_randomness(void) {
  static const RAND_METHOD method = {sys_rand_seed, sys_rand_bytes, sys_rand_cleanup,
                                     sys_rand_add,  sys_rand_bytes, sys_rand_status};
  if (RAND_status() == 1) {
    log_msg("net: openssl has its own randomness");
    return;
  }
  ERR_clear_error();
  unsigned char probe[16];
  if (!sceRandomGetRandomNumber || !sys_rand_bytes(probe, sizeof probe)) {
    log_msg("net: openssl has no randomness and the console's generator is not available");
    return;
  }
  int set = RAND_set_rand_method(&method);
  log_msg("net: openssl had no randomness; using the console's generator (set=%d, status=%d)", set,
          RAND_status());
}

bool http_random(unsigned char *out, size_t n) {
  return RAND_bytes(out, (int)n) == 1;
}
#else
bool http_random(unsigned char *out, size_t n) {
  FILE *f  = fopen("/dev/urandom", "rb");
  bool  ok = f && fread(out, 1, n, f) == n;
  if (f) fclose(f);
  return ok;
}
#endif

void http_init(void) {
  CURLcode rc = curl_global_init(CURL_GLOBAL_DEFAULT);
  log_msg("net: %s (init %d)", curl_version(), (int)rc);
#ifdef DT_APP
  fix_randomness();
#endif
  snprintf(g_ca_path, sizeof g_ca_path, "%s/cacert.pem", g_cfg.assets_dir);
}

static size_t write_buf(char *p, size_t size, size_t n, void *user) {
  Buf   *b = user;
  size_t k = size * n;
  char  *d = realloc(b->data, b->len + k + 1);
  if (!d) return 0;
  b->data = d;
  memcpy(d + b->len, p, k);
  b->len += k;
  d[b->len] = 0;
  return k;
}

static CURL *make(const char *url, const char *bearer, struct curl_slist **hdrs) {
  CURL *c = curl_easy_init();
  if (!c) return NULL;
  curl_easy_setopt(c, CURLOPT_URL, url);
  curl_easy_setopt(c, CURLOPT_CAINFO, g_ca_path);
  curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
  curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L);
  curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
  curl_easy_setopt(c, CURLOPT_USERAGENT, APP_NAME "/" APP_VERSION);
  char *detail = calloc(1, CURL_ERROR_SIZE); /* curl's own words when a request fails */
  curl_easy_setopt(c, CURLOPT_ERRORBUFFER, detail);
  curl_easy_setopt(c, CURLOPT_PRIVATE, detail);
  *hdrs = NULL;
  if (bearer && *bearer) {
    char h[2300];
    snprintf(h, sizeof h, "Authorization: Bearer %s", bearer);
    *hdrs = curl_slist_append(*hdrs, h);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, *hdrs);
  }
  return c;
}

/* Returns the HTTP status, or -1 when the request never completed. */
static long finish(CURL *c, struct curl_slist *hdrs, const char *what) {
  long     code   = -1;
  char    *detail = NULL;
  CURLcode rc     = curl_easy_perform(c);
  curl_easy_getinfo(c, CURLINFO_PRIVATE, &detail);
  if (rc == CURLE_OK)
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
  else if (rc != CURLE_ABORTED_BY_CALLBACK)
    log_msg("http: %s failed: %s (%d) %s", what, curl_easy_strerror(rc), (int)rc,
            detail && *detail ? detail : "");
  free(detail);
  curl_slist_free_all(hdrs);
  curl_easy_cleanup(c);
  return code;
}

long http_get(const char *url, const char *bearer, Buf *out) {
  struct curl_slist *hdrs;
  CURL              *c = make(url, bearer, &hdrs);
  if (!c) return -1;
  out->data = NULL;
  out->len  = 0;
  curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, write_buf);
  curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
  curl_easy_setopt(c, CURLOPT_TIMEOUT, 120L);
  return finish(c, hdrs, "GET");
}

long http_post_form(const char *url, const char *body, Buf *out) {
  struct curl_slist *hdrs;
  CURL              *c = make(url, NULL, &hdrs);
  if (!c) return -1;
  out->data = NULL;
  out->len  = 0;
  curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);
  curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, write_buf);
  curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
  curl_easy_setopt(c, CURLOPT_TIMEOUT, 60L);
  return finish(c, hdrs, "POST");
}

typedef struct {
  FILE             *f;
  volatile int64_t *progress;
  volatile bool    *cancel;
} Download;

static size_t write_dl(char *p, size_t size, size_t n, void *user) {
  Download *d = user;
  size_t    k = fwrite(p, 1, size * n, d->f);
  if (d->progress) *d->progress += (int64_t)k;
  return k;
}

static int xfer_cb(void *user, curl_off_t dt, curl_off_t dn, curl_off_t ut, curl_off_t un) {
  (void)dt, (void)dn, (void)ut, (void)un;
  Download *d = user;
  return d->cancel && *d->cancel;
}

long http_download(const char *url, const char *bearer, const char *path,
                   volatile int64_t *progress, volatile bool *cancel) {
  Download d = {fopen(path, "wb"), progress, cancel};
  if (!d.f) {
    log_msg("http: cannot create %s", path);
    return -1;
  }
  struct curl_slist *hdrs;
  CURL              *c = make(url, bearer, &hdrs);
  if (!c) {
    fclose(d.f);
    return -1;
  }
  int64_t start = progress ? *progress : 0;
  curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, write_dl);
  curl_easy_setopt(c, CURLOPT_WRITEDATA, &d);
  curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, xfer_cb);
  curl_easy_setopt(c, CURLOPT_XFERINFODATA, &d);
  curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
  long code = finish(c, hdrs, "download");
  if (fclose(d.f) != 0) code = -1;
  if (code != 200) {
    remove(path);
    if (progress) *progress = start; /* don't count a failed file's bytes */
  }
  return code;
}

char *http_escape(const char *s) {
  char *e = curl_easy_escape(NULL, s, 0);
  char *r = e ? strdup(e) : strdup("");
  curl_free(e);
  return r;
}

void url_decode(char *s) {
  char *o = s;
  for (; *s; s++) {
    if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
      char hex[3] = {s[1], s[2], 0};
      *o++ = (char)strtol(hex, NULL, 16);
      s += 2;
    } else if (*s == '+') {
      *o++ = ' ';
    } else {
      *o++ = *s;
    }
  }
  *o = 0;
}
