/*
 * Google sign-in without a keyboard.
 *
 * The app runs a tiny HTTP server on the LAN and shows its address as a QR
 * code. A phone that scans it is redirected to Google's consent screen.
 * Google then redirects to a hosted static page (it refuses to redirect to a
 * LAN address), and that page forwards the one-time code back to this server.
 * The state parameter carries "<ip>:<port>:<nonce>" so the page knows where
 * to forward to, and the nonce proves the reply belongs to this sign-in.
 */
#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>

#include <SDL.h>

#include "cJSON.h"

#define TOKEN_URL "https://oauth2.googleapis.com/token"
#define AUTH_URL  "https://accounts.google.com/o/oauth2/v2/auth"
#define SCOPE     "https://www.googleapis.com/auth/drive.readonly"

static SDL_mutex    *g_lock;
static char          g_refresh[512];
static char          g_access[2048];
static time_t        g_access_expiry;

static volatile int  g_state = AUTH_NONE;
static char          g_error[256];
static char          g_signin_url[128];
static char          g_google_url[1536];
static char          g_nonce[40];
static SDL_Thread   *g_thread;
static volatile bool g_stop;
static int           g_listen = -1;
static bool          g_exchange_failed;

static void lock(void) {
  if (!g_lock) g_lock = SDL_CreateMutex();
  SDL_LockMutex(g_lock);
}

static void unlock(void) {
  SDL_UnlockMutex(g_lock);
}

AuthState   auth_state(void)      { return (AuthState)g_state; }
const char *auth_signin_url(void) { return g_signin_url; }
const char *auth_error(void)      { return g_error; }

static void set_error(const char *msg) {
  snprintf(g_error, sizeof g_error, "%s", msg);
  log_msg("auth: %s", msg);
}

static void token_path(char *out, size_t n) {
  data_path(out, n, "token.json");
}

bool auth_load(void) {
  char path[600];
  token_path(path, sizeof path);
  char *text = read_file(path, NULL);
  if (!text) return false;
  cJSON       *root = cJSON_Parse(text);
  const cJSON *rt   = cJSON_GetObjectItemCaseSensitive(root, "refresh_token");
  bool         ok   = cJSON_IsString(rt) && rt->valuestring[0];
  if (ok) {
    lock();
    snprintf(g_refresh, sizeof g_refresh, "%s", rt->valuestring);
    unlock();
    g_state = AUTH_OK;
  }
  cJSON_Delete(root);
  free(text);
  return ok;
}

void auth_signout(void) {
  char path[600];
  token_path(path, sizeof path);
  remove(path);
  lock();
  g_refresh[0] = g_access[0] = 0;
  g_access_expiry = 0;
  unlock();
  g_state = AUTH_NONE;
}

/* Parses a token endpoint reply. Call with the lock held. */
static bool take_tokens(const Buf *reply, bool want_refresh) {
  cJSON       *root = cJSON_Parse(reply->data ? reply->data : "");
  const cJSON *at   = cJSON_GetObjectItemCaseSensitive(root, "access_token");
  const cJSON *rt   = cJSON_GetObjectItemCaseSensitive(root, "refresh_token");
  const cJSON *ex   = cJSON_GetObjectItemCaseSensitive(root, "expires_in");
  bool         ok   = cJSON_IsString(at) && (!want_refresh || cJSON_IsString(rt));
  if (ok) {
    snprintf(g_access, sizeof g_access, "%s", at->valuestring);
    g_access_expiry = time(NULL) + (cJSON_IsNumber(ex) ? ex->valueint : 3600) - 120;
    if (cJSON_IsString(rt))
      snprintf(g_refresh, sizeof g_refresh, "%s", rt->valuestring);
  } else {
    const cJSON *err = cJSON_GetObjectItemCaseSensitive(root, "error");
    const cJSON *dsc = cJSON_GetObjectItemCaseSensitive(root, "error_description");
    log_msg("auth: token endpoint said: %s (%s)",
            cJSON_IsString(err) ? err->valuestring : "unparseable reply",
            cJSON_IsString(dsc) ? dsc->valuestring : "-");
  }
  cJSON_Delete(root);
  return ok;
}

