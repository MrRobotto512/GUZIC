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
#include <unistd.h>

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>

#include <curl/curl.h>

#define MAX_HOPS 6

static char g_ca_path[600];

bool g_http_trace; /* log curl's connection details (set while diagnosing) */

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
  char   host[128], ip[64];
  time_t when;
} DnsEntry;

static DnsEntry        g_dns[16];
static pthread_mutex_t g_dns_lock = PTHREAD_MUTEX_INITIALIZER;

/* Asks a public DNS server for a host's IPv4 address directly, over UDP.
   Used when the system's own lookup fails or answers 0.0.0.0, which the
   console's does for some names (Google's among them). */
static bool dns_query(const char *server, const char *host, char *ip, size_t n) {
  unsigned char q[300], a[1500];
  size_t        len = 12;
  memset(q, 0, 12);
  q[0] = (unsigned char)(rand() & 0xff);
  q[1] = (unsigned char)(rand() & 0xff);
  q[2] = 1; /* recursion desired */
  q[5] = 1; /* one question */
  for (const char *label = host; *label;) {
    size_t k = strcspn(label, ".");
    if (k == 0 || k > 63 || len + k + 6 > sizeof q) return false;
    q[len++] = (unsigned char)k;
    memcpy(q + len, label, k);
    len += k;
    label += k + (label[k] == '.');
  }
  q[len++] = 0;
  q[len++] = 0, q[len++] = 1; /* type A */
  q[len++] = 0, q[len++] = 1; /* class IN */

  int s = socket(AF_INET, SOCK_DGRAM, 0);
  if (s < 0) return false;
  struct sockaddr_in to = {0};
  to.sin_family = AF_INET;
  to.sin_port   = htons(53);
  inet_pton(AF_INET, server, &to.sin_addr);
  struct timeval tv = {2, 0};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  ssize_t got = -1;
  if (connect(s, (struct sockaddr *)&to, sizeof to) == 0 && send(s, q, len, 0) == (ssize_t)len)
    got = recv(s, a, sizeof a, 0);
  close(s);
  if (got < 12 || a[0] != q[0] || a[1] != q[1] || (a[3] & 0x0f) != 0) return false;

  int    answers = a[6] << 8 | a[7];
  size_t pos     = 12;
  /* skip the question: name, then type and class */
  while (pos < (size_t)got && a[pos]) pos += (a[pos] & 0xc0) == 0xc0 ? 1 : (size_t)a[pos] + 1;
  pos += 5;
  for (int i = 0; i < answers && pos + 12 <= (size_t)got; i++) {
    while (pos < (size_t)got && a[pos] && (a[pos] & 0xc0) != 0xc0) pos += (size_t)a[pos] + 1;
    pos += (pos < (size_t)got && (a[pos] & 0xc0) == 0xc0) ? 2 : 1;
    if (pos + 10 > (size_t)got) break;
    int type = a[pos] << 8 | a[pos + 1], rdlen = a[pos + 8] << 8 | a[pos + 9];
    pos += 10;
    if (pos + (size_t)rdlen > (size_t)got) break;
    if (type == 1 && rdlen == 4 && (a[pos] | a[pos + 1] | a[pos + 2] | a[pos + 3]))
      return inet_ntop(AF_INET, a + pos, ip, (socklen_t)n) != NULL;
    pos += (size_t)rdlen;
  }
  return false;
}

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
  int  rc = getaddrinfo(host, NULL, &hints, &res);
  if (getenv("GUZIC_DNS_DIRECT")) rc = EAI_FAIL; /* developer aid: exercise the fallback */
  bool ok = false;
  /* The console's lookup can list an IPv6 address first even though IPv4 was
     asked for, so go by each entry's own family, and ignore 0.0.0.0. */
  for (const struct addrinfo *ai = rc == 0 ? res : NULL; ai && !ok; ai = ai->ai_next) {
    if (ai->ai_family != AF_INET || !ai->ai_addr) continue;
    const struct sockaddr_in *sa = (const struct sockaddr_in *)ai->ai_addr;
    if (sa->sin_addr.s_addr == 0) continue;
    ok = inet_ntop(AF_INET, &sa->sin_addr, ip, (socklen_t)n) != NULL;
  }
  if (res) freeaddrinfo(res);
  if (!ok) {
    static const char *const servers[] = {"1.1.1.1", "8.8.8.8", "9.9.9.9"};
    for (size_t i = 0; i < sizeof servers / sizeof servers[0] && !ok; i++)
      ok = dns_query(servers[i], host, ip, n);
    log_msg("net: the system lookup for %s gave nothing usable; asking DNS directly %s", host,
            ok ? "worked" : "failed too");
  }
  if (!ok) return false;
  if (g_http_trace) log_msg("net: %s is at %s", host, ip);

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
    char ip[64], entry[256];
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

/* curl's own account of a connection, line by line, for the log. */
static int on_debug(CURL *c, curl_infotype type, char *data, size_t len, void *user) {
  (void)c, (void)user;
  if (type != CURLINFO_TEXT || !g_http_trace) return 0;
  while (len && (data[len - 1] == '\n' || data[len - 1] == '\r')) len--;
  log_msg("curl: %.*s", (int)(len > 300 ? 300 : len), data);
  return 0;
}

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
    curl_easy_setopt(c, CURLOPT_DEBUGFUNCTION, on_debug);
    curl_easy_setopt(c, CURLOPT_VERBOSE, 1L);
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
      long os_err = 0;
      curl_easy_getinfo(c, CURLINFO_OS_ERRNO, &os_err);
      log_msg("http: %s failed: %s (%d) %s [os error %ld]", r->what, curl_easy_strerror(rc), (int)rc,
              detail, os_err);
    }
    /* When curl closes a connection it says goodbye over TLS and waits for
       the server's reply. On the console that wait never ends if the server
       stays quiet (Google's does), so the socket is shut first: the wait then
       ends at once. Each request uses its own connection, so nothing is lost. */
    curl_socket_t sock = CURL_SOCKET_BAD;
    if (curl_easy_getinfo(c, CURLINFO_ACTIVESOCKET, &sock) == CURLE_OK && sock != CURL_SOCKET_BAD)
      shutdown(sock, SHUT_RDWR);
    if (g_http_trace) log_msg("http: %s finished with HTTP %ld; closing", r->what, code);
    curl_slist_free_all(hdrs);
    curl_slist_free_all(resolve);
    curl_easy_cleanup(c);
    if (g_http_trace) log_msg("http: closed");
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
