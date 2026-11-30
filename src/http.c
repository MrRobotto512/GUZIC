/*
 * HTTPS requests through libcurl.
 *
 * Inside a PS5 app curl cannot start the helper thread it uses to look up
 * host names ("getaddrinfo() thread failed to start"), so every request
 * failed before it began. Host names are therefore looked up here, on the
 * calling thread, and handed to curl ready-made (CURLOPT_RESOLVE). Redirects
 * are followed here too, one request per hop, so each new host gets the same
 * treatment.
 */
#include "app.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <curl/curl.h>

#define MAX_HOPS 6

static char g_ca_path[600];

#ifdef DT_APP
/* Should OpenSSL find no source of randomness inside the app's sandbox, it
 * is pointed at the console's own secure generator. */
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
  if (RAND_status() == 1) return;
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

/* ------------------------------------------------------------ name lookups */

typedef struct {
  char   host[128], ip[48];
  time_t when;
} DnsEntry;

static DnsEntry        g_dns[16];
static pthread_mutex_t g_dns_lock = PTHREAD_MUTEX_INITIALIZER;

/* Looks up an IPv4 address for `host`, remembering answers for ten minutes. */
static bool lookup(const char *host, char *ip, size_t n) {
  time_t now = time(NULL);
  pthread_mutex_lock(&g_dns_lock);
  for (int i = 0; i < 16; i++)
    if (!strcmp(g_dns[i].host, host) && now - g_dns[i].when < 600) {
      snprintf(ip, n, "%s", g_dns[i].ip);
      pthread_mutex_unlock(&g_dns_lock);
      return true;
    }
  pthread_mutex_unlock(&g_dns_lock);

  struct addrinfo hints = {0}, *res = NULL;
  hints.ai_family   = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  int rc = getaddrinfo(host, NULL, &hints, &res);
  if (rc != 0 || !res) {
    log_msg("net: cannot look up %s: %s", host, rc ? gai_strerror(rc) : "no address");
    if (res) freeaddrinfo(res);
    return false;
  }
  const struct sockaddr_in *sa = (const struct sockaddr_in *)res->ai_addr;
  bool ok = inet_ntop(AF_INET, &sa->sin_addr, ip, (socklen_t)n) != NULL;
  freeaddrinfo(res);
  if (!ok) return false;

  pthread_mutex_lock(&g_dns_lock);
  DnsEntry *slot = &g_dns[0];
  for (int i = 0; i < 16; i++)
    if (g_dns[i].when < slot->when) slot = &g_dns[i];
  snprintf(slot->host, sizeof slot->host, "%s", host);
  snprintf(slot->ip, sizeof slot->ip, "%s", ip);
  slot->when = now;
  pthread_mutex_unlock(&g_dns_lock);
  return true;
}

/* Builds the "host:port:address" entry curl wants for `url`. */
static struct curl_slist *resolve_for(const char *url) {
  struct curl_slist *list = NULL;
  CURLU             *u    = curl_url();
  char              *host = NULL, *port = NULL;
  if (u && curl_url_set(u, CURLUPART_URL, url, 0) == CURLUE_OK &&
      curl_url_get(u, CURLUPART_HOST, &host, 0) == CURLUE_OK &&
      curl_url_get(u, CURLUPART_PORT, &port, CURLU_DEFAULT_PORT) == CURLUE_OK) {
    char ip[48], entry[256];
    struct in_addr literal;
    if (inet_pton(AF_INET, host, &literal) != 1 && lookup(host, ip, sizeof ip)) {
      snprintf(entry, sizeof entry, "%s:%s:%s", host, port, ip);
      list = curl_slist_append(NULL, entry);
    }
  }
  curl_free(host);
  curl_free(port);
  curl_url_cleanup(u);
  return list;
}

/* ---------------------------------------------------------------- requests */

typedef size_t (*BodyFn)(const char *data, size_t len, void *user);

typedef struct {
  const char    *what, *bearer, *post;
  BodyFn         body;
  void          *user;
  long           timeout;
  volatile bool *cancel;
} Request;

typedef struct {
  CURL          *c;
  const Request *r;
} Hop;