bool auth_access_token(char *out, size_t n, bool force_refresh) {
  bool ok = false;
  lock();
  if (!g_refresh[0]) {
    unlock();
    return false;
  }
  if (!force_refresh && g_access[0] && time(NULL) < g_access_expiry) {
    ok = true;
  } else {
    char *id = http_escape(g_cfg.client_id), *sec = http_escape(g_cfg.client_secret);
    char *rt = http_escape(g_refresh);
    char  body[2048];
    snprintf(body, sizeof body,
             "grant_type=refresh_token&client_id=%s&client_secret=%s&refresh_token=%s",
             id, sec, rt);
    free(id), free(sec), free(rt);

    Buf  reply;
    long code = http_post_form(TOKEN_URL, body, &reply);
    ok = code == 200 && take_tokens(&reply, false);
    if (!ok) log_msg("auth: token refresh failed (HTTP %ld)", code);
    /* Google answers 400 invalid_grant when access was revoked. */
    if (code == 400 && reply.data && strstr(reply.data, "invalid_grant")) {
      g_refresh[0] = 0;
      g_state      = AUTH_NONE;
    }
    free(reply.data);
  }
  if (ok) snprintf(out, n, "%s", g_access);
  unlock();
  return ok;
}

static bool exchange_code(const char *code) {
  char *id = http_escape(g_cfg.client_id), *sec = http_escape(g_cfg.client_secret);
  char *cd = http_escape(code), *ru = http_escape(g_cfg.redirect_uri);
  char  body[4096];
  snprintf(body, sizeof body,
           "grant_type=authorization_code&client_id=%s&client_secret=%s&code=%s&redirect_uri=%s",
           id, sec, cd, ru);
  free(id), free(sec), free(cd), free(ru);

  Buf  reply;
  long status = http_post_form(TOKEN_URL, body, &reply);
  lock();
  bool ok = status == 200 && take_tokens(&reply, true);
  char refresh[512];
  snprintf(refresh, sizeof refresh, "%s", g_refresh);
  unlock();
  free(reply.data);
  if (!ok) return false;

  cJSON *root = cJSON_CreateObject();
  cJSON_AddStringToObject(root, "refresh_token", refresh);
  char *text = cJSON_PrintUnformatted(root);
  char  path[600];
  token_path(path, sizeof path);
  ok = text && write_file(path, text);
  free(text);
  cJSON_Delete(root);
  if (!ok) log_msg("auth: could not save %s", path);
  return ok;
}

/* ------------------------------------------------------- LAN sign-in server */

static bool local_ip(char *out, size_t n) {
  if (g_cfg.host[0]) {
    snprintf(out, n, "%s", g_cfg.host);
    return true;
  }
  /* A connected UDP socket sends nothing, but reveals the outgoing address. */
  int s = socket(AF_INET, SOCK_DGRAM, 0);
  if (s < 0) return false;
  struct sockaddr_in a = {0};
  a.sin_family = AF_INET;
  a.sin_port   = htons(53);
  inet_pton(AF_INET, "8.8.8.8", &a.sin_addr);
  socklen_t len = sizeof a;
  bool      ok  = connect(s, (struct sockaddr *)&a, sizeof a) == 0 &&
                  getsockname(s, (struct sockaddr *)&a, &len) == 0 &&
                  inet_ntop(AF_INET, &a.sin_addr, out, (socklen_t)n);
  close(s);
  return ok;
}

static void make_nonce(char *out, size_t n) {
  unsigned char raw[16];
  if (!http_random(raw, sizeof raw)) {
    log_msg("auth: no strong randomness for the sign-in code; using a weaker one");
    srand((unsigned)time(NULL) ^ (unsigned)SDL_GetPerformanceCounter());
    for (size_t i = 0; i < sizeof raw; i++) raw[i] = (unsigned char)rand();
  }
  out[0] = 0;
  for (size_t i = 0; i < sizeof raw && i * 2 + 2 < n; i++)
    snprintf(out + i * 2, 3, "%02x", raw[i]);
}

