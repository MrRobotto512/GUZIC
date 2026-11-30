/*
 * Visualizers written for the graphics chip, in the manner of the ones the
 * PlayStation 3 showed behind its music: slow, flowing and calm, with the
 * music nudging them rather than driving them. Each is one pixel shader.
 * They are GuZic's own; nothing of Sony's is used.
 *
 *   ribbon  bands of light drifting like the PS3 menu's wave
 *   nebula  a slowly turning cloud with drifting points of light
 *   earth   the Earth from orbit, turning, with a glow that follows the bass
 *           (uses assets/earth.jpg, NASA's public-domain Blue Marble picture,
 *           when it is there; a made-up planet otherwise)
 */
#include "app.h"
#include "glx.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "stb_image.h"

static const char *VS = "#version 330 core\n"
                        "layout(location=0) in vec2 pos;\n"
                        "out vec2 uv;\nuniform float flip;\n"
                        "void main() { uv = pos * 0.5 + 0.5; if (flip > 0.5) uv.y = 1.0 - uv.y; gl_Position = vec4(pos, 0.0, 1.0); }\n";

#define HEAD                                                                                     \
  "#version 330 core\n"                                                                          \
  "in vec2 uv;\nout vec4 o;\n"                                                                   \
  "uniform float time, bass, mid, treb, beat;\nuniform vec2 res;\nuniform vec3 ca, cb;\n"        \
  "uniform sampler2D tex;\nuniform int has_tex;\n"                                               \
  "float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }\n"         \
  "vec2 hash2(vec2 p) { return vec2(hash(p), hash(p + 19.19)); }\n"                              \
  "float noise(vec2 p) {\n"                                                                      \
  "  vec2 i = floor(p), f = fract(p); f = f * f * (3.0 - 2.0 * f);\n"                            \
  "  return mix(mix(hash(i), hash(i + vec2(1, 0)), f.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), f.x), f.y);\n" \
  "}\n"                                                                                          \
  "float fbm(vec2 p) { float v = 0.0, a = 0.5; for (int i = 0; i < 5; i++) { v += a * noise(p); p = p * 2.03 + 7.1; a *= 0.5; } return v; }\n"

static const char *RIBBON = HEAD
    "float wave(float x, float t, float k) {\n"
    "  return sin(x * k + t) * 0.5 + sin(x * k * 0.47 - t * 0.6) * 0.3 + sin(x * k * 1.9 + t * 1.3) * 0.12;\n"
    "}\n"
    "void main() {\n"
    "  vec2 p = (uv - 0.5) * vec2(res.x / res.y, 1.0) * 2.0;\n"
    "  vec3 col = mix(ca * 0.16, cb * 0.10, uv.y) + 0.03 * fbm(p * 1.5 + time * 0.03);\n"
    "  for (int i = 0; i < 6; i++) {\n"
    "    float fi = float(i);\n"
    "    float y = wave(p.x + fi * 0.7, time * (0.22 + 0.04 * fi), 1.1 + 0.25 * fi) * (0.26 + 0.14 * bass) + (fi - 2.5) * 0.07;\n"
    "    float d = p.y - y;\n"
    "    float sheet = smoothstep(0.34, 0.0, d) * step(0.0, d);\n"   /* light hanging below each crest */
    "    float edge = 0.0022 / (d * d + 0.0009);\n"
    "    vec3 tint = mix(ca, cb, fi / 5.0);\n"
    "    col += tint * (sheet * 0.11 + edge * (0.035 + 0.03 * mid));\n"
    "  }\n"
    "  for (int l = 0; l < 2; l++) {\n" /* slow sparks */
    "    vec2 g = p * (5.0 + 4.0 * float(l)) + vec2(time * 0.05, -time * 0.02 * float(l + 1));\n"
    "    vec2 id = floor(g), f = fract(g) - 0.5;\n"
    "    float tw = 0.5 + 0.5 * sin(time * (1.0 + hash(id) * 2.0) + hash(id) * 40.0);\n"
    "    float dd = length(f - (hash2(id) - 0.5) * 0.7);\n"
    "    col += vec3(1.0, 0.95, 0.9) * 0.0009 / (dd * dd + 0.0006) * tw * (0.25 + 0.9 * treb) * step(0.72, hash(id + 3.1));\n"
    "  }\n"
    "  col *= 1.0 - 0.35 * dot(uv - 0.5, uv - 0.5) * 2.0;\n"
    "  o = vec4(col * (1.0 + 0.12 * beat), 1.0);\n"
    "}\n";