static size_t on_body(char *p, size_t size, size_t n, void *user) {
  Hop *h    = user;
  long code = 0;
  curl_easy_getinfo(h->c, CURLINFO_RESPONSE_CODE, &code);
  if (code >= 300 && code < 400) return size * n; /* a redirect's own page is not the answer */
  return h->r->body(p, size * n, h->r->user);
}

static int on_progress(void *user, curl_off_t dt, curl_off_t dn, curl_off_t ut, curl_off_t un) {
  (void)dt, (void)dn, (void)ut, (void)un;
  const Request *r = user;
  return r->cancel && *r->cancel;
}

/* Runs the request, following redirects. Returns the HTTP status, or -1 when
   the request never completed. */
static long request(const char *first_url, const Request *r) {
  char url[2048];
  snprintf(url, sizeof url, "%s", first_url);

  for (int hop = 0; hop < MAX_HOPS; hop++) {
    CURL *c = curl_easy_init();
    if (!c) return -1;
    char               detail[CURL_ERROR_SIZE] = "";
    Hop                h       = {c, r};
    struct curl_slist *resolve = resolve_for(url), *hdrs = NULL;

    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_CAINFO, g_ca_path);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, APP_NAME "/" APP_VERSION);
    curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "https,http");
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, detail);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &h);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, (void *)r);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    if (r->timeout) curl_easy_setopt(c, CURLOPT_TIMEOUT, r->timeout);
    if (resolve) curl_easy_setopt(c, CURLOPT_RESOLVE, resolve);
    /* the sign-in token and the form are for the first host only */
    if (hop == 0 && r->bearer && *r->bearer) {
      char line[2300];
      snprintf(line, sizeof line, "Authorization: Bearer %s", r->bearer);
      hdrs = curl_slist_append(hdrs, line);
      curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
    }
    if (hop == 0 && r->post) curl_easy_setopt(c, CURLOPT_POSTFIELDS, r->post);

    long     code = -1;
    char    *next = NULL;
    bool     more = false;
    CURLcode rc   = curl_easy_perform(c);
    if (rc == CURLE_OK) {
      curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
      if (code >= 300 && code < 400 && curl_easy_getinfo(c, CURLINFO_REDIRECT_URL, &next) == CURLE_OK &&
          next && strlen(next) < sizeof url) {
        snprintf(url, sizeof url, "%s", next);
        more = true;
      }
    } else if (rc != CURLE_ABORTED_BY_CALLBACK) {
      log_msg("http: %s failed: %s (%d) %s", r->what, curl_easy_strerror(rc), (int)rc, detail);
    }
    curl_slist_free_all(hdrs);
    curl_slist_free_all(resolve);
    curl_easy_cleanup(c);
    if (!more) return code;
  }
  log_msg("http: %s gave up after %d redirects", r->what, MAX_HOPS);
  return -1;
}

static size_t to_buf(const char *p, size_t len, void *user) {
  Buf  *b = user;
  char *d = realloc(b->data, b->len + len + 1);
  if (!d) return 0;
  b->data = d;
  memcpy(d + b->len, p, len);
  b->len += len;
  d[b->len] = 0;
  return len;
}

long http_get(const char *url, const char *bearer, Buf *out) {
  out->data = NULL;
  out->len  = 0;
  Request r = {.what = "GET", .bearer = bearer, .body = to_buf, .user = out, .timeout = 120};
  return request(url, &r);
}

long http_post_form(const char *url, const char *body, Buf *out) {
  out->data = NULL;
  out->len  = 0;
  Request r = {.what = "POST", .post = body, .body = to_buf, .user = out, .timeout = 60};
  return request(url, &r);
}

typedef struct {
  FILE             *f;
  volatile int64_t *progress;
} Download;

static size_t to_file(const char *p, size_t len, void *user) {
  Download *d = user;
  size_t    k = fwrite(p, 1, len, d->f);
  if (d->progress) *d->progress += (int64_t)k;
  return k;
}

long http_download(const char *url, const char *bearer, const char *path,
                   volatile int64_t *progress, volatile bool *cancel) {
  Download d = {fopen(path, "wb"), progress};
  if (!d.f) {
    log_msg("http: cannot create %s", path);
    return -1;
  }
  int64_t start = progress ? *progress : 0;
  Request r = {.what = "download", .bearer = bearer, .body = to_file, .user = &d, .cancel = cancel};
  long    code = request(url, &r);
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
