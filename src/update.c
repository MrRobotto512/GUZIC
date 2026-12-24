/*
 * Updates from GitHub.
 *
 * The latest release of the project's repository is compared with this
 * build's version. Installing downloads the release's eboot.bin next to the
 * running one, checks its size and SHA-256 against what GitHub reports, and
 * swaps it in; the old one is kept as eboot.bin.bak. The console keeps using
 * the old program until GuZic is closed and opened again.
 */
#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <SDL.h>

#include "cJSON.h"

#define RELEASE_URL "https://api.github.com/repos/MrRobotto512/GUZIC/releases/latest"
#define ASSET_NAME  "eboot.bin"

static volatile int     g_state = UPDATE_IDLE;
static volatile int64_t g_got;
static int64_t          g_size;
static char             g_version[32], g_url[512], g_sha[65], g_text[200];
static SDL_Thread      *g_thread;

/* ------------------------------------------------------------------ SHA-256 */

static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

#define ROR(x, n) ((x) >> (n) | (x) << (32 - (n)))

static void sha_block(uint32_t h[8], const unsigned char *p) {
  uint32_t w[64], a[8];
  for (int i = 0; i < 16; i++)
    w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
  for (int i = 16; i < 64; i++) {
    uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ w[i - 15] >> 3;
    uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ w[i - 2] >> 10;
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  memcpy(a, h, sizeof a);
  for (int i = 0; i < 64; i++) {
    uint32_t s1 = ROR(a[4], 6) ^ ROR(a[4], 11) ^ ROR(a[4], 25);
    uint32_t t1 = a[7] + s1 + ((a[4] & a[5]) ^ (~a[4] & a[6])) + K[i] + w[i];
    uint32_t s0 = ROR(a[0], 2) ^ ROR(a[0], 13) ^ ROR(a[0], 22);
    uint32_t t2 = s0 + ((a[0] & a[1]) ^ (a[0] & a[2]) ^ (a[1] & a[2]));
    a[7] = a[6], a[6] = a[5], a[5] = a[4], a[4] = a[3] + t1;
    a[3] = a[2], a[2] = a[1], a[1] = a[0], a[0] = t1 + t2;
  }
  for (int i = 0; i < 8; i++) h[i] += a[i];
}

/* Hex SHA-256 of a file; false if it cannot be read. */
static bool sha256_file(const char *path, char out[65]) {
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  FILE    *f = fopen(path, "rb");
  if (!f) return false;
  static unsigned char buf[1 << 16];
  uint64_t             total = 0;
  size_t               n;
  unsigned char        tail[128];
  size_t               rest = 0;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
    total += n;
    size_t i = 0;
    for (; i + 64 <= n; i += 64) sha_block(h, buf + i);
    rest = n - i; /* only the final read can leave a partial block */
    memcpy(tail, buf + i, rest);
    if (rest) break;
  }
  fclose(f);
  tail[rest++] = 0x80;
  size_t padded = rest <= 56 ? 64 : 128;
  memset(tail + rest, 0, padded - rest);
  uint64_t bits = total * 8;
  for (int i = 0; i < 8; i++) tail[padded - 1 - i] = (unsigned char)(bits >> (8 * i));
  sha_block(h, tail);
  if (padded == 128) sha_block(h, tail + 64);
  for (int i = 0; i < 8; i++) snprintf(out + i * 8, 9, "%08x", h[i]);
  return true;
}

/* ------------------------------------------------------------------ checking */

static const char *own_version(void) {
  const char *v = getenv("GUZIC_VERSION"); /* lets a developer test an update */
  return v && *v ? v : APP_VERSION;
}

/* >0 when version a is newer than b. Accepts "v1.2.3" and "1.2.3". */
static int version_cmp(const char *a, const char *b) {
  int x[3] = {0}, y[3] = {0};
  sscanf(a + (*a == 'v'), "%d.%d.%d", &x[0], &x[1], &x[2]);
  sscanf(b + (*b == 'v'), "%d.%d.%d", &y[0], &y[1], &y[2]);
  for (int i = 0; i < 3; i++)
    if (x[i] != y[i]) return x[i] - y[i];
  return 0;
}

static void set_state(int state, const char *fmt, const char *arg) {
  snprintf(g_text, sizeof g_text, fmt, arg);
  g_state = state;
  if (state == UPDATE_ERROR) log_msg("update: %s", g_text);
}