static const char *NEBULA = HEAD
    "void main() {\n"
    "  vec2 p = (uv - 0.5) * vec2(res.x / res.y, 1.0) * 2.0;\n"
    "  float r = length(p), a = atan(p.y, p.x), t = time * 0.06;\n"
    "  vec2 q = vec2(cos(a + t + r * 1.4), sin(a + t * 0.7 + r * 1.4)) * (0.6 + r);\n"
    "  float c1 = fbm(q * 1.6 + vec2(t, -t)), c2 = fbm(q * 3.1 - vec2(t * 1.3, t * 0.4) + c1);\n"
    "  vec3 col = mix(ca, cb, c2) * pow(c1, 2.2) * (0.9 + 0.5 * bass) * smoothstep(1.9, 0.2, r);\n"
    "  col += cb * 0.25 * pow(max(0.0, 1.0 - r * 1.3), 3.0) * (1.0 + beat);\n"
    "  for (int l = 0; l < 4; l++) {\n"
    "    float fl = float(l), s = 4.0 + fl * 3.5, spin = t * (0.6 + 0.25 * fl);\n"
    "    vec2 rp = mat2(cos(spin), -sin(spin), sin(spin), cos(spin)) * p;\n"
    "    vec2 g = rp * s + fl * 13.7, id = floor(g), f = fract(g) - 0.5;\n"
    "    float h = hash(id + fl);\n"
    "    vec2 off = (hash2(id + fl * 3.3) - 0.5) * 0.7 + 0.08 * vec2(sin(time * (0.4 + h) + h * 30.0), cos(time * (0.3 + h) + h * 17.0));\n"
    "    float dd = length(f - off);\n"
    "    float glow = 0.0011 / (dd * dd + 0.0005) * step(0.55, h) * (0.35 + 0.9 * treb * h + 0.4 * mid);\n"
    "    col += mix(vec3(1.0), mix(ca, cb, h), 0.55) * glow / (1.0 + fl * 0.5);\n"
    "  }\n"
    "  o = vec4(col, 1.0);\n"
    "}\n";

static const char *EARTH = HEAD
    "void main() {\n"
    "  vec2 p = (uv - 0.5) * vec2(res.x / res.y, 1.0) * 2.0;\n"
    "  p.y = -p.y;\n" /* y up from here on */
    "  vec3 col = vec3(0.0);\n"
    "  vec2 g = uv * res / 3.0, id = floor(g);\n" /* stars */
    "  float st = step(0.9965, hash(id));\n"
    "  col += st * (0.5 + 0.5 * sin(time * (1.0 + hash(id + 1.0) * 3.0) + hash(id) * 50.0)) * (0.5 + 0.8 * treb);\n"
    "  vec2 c = p - vec2(0.0, -0.08);\n"
    "  float R = 0.72, d = length(c);\n"
    "  vec3 sun = normalize(vec3(-0.55, 0.35, 0.75));\n"
    "  if (d < R) {\n"
    "    vec3 n = vec3(c / R, sqrt(1.0 - d * d / (R * R)));\n"
    "    float tilt = 0.41, ct = cos(tilt), sn = sin(tilt);\n"
    "    vec3 m = vec3(n.x * ct - n.y * sn, n.x * sn + n.y * ct, n.z);\n"
    "    float lon = atan(m.x, m.z) + time * 0.05, lat = asin(clamp(m.y, -1.0, 1.0));\n"
    "    vec2 tc = vec2(fract(lon / 6.2831853 + 0.5), 0.5 - lat / 3.1415927);\n"
    "    vec3 surf;\n"
    "    if (has_tex != 0) surf = texture(tex, tc).rgb;\n"
    "    else {\n"
    "      float land = smoothstep(0.50, 0.56, fbm(vec2(lon * 1.6, lat * 2.6) + 3.0));\n"
    "      surf = mix(vec3(0.03, 0.12, 0.32), mix(vec3(0.10, 0.32, 0.10), vec3(0.45, 0.38, 0.22), fbm(tc * 30.0)), land);\n"
    "      surf = mix(surf, vec3(0.95), smoothstep(1.15, 1.35, abs(lat)));\n"
    "    }\n"
    "    float cloud = smoothstep(0.52, 0.75, fbm(vec2(lon * 2.5 + time * 0.012, lat * 4.0)));\n"
    "    surf = mix(surf, vec3(1.0), cloud * 0.55);\n"
    "    float day = clamp(dot(n, sun) * 1.4 + 0.15, 0.0, 1.0);\n"
    "    vec3 night = vec3(1.0, 0.75, 0.4) * pow(max(0.0, fbm(tc * 180.0) - 0.55), 2.0) * 6.0 * (1.0 - cloud) * (has_tex != 0 ? smoothstep(0.25, 0.4, surf.g - surf.b * 0.6 + 0.2) : 1.0);\n"
    "    col = surf * day + night * (1.0 - smoothstep(0.0, 0.25, day)) * 0.6;\n"
    "    float rim = pow(1.0 - n.z, 3.0);\n"
    "    col += mix(vec3(0.3, 0.6, 1.0), ca, 0.25) * rim * (0.55 + 0.6 * bass) * (0.3 + 0.7 * day);\n"
    "  } else {\n"
    "    float h = (d - R) / R;\n" /* the air, glowing beyond the edge */
    "    float lit = clamp(dot(normalize(vec3(c, 0.0)), sun) * 0.8 + 0.6, 0.0, 1.0);\n"
    "    col += mix(vec3(0.25, 0.55, 1.0), ca, 0.3) * exp(-h * (16.0 - 7.0 * bass)) * (0.5 + 0.6 * bass + 0.4 * beat) * lit;\n"
    "    float ang = atan(c.y, c.x);\n"
    "    col += mix(ca, cb, 0.5 + 0.5 * sin(ang * 3.0 + time * 0.3)) * exp(-h * 5.0) * 0.10 * (0.4 + mid) * (0.6 + 0.4 * sin(ang * 12.0 + time * 0.8 + fbm(vec2(ang * 3.0, time * 0.2)) * 6.0));\n"
    "  }\n"
    "  o = vec4(col, 1.0);\n"
    "}\n";

