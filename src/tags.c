/*
 * Reads title/artist/album/track tags and embedded cover art.
 *
 * MP3: ID3v2.2, 2.3 and 2.4 at the start of the file, falling back to an
 * ID3v1 block at the end. FLAC: the Vorbis comment and PICTURE metadata
 * blocks. Everything is converted to UTF-8.
 */
#include "app.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAX_TAG   (32u << 20) /* refuse absurd tag sizes */
#define MAX_IMAGE (24u << 20)

typedef struct {
  Tags           *tags;      /* may be NULL when only art is wanted */
  bool            want_art;
  bool            want_lyrics;
  char           *lyrics;
  unsigned char  *art;
  size_t          art_len;
  bool            art_is_front;
} Parse;

static uint32_t be32(const unsigned char *p) {
  return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static uint32_t le32(const unsigned char *p) {
  return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}
static uint32_t syncsafe(const unsigned char *p) {
  return (uint32_t)(p[0] & 0x7f) << 21 | (uint32_t)(p[1] & 0x7f) << 14 |
         (uint32_t)(p[2] & 0x7f) << 7 | (p[3] & 0x7f);
}

/* Appends one Unicode code point to a UTF-8 buffer. */
static void put_utf8(char *out, size_t n, size_t *used, uint32_t c) {
  char   b[4];
  size_t k;
  if (c < 0x80) {
    b[0] = (char)c, k = 1;
  } else if (c < 0x800) {
    b[0] = (char)(0xC0 | c >> 6), b[1] = (char)(0x80 | (c & 0x3F)), k = 2;
  } else if (c < 0x10000) {
    b[0] = (char)(0xE0 | c >> 12), b[1] = (char)(0x80 | (c >> 6 & 0x3F));
    b[2] = (char)(0x80 | (c & 0x3F)), k = 3;
  } else {
    b[0] = (char)(0xF0 | c >> 18), b[1] = (char)(0x80 | (c >> 12 & 0x3F));
    b[2] = (char)(0x80 | (c >> 6 & 0x3F)), b[3] = (char)(0x80 | (c & 0x3F)), k = 4;
  }
  if (*used + k < n) {
    memcpy(out + *used, b, k);
    *used += k;
  }
}

static void trim(char *s) {
  size_t n = strlen(s);
  while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
  size_t lead = 0;
  while (s[lead] && isspace((unsigned char)s[lead])) lead++;
  if (lead) memmove(s, s + lead, n - lead + 1);
}

/* Decodes an ID3 text payload (encoding byte already removed) to UTF-8,
   stopping at the first terminator: ID3v2.4 may hold several values. */
static void id3_text(int enc, const unsigned char *p, size_t len, char *out, size_t n) {
  size_t used = 0;
  if (enc == 0 || enc == 3) {
    for (size_t i = 0; i < len && p[i]; i++) {
      if (enc == 3) {
        if (used + 1 < n) out[used++] = (char)p[i];
      } else {
        put_utf8(out, n, &used, p[i]); /* Latin-1 */
      }
    }
  } else {
    bool big = enc == 2;
    if (enc == 1 && len >= 2) {
      if (p[0] == 0xFE && p[1] == 0xFF) big = true, p += 2, len -= 2;
      else if (p[0] == 0xFF && p[1] == 0xFE) p += 2, len -= 2;
    }
    for (size_t i = 0; i + 1 < len; i += 2) {
      uint32_t c = big ? (uint32_t)p[i] << 8 | p[i + 1] : (uint32_t)p[i + 1] << 8 | p[i];
      if (!c) break;
      if (c >= 0xD800 && c < 0xDC00 && i + 3 < len) { /* surrogate pair */
        uint32_t lo = big ? (uint32_t)p[i + 2] << 8 | p[i + 3] : (uint32_t)p[i + 3] << 8 | p[i + 2];
        if (lo >= 0xDC00 && lo < 0xE000) {
          c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
          i += 2;
        }
      }
      put_utf8(out, n, &used, c);
    }
  }
  out[used < n ? used : n - 1] = 0;
  trim(out);
}

static void keep_art(Parse *ps, const unsigned char *data, size_t len, bool front) {
  if (!ps->want_art || len < 16 || len > MAX_IMAGE) return;
  if (ps->art && (ps->art_is_front || !front)) return; /* keep the first, prefer a front cover */
  unsigned char *copy = malloc(len);
  if (!copy) return;
  memcpy(copy, data, len);
  free(ps->art);
  ps->art          = copy;
  ps->art_len      = len;
  ps->art_is_front = front;
}

static void id3_frame(Parse *ps, const char *id, const unsigned char *p, size_t len, bool v22) {
  if (len < 2) return;
  Tags *t = ps->tags;

  if (t && !strcmp(id, v22 ? "TP1" : "TPE1")) { /* the performer; also the artist unless an album artist is set */
    char tmp[256];
    id3_text(p[0], p + 1, len - 1, tmp, sizeof tmp);
    if (tmp[0]) {
      snprintf(t->performer, sizeof t->performer, "%s", tmp);
      if (!t->artist[0]) snprintf(t->artist, sizeof t->artist, "%s", tmp);
    }
    return;
  }
  if (ps->want_lyrics && !ps->lyrics && !strcmp(id, v22 ? "ULT" : "USLT") && len > 5) {
    /* encoding, three-letter language, a description, then the words */
    int    enc = p[0];
    size_t i   = 4;
    if (enc == 1 || enc == 2) {
      while (i + 1 < len && (p[i] || p[i + 1])) i += 2;
      i += 2;
    } else {
      while (i < len && p[i]) i++;
      i++;
    }
    if (i < len) {
      size_t room = (len - i) * 3 + 8;
      ps->lyrics  = malloc(room);
      if (ps->lyrics) id3_text(enc, p + i, len - i, ps->lyrics, room);
    }
    return;
  }
  char *dst = NULL;
  char  num[32];
  int  *num_dst = NULL;

  if (t) {
    if (!strcmp(id, v22 ? "TT2" : "TIT2")) dst = t->title;
    else if (!strcmp(id, v22 ? "TAL" : "TALB")) dst = t->album;
    else if (!strcmp(id, v22 ? "TP2" : "TPE2")) dst = t->artist; /* album artist wins */
    else if (!strcmp(id, v22 ? "TRK" : "TRCK")) num_dst = &t->track;
    else if (!strcmp(id, v22 ? "TPA" : "TPOS")) num_dst = &t->disc;
  }
  if (dst) {
    char tmp[256];
    id3_text(p[0], p + 1, len - 1, tmp, sizeof tmp);
    if (tmp[0]) snprintf(dst, 256, "%s", tmp);
  } else if (num_dst) {
    id3_text(p[0], p + 1, len - 1, num, sizeof num);
    *num_dst = atoi(num); /* "3/12" -> 3 */
  } else if (ps->want_art && !strcmp(id, v22 ? "PIC" : "APIC")) {
    int    enc = p[0];
    size_t i   = 1;
    if (v22) {
      i += 3; /* three-letter image format */
    } else {
      while (i < len && p[i]) i++; /* MIME type */
      i++;
    }
    if (i >= len) return;
    bool front = p[i++] == 3;
    /* description, terminated by one or two zero bytes depending on encoding */
    if (enc == 1 || enc == 2) {
      while (i + 1 < len && (p[i] || p[i + 1])) i += 2;
      i += 2;
    } else {
      while (i < len && p[i]) i++;
      i++;
    }
    if (i < len) keep_art(ps, p + i, len - i, front);
  }
}

static bool parse_id3v2(FILE *f, Parse *ps) {
  unsigned char h[10];
  if (fseek(f, 0, SEEK_SET) != 0 || fread(h, 1, 10, f) != 10 || memcmp(h, "ID3", 3) != 0)
    return false;
  int      ver  = h[3];
  uint32_t size = syncsafe(h + 6);
  if (ver < 2 || ver > 4 || size == 0 || size > MAX_TAG) return false;

  unsigned char *buf = malloc(size);
  if (!buf) return false;
  size = (uint32_t)fread(buf, 1, size, f);

  if ((h[5] & 0x80) && ver <= 3) { /* whole-tag unsynchronisation: FF 00 -> FF */
    uint32_t o = 0;
    for (uint32_t i = 0; i < size; i++) {
      buf[o++] = buf[i];
      if (buf[i] == 0xFF && i + 1 < size && buf[i + 1] == 0) i++;
    }
    size = o;
  }

  uint32_t pos = 0;
  if ((h[5] & 0x40) && ver >= 3 && size >= 4) /* extended header */
    pos = ver == 4 ? syncsafe(buf) : be32(buf) + 4;

  bool     v22  = ver == 2;
  uint32_t head = v22 ? 6 : 10;
  while (pos + head <= size && buf[pos]) {
    char     id[5] = {0};
    uint32_t flen;
    if (v22) {
      memcpy(id, buf + pos, 3);
      flen = (uint32_t)buf[pos + 3] << 16 | (uint32_t)buf[pos + 4] << 8 | buf[pos + 5];
    } else {
      memcpy(id, buf + pos, 4);
      flen = ver == 4 ? syncsafe(buf + pos + 4) : be32(buf + pos + 4);
    }
    pos += head;
    if (flen == 0 || flen > size - pos) break;
    id3_frame(ps, id, buf + pos, flen, v22);
    pos += flen;
  }
  free(buf);
  return true;
}

static void parse_id3v1(FILE *f, Tags *t) {
  unsigned char b[128];
  if (fseek(f, -128, SEEK_END) != 0 || fread(b, 1, 128, f) != 128 || memcmp(b, "TAG", 3) != 0)
    return;
  if (!t->title[0]) id3_text(0, b + 3, 30, t->title, sizeof t->title);
  if (!t->artist[0]) id3_text(0, b + 33, 30, t->artist, sizeof t->artist);
  if (!t->album[0]) id3_text(0, b + 63, 30, t->album, sizeof t->album);
  if (!t->track && b[125] == 0) t->track = b[126];
}

static void vorbis_comment(Tags *t, const char *kv, size_t len) {
  const char *eq = memchr(kv, '=', len);
  if (!eq) return;
  size_t klen = (size_t)(eq - kv), vlen = len - klen - 1;
  char   key[32], val[256];
  if (klen >= sizeof key) return;
  memcpy(key, kv, klen);
  key[klen] = 0;
  if (vlen >= sizeof val) vlen = sizeof val - 1;
  memcpy(val, eq + 1, vlen);
  val[vlen] = 0;
  trim(val);
  if (!val[0]) return;

  if (!strcasecmp(key, "TITLE")) snprintf(t->title, sizeof t->title, "%s", val);
  else if (!strcasecmp(key, "ALBUM")) snprintf(t->album, sizeof t->album, "%s", val);
  else if (!strcasecmp(key, "ALBUMARTIST") || !strcasecmp(key, "ALBUM ARTIST"))
    snprintf(t->artist, sizeof t->artist, "%s", val);
  else if (!strcasecmp(key, "ARTIST")) {
    snprintf(t->performer, sizeof t->performer, "%s", val);
    if (!t->artist[0]) snprintf(t->artist, sizeof t->artist, "%s", val);
  } else if (!strcasecmp(key, "TRACKNUMBER")) t->track = atoi(val);
  else if (!strcasecmp(key, "DISCNUMBER")) t->disc = atoi(val);
}

static bool parse_flac(FILE *f, Parse *ps) {
  unsigned char h[10];
  long          start = 0;
  if (fseek(f, 0, SEEK_SET) != 0 || fread(h, 1, 10, f) != 10) return false;
  if (!memcmp(h, "ID3", 3)) start = 10 + (long)syncsafe(h + 6); /* some FLACs carry one */
  if (fseek(f, start, SEEK_SET) != 0 || fread(h, 1, 4, f) != 4 || memcmp(h, "fLaC", 4) != 0)
    return false;

  /* An album artist may follow the artist, so remember whether it was seen. */
  bool last = false;
  while (!last && fread(h, 1, 4, f) == 4) {
    last          = h[0] & 0x80;
    int      type = h[0] & 0x7f;
    uint32_t len  = (uint32_t)h[1] << 16 | (uint32_t)h[2] << 8 | h[3];
    bool     want = (type == 4 && (ps->tags || ps->want_lyrics)) || (type == 6 && ps->want_art);
    if (!want || len > MAX_TAG) {
      if (fseek(f, (long)len, SEEK_CUR) != 0) break;
      continue;
    }
    unsigned char *b = malloc(len ? len : 1);
    if (!b || fread(b, 1, len, f) != len) {
      free(b);
      break;
    }
    if (type == 4 && len >= 8) {
      uint32_t pos = 4 + le32(b);
      if (pos + 4 <= len) {
        uint32_t count = le32(b + pos);
        pos += 4;
        char album_artist[256] = "";
        for (uint32_t i = 0; i < count && pos + 4 <= len; i++) {
          uint32_t clen = le32(b + pos);
          pos += 4;
          if (clen > len - pos) break;
          const char *kv = (const char *)b + pos;
          if (ps->want_lyrics && !ps->lyrics) {
            size_t skip = !strncasecmp(kv, "LYRICS=", clen < 7 ? clen : 7) && clen > 7 ? 7
                          : !strncasecmp(kv, "UNSYNCEDLYRICS=", clen < 15 ? clen : 15) && clen > 15 ? 15
                          : !strncasecmp(kv, "SYNCEDLYRICS=", clen < 13 ? clen : 13) && clen > 13 ? 13 : 0;
            if (skip) {
              ps->lyrics = malloc(clen - skip + 1);
              if (ps->lyrics) {
                memcpy(ps->lyrics, kv + skip, clen - skip);
                ps->lyrics[clen - skip] = 0;
              }
            }
          }
          if (!ps->tags) {
            pos += clen;
            continue;
          }
          vorbis_comment(ps->tags, (const char *)b + pos, clen);
          if (clen > 12 && (!strncasecmp((const char *)b + pos, "ALBUMARTIST=", 12)))
            snprintf(album_artist, sizeof album_artist, "%.*s", (int)(clen - 12 > 255 ? 255 : clen - 12),
                     (const char *)b + pos + 12);
          pos += clen;
        }
        if (album_artist[0] && ps->tags)
          snprintf(ps->tags->artist, sizeof ps->tags->artist, "%s", album_artist);
      }
    } else if (type == 6 && len >= 32) {
      uint32_t pos   = 0;
      bool     front = be32(b) == 3;
      pos += 4;
      uint32_t mime = be32(b + pos);
      pos += 4;
      if (mime <= len - pos) {
        pos += mime;
        if (pos + 4 <= len) {
          uint32_t desc = be32(b + pos);
          pos += 4;
          if (desc <= len - pos && pos + desc + 20 <= len) {
            pos += desc + 16;
            uint32_t dlen = be32(b + pos);
            pos += 4;
            if (dlen <= len - pos) keep_art(ps, b + pos, dlen, front);
          }
        }
      }
    }
    free(b);
  }
  return true;
}

static bool parse(const char *path, Parse *ps) {
  FILE *f = fopen(path, "rb");
  if (!f) return false;
  bool ok;
  if (!strcmp(file_ext(path), "flac")) {
    ok = parse_flac(f, ps);
  } else {
    ok = parse_id3v2(f, ps);
    if (ps->tags) {
      parse_id3v1(f, ps->tags);
      ok = true;
    }
  }
  fclose(f);
  return ok;
}

bool tags_read(const char *path, Tags *out) {
  memset(out, 0, sizeof *out);
  Parse ps = {.tags = out};
  return parse(path, &ps);
}

char *tags_read_lyrics(const char *path) {
  Parse ps = {.want_lyrics = true};
  parse(path, &ps);
  return ps.lyrics;
}

bool tags_read_art(const char *path, unsigned char **data, size_t *len) {
  Parse ps = {.want_art = true};
  parse(path, &ps);
  *data = ps.art;
  *len  = ps.art_len;
  return ps.art != NULL;
}