static int check_thread(void *arg) {
  (void)arg;
  Buf  reply;
  static bool tested;
  char        flag[600];
  data_path(flag, sizeof flag, "nettest");
  FILE *want = tested ? NULL : fopen(flag, "r");
  if (want) {
    /* Diagnosis, switched on by a file named "nettest" in the data folder:
       talk to the two services once at start-up and log how it went. The
       POST carries nothing and Google answers it with an error. */
    fclose(want);
    tested       = true;
    g_http_trace = true;
    long t = http_post_form("https://oauth2.googleapis.com/token", "grant_type=none", &reply);
    log_msg("nettest: google token endpoint answered HTTP %ld (%zu bytes)", t, reply.len);
    free(reply.data);
    t = http_get(RELEASE_URL, NULL, &reply);
    log_msg("nettest: github answered HTTP %ld (%zu bytes)", t, reply.len);
    free(reply.data);
    g_http_trace = false;
  }
  long code = http_get(RELEASE_URL, NULL, &reply);
  if (code == 404) {
    free(reply.data);
    set_state(UPDATE_CURRENT, "no releases published yet%s", "");
    return 0;
  }
  if (code != 200) {
    free(reply.data);
    set_state(UPDATE_ERROR, "%s", code < 0 ? "could not reach github" : "github did not answer the check");
    return 0;
  }
  cJSON       *root = cJSON_Parse(reply.data ? reply.data : "");
  const cJSON *tag  = cJSON_GetObjectItemCaseSensitive(root, "tag_name");
  free(reply.data);
  if (!cJSON_IsString(tag)) {
    cJSON_Delete(root);
    set_state(UPDATE_ERROR, "%s", "github's answer made no sense");
    return 0;
  }
  snprintf(g_version, sizeof g_version, "%s", tag->valuestring + (tag->valuestring[0] == 'v'));
  g_url[0] = g_sha[0] = 0;
  g_size = 0;
  const cJSON *a;
  cJSON_ArrayForEach(a, cJSON_GetObjectItemCaseSensitive(root, "assets")) {
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(a, "name");
    const cJSON *url  = cJSON_GetObjectItemCaseSensitive(a, "browser_download_url");
    const cJSON *size = cJSON_GetObjectItemCaseSensitive(a, "size");
    const cJSON *dig  = cJSON_GetObjectItemCaseSensitive(a, "digest");
    if (!cJSON_IsString(name) || strcmp(name->valuestring, ASSET_NAME) || !cJSON_IsString(url)) continue;
    snprintf(g_url, sizeof g_url, "%s", url->valuestring);
    g_size = cJSON_IsNumber(size) ? (int64_t)size->valuedouble : 0;
    if (cJSON_IsString(dig) && !strncmp(dig->valuestring, "sha256:", 7))
      snprintf(g_sha, sizeof g_sha, "%s", dig->valuestring + 7);
  }
  cJSON_Delete(root);

  if (version_cmp(g_version, own_version()) <= 0)
    set_state(UPDATE_CURRENT, "up to date (%s)", own_version());
  else if (!g_url[0] || strncmp(g_url, "https://github.com/", 19) != 0)
    set_state(UPDATE_ERROR, "version %s has no console build attached", g_version);
  else
    set_state(UPDATE_AVAILABLE, "version %s is available. press to install", g_version);
  return 0;
}

/* ---------------------------------------------------------------- installing */

static int install_thread(void *arg) {
  (void)arg;
#ifdef DT_APP
  const char *target = "/data/homebrew/" DT_APP_ID "/eboot.bin";
#else
  char target[700]; /* off the console there is nothing to replace: just fetch and check */
  data_path(target, sizeof target, "update-test-eboot.bin");
#endif
  char fresh[720], backup[720], sha[65] = "";
  snprintf(fresh, sizeof fresh, "%s.new", target);
  snprintf(backup, sizeof backup, "%s.bak", target);

  g_got = 0;
  long code = http_download(g_url, NULL, fresh, &g_got, NULL);
  if (code != 200) {
    set_state(UPDATE_ERROR, "%s", "the download failed. press to try again");
    return 0;
  }
  if ((g_size > 0 && g_got != g_size) || (g_sha[0] && (!sha256_file(fresh, sha) || strcmp(sha, g_sha)))) {
    remove(fresh);
    set_state(UPDATE_ERROR, "%s", "the download was damaged. press to try again");
    return 0;
  }
  if (!g_sha[0]) log_msg("update: github gave no checksum; only the size was checked");

#ifdef DT_APP
  /* A downloaded file is created without permission to run, and the console
   * refuses to start a program like that: the app would never open again. */
  if (chmod(fresh, 0777) != 0) log_msg("update: could not mark the new version as a program");
  remove(backup);
  if (rename(target, backup) != 0 || rename(fresh, target) != 0) {
    rename(backup, target); /* put the old one back if only the first step worked */
    set_state(UPDATE_ERROR, "%s", "the new version could not be put in place");
    return 0;
  }
  log_msg("update: installed %s", g_version);
  set_state(UPDATE_INSTALLED, "version %s installed. close and reopen GuZic", g_version);
#else
  (void)backup;
  log_msg("update: downloaded and verified %s (not installed off the console)", g_version);
  set_state(UPDATE_INSTALLED, "version %s downloaded and verified", g_version);
#endif
  return 0;
}

/* ----------------------------------------------------------------------- API */

static void run(int state, const char *label, SDL_ThreadFunction fn) {
  if (g_thread) SDL_WaitThread(g_thread, NULL);
  set_state(state, "%s", label);
  g_thread = SDL_CreateThread(fn, "update", NULL);
}

void update_check(void) {
  if (g_state == UPDATE_CHECKING || g_state == UPDATE_DOWNLOADING) return;
  run(UPDATE_CHECKING, "checking github...", check_thread);
}

/* The settings row's action: check, or install what the check found. */
void update_activate(void) {
  if (g_state == UPDATE_CHECKING || g_state == UPDATE_DOWNLOADING || g_state == UPDATE_INSTALLED) return;
  if (g_state == UPDATE_AVAILABLE || (g_state == UPDATE_ERROR && g_url[0] && version_cmp(g_version, own_version()) > 0))
    run(UPDATE_DOWNLOADING, "downloading", install_thread);
  else
    update_check();
}

int update_state(void) {
  return g_state;
}

const char *update_text(void) {
  static char out[240];
  if (g_state == UPDATE_IDLE) return "press to check";
  if (g_state == UPDATE_DOWNLOADING && g_size > 0) {
    snprintf(out, sizeof out, "downloading %s  %d%%", g_version, (int)(g_got * 100 / g_size));
    return out;
  }
  return g_text;
}

void update_shutdown(void) {
  if (g_thread) SDL_WaitThread(g_thread, NULL);
  g_thread = NULL;
}