static void reply(int fd, const char *status, const char *extra_headers, const char *body) {
  char head[2048];
  int  n = snprintf(head, sizeof head,
                    "HTTP/1.1 %s\r\nContent-Type: text/html; charset=utf-8\r\n"
                    "Content-Length: %zu\r\nConnection: close\r\n%s\r\n",
                    status, strlen(body), extra_headers);
  if (n > 0 && n < (int)sizeof head && send(fd, head, (size_t)n, 0) >= 0)
    send(fd, body, strlen(body), 0);
}

static void page(int fd, const char *status, const char *title, const char *text) {
  char body[1024];
  snprintf(body, sizeof body,
           "<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>"
           "<title>" APP_NAME "</title>"
           "<body style='font-family:sans-serif;background:#111;color:#eee;text-align:center;"
           "padding:3em 1em'><h1>%s</h1><p>%s</p>",
           title, text);
  reply(fd, status, "", body);
}

/* Copies the value of query parameter `key` out of `query`, URL-decoded. */
static bool query_param(const char *query, const char *key, char *out, size_t n) {
  size_t klen = strlen(key);
  for (const char *p = query; p && *p; p = strchr(p, '&') ? strchr(p, '&') + 1 : NULL) {
    if (!strncmp(p, key, klen) && p[klen] == '=') {
      const char *v   = p + klen + 1;
      size_t      len = strcspn(v, "&");
      if (len >= n) return false;
      memcpy(out, v, len);
      out[len] = 0;
      url_decode(out);
      return true;
    }
  }
  return false;
}

static void handle(int fd) {
  char   req[8192];
  size_t got = 0;
  while (got < sizeof req - 1) {
    ssize_t r = recv(fd, req + got, sizeof req - 1 - got, 0);
    if (r <= 0) break;
    got += (size_t)r;
    req[got] = 0;
    if (strstr(req, "\r\n\r\n")) break;
    if ((unsigned char)req[0] < 'A') break; /* not HTTP (a TLS hello, say): don't wait for more */
  }
  req[got] = 0;

  /* Browsers open spare connections and send nothing on them: say nothing
     back, or the unasked-for reply can be shown in place of the real page. */
  if (got == 0) return;

  /* Chrome asks permission before a public page may reach a home-network
     address (a "preflight"); the redirect page needs a yes. */
  if (!strncmp(req, "OPTIONS ", 8)) {
    log_msg("auth: preflight request");
    reply(fd, "204 No Content",
          "Access-Control-Allow-Origin: *\r\nAccess-Control-Allow-Methods: GET\r\n"
          "Access-Control-Allow-Private-Network: true\r\nAccess-Control-Allow-Headers: *\r\n", "");
    return;
  }

  char *path = NULL;
  if (!strncmp(req, "GET ", 4)) {
    path = req + 4;
    path[strcspn(path, " \r\n")] = 0;
  }
  if (!path) {
    log_msg("auth: unexpected request (%zu bytes, starts %02x %02x %02x %02x)", got,
            (unsigned char)req[0], (unsigned char)req[1], (unsigned char)req[2], (unsigned char)req[3]);
    page(fd, "400 Bad Request", "Bad request",
         "Open the address shown on the TV with http://, not https://.");
    return;
  }
  log_msg("auth: request for %.*s", (int)strcspn(path, "?"), path);

  if (!strcmp(path, "/")) {
    char hdr[1700];
    snprintf(hdr, sizeof hdr, "Location: %s\r\n", g_google_url);
    reply(fd, "302 Found", hdr, "");
    return;
  }

  if (!strncmp(path, "/cb?", 4)) {
    const char *q = path + 4;
    char        code[1024] = "", nonce[256] = "", state[256] = "", err[128] = "";
    query_param(q, "code", code, sizeof code);
    query_param(q, "error", err, sizeof err);
    /* Via the hosted page we get nonce=...; a direct localhost redirect
       (used when testing on a PC) delivers Google's state=... instead. */
    if (!query_param(q, "nonce", nonce, sizeof nonce) &&
        query_param(q, "state", state, sizeof state)) {
      const char *last = strrchr(state, ':');
      snprintf(nonce, sizeof nonce, "%s", last ? last + 1 : state);
    }

    if (err[0]) {
      page(fd, "200 OK", "Sign-in cancelled", "You can scan the code again to retry.");
    } else if (!code[0] || strcmp(nonce, g_nonce) != 0) {
      page(fd, "400 Bad Request", "Sign-in link expired",
           "Scan the code on the TV again.");
    } else if (g_exchange_failed) {
      /* Google's code works once; a reload or a second copy of the request
         must not look like a new failure. */
      page(fd, "200 OK", "Sign-in failed", "Scan the code on the TV to start again.");
    } else if (exchange_code(code)) {
      page(fd, "200 OK", "Signed in", "You can go back to your PS5 now.");
      g_state = AUTH_OK;
      g_stop  = true;
    } else {
      g_exchange_failed = true;
      page(fd, "200 OK", "Sign-in failed",
           "The console could not finish signing in with Google. Its log says why. "
           "Scan the code on the TV to try again.");
    }
    return;
  }

  page(fd, "404 Not Found", "Not found", "");
}

