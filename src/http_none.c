/*
 * The internet calls, for builds without the internet (DT_NO_NET: the
 * Android version, which plays what is on the tablet and nothing else).
 * Every request fails at once, so the parts of the app that would use one
 * (online lyrics, updates, Google Drive) find nothing and stay out of sight.
 */
#include "app.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool g_http_trace;

void http_init(void) {}

long http_get(const char *url, const char *bearer, Buf *out) {
  (void)url, (void)bearer;
  out->data = NULL, out->len = 0;
  return 0;
}

long http_post_form(const char *url, const char *body, Buf *out) {
  (void)url, (void)body;
  out->data = NULL, out->len = 0;
  return 0;
}

long http_download(const char *url, const char *bearer, const char *path, volatile int64_t *progress,
                   volatile bool *cancel) {
  (void)url, (void)bearer, (void)path, (void)progress, (void)cancel;
  return 0;
}

char *http_escape(const char *s) {
  size_t n   = strlen(s);
  char  *out = malloc(n * 3 + 1), *o = out;
  for (; out && *s; s++) {
    if (isalnum((unsigned char)*s) || strchr("-._~", *s))
      *o++ = *s;
    else
      o += sprintf(o, "%%%02X", (unsigned char)*s);
  }
  if (out) *o = 0;
  return out;
}

bool http_random(unsigned char *out, size_t n) {
  FILE *f  = fopen("/dev/urandom", "rb");
  bool  ok = f && fread(out, 1, n, f) == n;
  if (f) fclose(f);
  return ok;
}

void url_decode(char *s) {
  char *o = s;
  for (; *s; s++) {
    if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
      char hex[3] = {s[1], s[2], 0};
      *o++ = (char)strtol(hex, NULL, 16);
      s += 2;
    } else {
      *o++ = *s == '+' ? ' ' : *s;
    }
  }
  *o = 0;
}