static struct {
  GLuint prog[3], vao, vbo, earth;
  GLint  u[3][12];
  bool   tried, ok, tried_earth;
  float  bass, mid, treb, beat, bass_avg;
} V;

static bool setup(void) {
  if (V.tried) return V.ok;
  V.tried = true;
  const char        *fs[3]     = {RIBBON, NEBULA, EARTH};
  static const char *names[12] = {"time", "bass", "mid", "treb", "beat", "res", "ca", "cb", "tex", "has_tex", "flip", NULL};
  for (int i = 0; i < 3; i++) {
    char err[400] = "";
    V.prog[i] = gx_compile(VS, fs[i], err, sizeof err);
    if (!V.prog[i]) {
      log_msg("viz: shader %d did not compile: %s", i, err);
      return false;
    }
    for (int k = 0; names[k]; k++) V.u[i][k] = glGetUniformLocation(V.prog[i], names[k]);
  }
  static const float quad[] = {-1, -1, 1, -1, -1, 1, 1, 1};
  glGenVertexArrays(1, &V.vao);
  glBindVertexArray(V.vao);
  glGenBuffers(1, &V.vbo);
  glBindBuffer(GL_ARRAY_BUFFER, V.vbo);
  glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 8, (void *)0);
  glEnableVertexAttribArray(0);
  glBindVertexArray(0);
  return V.ok = true;
}

static void load_earth(void) {
  if (V.tried_earth) return;
  V.tried_earth = true;
  char path[700];
  snprintf(path, sizeof path, "%s/earth.jpg", g_cfg.assets_dir);
  size_t len;
  char  *file = read_file(path, &len);
  if (!file) data_path(path, sizeof path, "earth.jpg"), file = read_file(path, &len);
  int      w, h, comp;
  uint8_t *px = file ? stbi_load_from_memory((const stbi_uc *)file, (int)len, &w, &h, &comp, 4) : NULL;
  free(file);
  if (!px) {
    log_msg("viz: no earth.jpg, drawing a made-up planet");
    return;
  }
  glGenTextures(1, &V.earth);
  glBindTexture(GL_TEXTURE_2D, V.earth);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  stbi_image_free(px);
}

/* Draws visualizer `which` (0 ribbon, 1 nebula, 2 earth) into `where`, in the
   theme's two colours. False if the graphics chip would not take it. */
bool vizgl_draw(int which, const SDL_Rect *where, const unsigned char a[3], const unsigned char b[3]) {
  if (!setup() || which < 0 || which > 2) return false;
  if (which == 2) load_earth();

  /* the music, smoothed so that nothing jumps */
  const float *band = viz_bands();
  float        lo = 0, mi = 0, hi = 0;
  for (int k = 0; k < 6; k++) lo += band[k] / 6;
  for (int k = 10; k < 22; k++) mi += band[k] / 12;
  for (int k = 26; k < 38; k++) hi += band[k] / 12;
  V.bass += (lo - V.bass) * 0.12f, V.mid += (mi - V.mid) * 0.12f, V.treb += (hi - V.treb) * 0.15f;
  V.bass_avg += (lo - V.bass_avg) * 0.02f;
  if (lo > V.bass_avg * 1.35f + 0.05f) V.beat = 1;
  V.beat *= 0.93f;

  static Uint64 start;
  if (!start) start = SDL_GetPerformanceCounter();
  float t = (float)((double)(SDL_GetPerformanceCounter() - start) / (double)SDL_GetPerformanceFrequency());

  bool         upside = gx_begin_custom(where);
  const GLint *u = V.u[which];
  glUseProgram(V.prog[which]);
  glUniform1f(u[10], upside ? 1.0f : 0.0f);
  glUniform1f(u[0], t), glUniform1f(u[1], V.bass), glUniform1f(u[2], V.mid), glUniform1f(u[3], V.treb);
  glUniform1f(u[4], V.beat);
  glUniform2f(u[5], (float)where->w, (float)where->h);
  glUniform3f(u[6], a[0] / 255.0f, a[1] / 255.0f, a[2] / 255.0f);
  glUniform3f(u[7], b[0] / 255.0f, b[1] / 255.0f, b[2] / 255.0f);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, V.earth);
  glUniform1i(u[8], 0), glUniform1i(u[9], which == 2 && V.earth != 0);
  glDisable(GL_BLEND);
  glBindVertexArray(V.vao);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  glBindVertexArray(0);
  gx_restore();
  return true;
}