static int server_thread(void *arg) {
  (void)arg;
  while (!g_stop) {
    fd_set         fds;
    struct timeval tv = {0, 300000};
    FD_ZERO(&fds);
    FD_SET(g_listen, &fds);
    if (select(g_listen + 1, &fds, NULL, NULL, &tv) <= 0) continue;
    int fd = accept(g_listen, NULL, NULL);
    if (fd < 0) continue;
    struct timeval rto = {5, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rto, sizeof rto);
    handle(fd);
    close(fd);
  }
  close(g_listen);
  g_listen = -1;
  return 0;
}

void auth_stop(void) {
  if (!g_thread) return;
  g_stop = true;
  SDL_WaitThread(g_thread, NULL);
  g_thread = NULL;
}

bool auth_start_signin(void) {
  auth_stop();
  g_stop  = false;
  g_state = AUTH_ERROR;

  char ip[64];
  if (!local_ip(ip, sizeof ip)) {
    set_error("No network connection found.");
    return false;
  }

  g_listen = socket(AF_INET, SOCK_STREAM, 0);
  if (g_listen < 0) {
    set_error("Could not create the sign-in server socket.");
    return false;
  }
  int one = 1;
  setsockopt(g_listen, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  struct sockaddr_in a = {0};
  a.sin_family      = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  a.sin_port        = htons((uint16_t)g_cfg.port);
  if (bind(g_listen, (struct sockaddr *)&a, sizeof a) < 0 || listen(g_listen, 4) < 0) {
    close(g_listen);
    g_listen = -1;
    set_error("Could not open the sign-in server port.");
    return false;
  }

  make_nonce(g_nonce, sizeof g_nonce);
  g_exchange_failed = false;
  char state[160];
  snprintf(state, sizeof state, "%s:%d:%s", ip, g_cfg.port, g_nonce);
  char *id = http_escape(g_cfg.client_id), *ru = http_escape(g_cfg.redirect_uri);
  char *sc = http_escape(SCOPE), *st = http_escape(state);
  snprintf(g_google_url, sizeof g_google_url,
           AUTH_URL "?response_type=code&access_type=offline&prompt=consent"
                    "&client_id=%s&redirect_uri=%s&scope=%s&state=%s",
           id, ru, sc, st);
  free(id), free(ru), free(sc), free(st);
  snprintf(g_signin_url, sizeof g_signin_url, "http://%s:%d/", ip, g_cfg.port);

  g_state  = AUTH_WAITING;
  g_thread = SDL_CreateThread(server_thread, "signin", NULL);
  log_msg("auth: waiting for sign-in at %s", g_signin_url);
  return true;
}
