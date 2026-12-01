/*
 * The MilkDrop engine's drawing steps on the graphics chip.
 *
 * milk.c still does the thinking each frame (the preset's equations, the
 * warp grid, the sound); this file does the drawing that milk.c otherwise
 * does pixel by pixel: pulling the previous picture through the grid, the
 * blurred copies, shapes and lines, and the final pass. A preset's shaders,
 * rewritten as GLSL by shader.c, are compiled here on the console.
 *
 * As in gx.c, row 0 of every picture is its top row.
 */
#include "milk.h"
#include "glx.h"

#include <SDL.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  GLuint prog;
  int    tex[24], ntex;
  GLint  u_e, u_f, u_ts, u_asp, u_s[24];
  bool   custom; /* from a preset, rather than one of the plain ones below */
} Pass;

static struct {
  int    w, h, ow, oh;           /* the picture; the finished frame */
  GLuint tex[2], fbo[2], out, out_fbo;
  GLuint blur[3], blur_fbo[3], tmp[3], tmp_fbo[3];
  int    bw[3], bh[3], cur;
  GLuint vao, vbo, mesh_vao, mesh_vbo, mesh_ibo, prim_vao, prim_vbo;
  int    mesh_gx, mesh_gy;
  GLuint samp[2][2];             /* [point][clamp] */
  GLuint noise[6], user[16];
  Pass   warp, comp, plain_warp, plain_comp;
  GLuint blur_prog, prim_prog;
  GLint  u_blur_step, u_prim_size, u_prim_textured, u_decay, u_comp[8];
  bool   ready;
} G;

static const char *PASS_VS = GLSL_HEAD ""
                             "layout(location=0) in vec2 pos;\n"
                             "layout(location=1) in vec2 uv;\n"
                             "out vec2 uv_in;\nout vec2 uvo_in;\n"
                             "void main() { uv_in = uv; uvo_in = pos * 0.5 + 0.5; gl_Position = vec4(pos, 0.0, 1.0); }\n";

static const char *PLAIN_WARP_FS = GLSL_HEAD ""
                                   "in vec2 uv_in;\nout vec4 o;\nuniform sampler2D S0;\nuniform float decay;\n"
                                   "void main() { o = vec4(texture(S0, uv_in).rgb * decay, 1.0); }\n";

/* MilkDrop's final step without a shader: the echo, gamma and colour switches. */
static const char *PLAIN_COMP_FS =
    GLSL_HEAD ""
    "in vec2 uv_in;\nout vec4 o;\nuniform sampler2D S0;\n"
    "uniform float gamma, echo_alpha, echo_zoom;\nuniform int orient, brighten, darken, solarize, invert;\n"
    "void main() {\n"
    "  vec3 c = texture(S0, uv_in).rgb;\n"
    "  if (echo_alpha > 0.0) {\n"
    "    vec2 e = (uv_in - 0.5) / echo_zoom + 0.5;\n"
    "    if (orient == 1 || orient == 3) e.x = 1.0 - e.x;\n"
    "    if (orient >= 2) e.y = 1.0 - e.y;\n"
    "    c = mix(c, texture(S0, e).rgb, echo_alpha);\n"
    "  }\n"
    "  c = min(c * gamma, 1.0);\n"
    "  if (brighten != 0) c = 1.0 - (1.0 - c) * (1.0 - c);\n"
    "  if (darken != 0) c = c * c;\n"
    "  if (solarize != 0) c = 2.0 * c * (1.0 - c);\n"
    "  if (invert != 0) c = 1.0 - c;\n"
    "  o = vec4(c, 1.0);\n"
    "}\n";

static const char *BLUR_FS = GLSL_HEAD ""
                             "in vec2 uv_in;\nout vec4 o;\nuniform sampler2D S0;\nuniform vec2 step_;\n"
                             "void main() {\n"
                             "  vec3 c = texture(S0, uv_in).rgb * 0.266;\n"
                             "  c += (texture(S0, uv_in + step_).rgb + texture(S0, uv_in - step_).rgb) * 0.223;\n"
                             "  c += (texture(S0, uv_in + step_ * 2.0).rgb + texture(S0, uv_in - step_ * 2.0).rgb) * 0.109;\n"
                             "  c += (texture(S0, uv_in + step_ * 3.0).rgb + texture(S0, uv_in - step_ * 3.0).rgb) * 0.035;\n"
                             "  o = vec4(c, 1.0);\n"
                             "}\n";

static const char *PRIM_VS = GLSL_HEAD ""
                             "layout(location=0) in vec2 pos;\nlayout(location=1) in vec2 uv;\nlayout(location=2) in vec4 col;\n"
                             "uniform vec2 size;\nout vec2 v;\nout vec4 c;\n"
                             "void main() { v = uv; c = col; gl_Position = vec4(pos / size * 2.0 - 1.0, 0.0, 1.0); }\n";
static const char *PRIM_FS = GLSL_HEAD ""
                             "in vec2 v;\nin vec4 c;\nout vec4 o;\nuniform sampler2D S0;\nuniform int textured;\n"
                             "void main() { o = textured != 0 ? vec4(texture(S0, v).rgb * c.rgb, c.a) : c; }\n";

static void make_tex(GLuint *tex, GLuint *fbo, int w, int h) {
  glGenTextures(1, tex);
  glBindTexture(GL_TEXTURE_2D, *tex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
  glGenFramebuffers(1, fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *tex, 0);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
}

static void locate(Pass *p) {
  p->u_e = glGetUniformLocation(p->prog, "E"), p->u_f = glGetUniformLocation(p->prog, "F"), p->u_ts = glGetUniformLocation(p->prog, "TS");
  p->u_asp = glGetUniformLocation(p->prog, "asp");
  for (int i = 0; i < 24; i++) {
    char name[8];
    snprintf(name, sizeof name, "S%d", i);
    p->u_s[i] = glGetUniformLocation(p->prog, name);
  }
}

/* Makes everything of a w x h picture and a finished frame of ow x oh. */
bool mgl_begin(int w, int h, int ow, int oh) {
  if (G.ready && G.w == w && G.h == h) return true;
  if (G.ready) return false; /* one size for the life of the app */
  memset(&G, 0, sizeof G);
  G.w = w, G.h = h, G.ow = ow, G.oh = oh;
  for (int i = 0; i < 2; i++) make_tex(&G.tex[i], &G.fbo[i], w, h);
  make_tex(&G.out, &G.out_fbo, ow, oh);
  for (int i = 0; i < 3; i++) {
    G.bw[i] = w >> (i + 1), G.bh[i] = h >> (i + 1);
    make_tex(&G.blur[i], &G.blur_fbo[i], G.bw[i], G.bh[i]);
    make_tex(&G.tmp[i], &G.tmp_fbo[i], G.bw[i], G.bh[i]);
  }
  for (int point = 0; point < 2; point++)
    for (int clamp = 0; clamp < 2; clamp++) {
      GLuint s;
      glGenSamplers(1, &s);
      glSamplerParameteri(s, GL_TEXTURE_MIN_FILTER, point ? GL_NEAREST : GL_LINEAR);
      glSamplerParameteri(s, GL_TEXTURE_MAG_FILTER, point ? GL_NEAREST : GL_LINEAR);
      glSamplerParameteri(s, GL_TEXTURE_WRAP_S, clamp ? GL_CLAMP_TO_EDGE : GL_REPEAT);
      glSamplerParameteri(s, GL_TEXTURE_WRAP_T, clamp ? GL_CLAMP_TO_EDGE : GL_REPEAT);
      glSamplerParameteri(s, GL_TEXTURE_WRAP_R, GL_REPEAT);
      G.samp[point][clamp] = s;
    }

  /* a full-screen pair of triangles: position, then where to read from */
  static const float quad[] = {-1, -1, 0, 0, 1, -1, 1, 0, -1, 1, 0, 1, 1, 1, 1, 1};
  glGenVertexArrays(1, &G.vao);
  glBindVertexArray(G.vao);
  glGenBuffers(1, &G.vbo);
  glBindBuffer(GL_ARRAY_BUFFER, G.vbo);
  glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
  glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);
  glEnableVertexAttribArray(0), glEnableVertexAttribArray(1);

  glGenVertexArrays(1, &G.mesh_vao);
  glBindVertexArray(G.mesh_vao);
  glGenBuffers(1, &G.mesh_vbo), glGenBuffers(1, &G.mesh_ibo);
  glBindBuffer(GL_ARRAY_BUFFER, G.mesh_vbo);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
  glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);
  glEnableVertexAttribArray(0), glEnableVertexAttribArray(1);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, G.mesh_ibo);

  glGenVertexArrays(1, &G.prim_vao);
  glBindVertexArray(G.prim_vao);
  glGenBuffers(1, &G.prim_vbo);
  glBindBuffer(GL_ARRAY_BUFFER, G.prim_vbo);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 32, (void *)0);
  glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 32, (void *)8);
  glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, 32, (void *)16);
  glEnableVertexAttribArray(0), glEnableVertexAttribArray(1), glEnableVertexAttribArray(2);
  glBindVertexArray(0);

  char err[400] = "";
  G.plain_warp.prog = gx_compile(PASS_VS, PLAIN_WARP_FS, err, sizeof err);
  G.plain_comp.prog = gx_compile(PASS_VS, PLAIN_COMP_FS, err, sizeof err);
  G.blur_prog       = gx_compile(PASS_VS, BLUR_FS, err, sizeof err);
  G.prim_prog       = gx_compile(PRIM_VS, PRIM_FS, err, sizeof err);
  if (!G.plain_warp.prog || !G.plain_comp.prog || !G.blur_prog || !G.prim_prog) {
    log_msg("milk: the graphics chip refused a built-in shader: %s", err);
    return false;
  }
  locate(&G.plain_warp), locate(&G.plain_comp);
  G.u_decay     = glGetUniformLocation(G.plain_warp.prog, "decay");
  G.u_blur_step = glGetUniformLocation(G.blur_prog, "step_");
  G.u_prim_size = glGetUniformLocation(G.prim_prog, "size");
  G.u_prim_textured = glGetUniformLocation(G.prim_prog, "textured");
  static const char *names[8] = {"gamma", "echo_alpha", "echo_zoom", "orient", "brighten", "darken", "solarize", "invert"};
  for (int i = 0; i < 8; i++) G.u_comp[i] = glGetUniformLocation(G.plain_comp.prog, names[i]);
  G.ready = true;
  return true;
}

static void drop(Pass *p) {
  if (p->custom && p->prog) glDeleteProgram(p->prog);
  memset(p, 0, sizeof *p);
}

/* Compiles a newly loaded preset's shaders (either may be NULL: the plain
   step is used). False, with the reason, if the chip will not take one. */
bool mgl_preset(const Shader *warp, const Shader *comp, char *why, size_t whyn) {
  drop(&G.warp), drop(&G.comp);
  for (int i = 0; i < 16; i++)
    if (G.user[i]) glDeleteTextures(1, &G.user[i]), G.user[i] = 0;
  for (int pass = 0; pass < 2; pass++) {
    const Shader *sh = pass ? comp : warp;
    Pass         *p  = pass ? &G.comp : &G.warp;
    if (!sh) continue;
    char *src = shader_glsl(sh, p->tex, &p->ntex);
    if (!src) {
      extern int g_bad_at;
      snprintf(why, whyn, "%s shader: no translation for the graphics chip (shader.c:%d)", pass ? "composite" : "warp", g_bad_at);
      return false;
    }
    char err[300] = "";
    p->prog = gx_compile(PASS_VS, src, err, sizeof err);
    free(src);
    if (!p->prog) {
      for (char *c = err; *c; c++)
        if (*c == '\n') *c = ' ';
      snprintf(why, whyn, "%s shader refused by the graphics chip: %.200s", pass ? "composite" : "warp", err);
      return false;
    }
    p->custom = true;
    locate(p);
    for (int i = 0; i < p->ntex; i++) {
      int kind = p->tex[i] & 0xFF, w, h;
      if (kind < SH_TEX_USER || G.user[kind - SH_TEX_USER]) continue;
      const uint8_t *px = shader_texture_pixels(kind - SH_TEX_USER, &w, &h);
      if (!px) continue;
      glGenTextures(1, &G.user[kind - SH_TEX_USER]);
      glBindTexture(GL_TEXTURE_2D, G.user[kind - SH_TEX_USER]);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    }
  }
  return true;
}

static GLuint noise_tex(int kind) {
  int at = kind - SH_TEX_NOISE_LQ;
  if (G.noise[at]) return G.noise[at];
  int            size;
  bool           vol;
  const uint8_t *px = shader_noise(kind, &size, &vol);
  glGenTextures(1, &G.noise[at]);
  if (vol) {
    glBindTexture(GL_TEXTURE_3D, G.noise[at]);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, size, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
  } else {
    glBindTexture(GL_TEXTURE_2D, G.noise[at]);
    if (size == 32) { /* the small one sits in the corner of a larger array */
      glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    }
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
  }
  return G.noise[at];
}

/* Runs one full pass: the program with its textures and built-in values. */
static void use_pass(const Pass *p, GLuint main_tex, const ShaderEnv *env) {
  glUseProgram(p->prog);
  if (p->custom) {
    if (p->u_e >= 0) glUniform4fv(p->u_e, (GLsizei)(offsetof(ShaderEnv, fft) / sizeof(float) + 3) / 4, (const float *)env);
    if (p->u_f >= 0) glUniform4fv(p->u_f, 128, env->fft);
    if (p->u_asp >= 0) glUniform2f(p->u_asp, env->aspect[0], env->aspect[1]);
    if (p->u_ts >= 0) {
      float ts[16][4];
      for (int i = 0; i < 16; i++) {
        int w = 256, h = 256;
        shader_texture_pixels(i, &w, &h);
        ts[i][0] = (float)w, ts[i][1] = (float)h, ts[i][2] = 1.0f / (float)w, ts[i][3] = 1.0f / (float)h;
      }
      glUniform4fv(p->u_ts, 16, &ts[0][0]);
    }
  }
  int count = p->custom ? p->ntex : 1;
  for (int i = 0; i < count; i++) {
    int  what = p->custom ? p->tex[i] : SH_TEX_MAIN, kind = what & 0xFF;
    bool point = what & SH_TEX_POINT, clamp = what & SH_TEX_CLAMP, vol = kind == SH_TEX_VOL_LQ || kind == SH_TEX_VOL_HQ;
    GLuint tex = main_tex;
    if (kind >= SH_TEX_BLUR1 && kind <= SH_TEX_BLUR3) tex = G.blur[kind - SH_TEX_BLUR1], clamp = true, point = false;
    else if (kind >= SH_TEX_NOISE_LQ && kind <= SH_TEX_VOL_HQ) tex = noise_tex(kind), clamp = false;
    else if (kind >= SH_TEX_USER) tex = G.user[(kind - SH_TEX_USER) & 15];
    glActiveTexture(GL_TEXTURE0 + (GLenum)i);
    glBindTexture(vol ? GL_TEXTURE_3D : GL_TEXTURE_2D, tex);
    glBindSampler((GLuint)i, G.samp[point][clamp]);
    if (p->u_s[i] >= 0) glUniform1i(p->u_s[i], i);
  }
  glActiveTexture(GL_TEXTURE0);
}

static void done_pass(void) {
  for (GLuint i = 0; i < 24; i++) glBindSampler(i, 0);
}

/* Developer aid: when on, each step of a frame is timed (waiting for the
   chip to finish it) and the averages logged now and then. */
static bool   g_prof;
static double g_step[6], g_mark;
static int    g_prof_frames;

void mgl_profile(bool on) {
  g_prof = on;
}
static void step_done(int which) {
  if (!g_prof) return;
  glFinish();
  double now = (double)SDL_GetPerformanceCounter() * 1000.0 / (double)SDL_GetPerformanceFrequency();
  if (which >= 0) g_step[which] += now - g_mark;
  g_mark = now;
  if (which == 5 && ++g_prof_frames == 120) {
    log_msg("milk steps (ms): motion lines %.2f, blurs %.2f, warp %.2f, shapes and waves %.2f, final %.2f",
            g_step[0] / 120, g_step[1] / 120, g_step[2] / 120, g_step[3] / 120, g_step[5] / 120);
    memset(g_step, 0, sizeof g_step), g_prof_frames = 0;
  }
}

static void target(GLuint fbo, int w, int h) {
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glViewport(0, 0, w, h);
  glDisable(GL_SCISSOR_TEST), glDisable(GL_DEPTH_TEST), glDisable(GL_CULL_FACE);
}

/* ---- shapes, lines and dots: gathered up and drawn in batches ---- */

#define BATCH 16384
static float g_v[BATCH * 8];
static int   g_n, g_mode = GL_TRIANGLES;
static bool  g_add, g_textured;

void mgl_flush(void) {
  if (!g_n) return;
  glUseProgram(G.prim_prog);
  glUniform2f(G.u_prim_size, (float)G.w, (float)G.h);
  glUniform1i(G.u_prim_textured, g_textured);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, G.tex[G.cur]);
  glBindSampler(0, G.samp[0][0]);
  glEnable(GL_BLEND);
  glBlendFuncSeparate(GL_SRC_ALPHA, g_add ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
  glBindVertexArray(G.prim_vao);
  glBindBuffer(GL_ARRAY_BUFFER, G.prim_vbo);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(float) * 8 * (size_t)g_n), g_v, GL_STREAM_DRAW);
  glDrawArrays((GLenum)g_mode, 0, g_n);
  glDisable(GL_BLEND);
  glBindSampler(0, 0);
  g_n = 0;
}

static float *room(int mode, int verts, bool add, bool textured) {
  if (g_n && (mode != g_mode || add != g_add || textured != g_textured || g_n + verts > BATCH)) mgl_flush();
  g_mode = mode, g_add = add, g_textured = textured;
  float *at = g_v + (size_t)g_n * 8;
  g_n += verts;
  return at;
}

/* Each corner: x, y in the picture's pixels; u, v; red, green, blue 0..255; opacity 0..256. */
void mgl_triangle(const float a[8], const float b[8], const float c[8], bool add, bool textured) {
  const float *in[3] = {a, b, c};
  float       *o     = room(GL_TRIANGLES, 3, add, textured);
  for (int i = 0; i < 3; i++, o += 8) {
    o[0] = in[i][0], o[1] = in[i][1], o[2] = in[i][2], o[3] = in[i][3];
    o[4] = in[i][4] / 255.0f, o[5] = in[i][5] / 255.0f, o[6] = in[i][6] / 255.0f, o[7] = in[i][7] / 256.0f;
  }
}

/* A line is drawn as a thin strip of two triangles: on the console every
   change between lines and triangles would be a separate command. */
void mgl_line(float x0, float y0, float x1, float y1, const int c0[4], const int c1[4], bool add) {
  float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy);
  if (!(len > 0.001f)) return;
  float nx = -dy / len * 0.8f, ny = dx / len * 0.8f;   /* half the line's width, across it */
  float ca[4] = {(float)c0[0] / 255.0f, (float)c0[1] / 255.0f, (float)c0[2] / 255.0f, (float)c0[3] / 256.0f};
  float cb[4] = {(float)c1[0] / 255.0f, (float)c1[1] / 255.0f, (float)c1[2] / 255.0f, (float)c1[3] / 256.0f};
  x0 += 0.5f, y0 += 0.5f, x1 += 0.5f, y1 += 0.5f;
  const float px[6] = {x0 + nx, x1 + nx, x0 - nx, x1 + nx, x1 - nx, x0 - nx};
  const float py[6] = {y0 + ny, y1 + ny, y0 - ny, y1 + ny, y1 - ny, y0 - ny};
  const int   end[6] = {0, 1, 0, 1, 1, 0};
  float      *o = room(GL_TRIANGLES, 6, add, false);
  for (int i = 0; i < 6; i++, o += 8) o[0] = px[i], o[1] = py[i], o[2] = o[3] = 0, memcpy(o + 4, end[i] ? cb : ca, sizeof ca);
}

void mgl_rect(float x0, float y0, float x1, float y1, const int c[4], bool add) {
  float  col[4] = {(float)c[0] / 255.0f, (float)c[1] / 255.0f, (float)c[2] / 255.0f, (float)c[3] / 256.0f};
  float  xy[6][2] = {{x0, y0}, {x1, y0}, {x0, y1}, {x1, y0}, {x1, y1}, {x0, y1}};
  float *o = room(GL_TRIANGLES, 6, add, false);
  for (int i = 0; i < 6; i++, o += 8) o[0] = xy[i][0], o[1] = xy[i][1], o[2] = o[3] = 0, memcpy(o + 4, col, sizeof col);
}

/* ---- the frame's steps ---- */

/* Draw onto the previous picture (motion vectors go there). */
void mgl_onto_previous(void) {
  step_done(-1);
  target(G.fbo[G.cur], G.w, G.h);
}

static void blur_passes(void) {
  glUseProgram(G.blur_prog);
  glBindVertexArray(G.vao);
  glActiveTexture(GL_TEXTURE0);
  glBindSampler(0, G.samp[0][1]);
  GLuint from = G.tex[G.cur];
  for (int i = 0; i < 3; i++) {
    target(G.tmp_fbo[i], G.bw[i], G.bh[i]);
    glBindTexture(GL_TEXTURE_2D, from);
    glUniform2f(G.u_blur_step, 1.0f / (float)G.bw[i], 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    target(G.blur_fbo[i], G.bw[i], G.bh[i]);
    glBindTexture(GL_TEXTURE_2D, G.tmp[i]);
    glUniform2f(G.u_blur_step, 0, 1.0f / (float)G.bh[i]);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    from = G.blur[i];
  }
  glBindSampler(0, 0);
}

/* Pulls the previous picture through the grid into the new one, which is
   then the place shapes and lines are drawn. gu, gv: (gy+1) rows of (gx+1). */
void mgl_warp(const float *gu, const float *gv, int gx, int gy, const ShaderEnv *env, bool blur, float decay, bool wrap) {
  mgl_flush();
  step_done(0);
  if (blur) blur_passes();
  step_done(1);
  int    count = (gx + 1) * (gy + 1);
  float *v     = malloc(sizeof(float) * 4 * (size_t)count);
  for (int j = 0; j <= gy; j++)
    for (int i = 0; i <= gx; i++) {
      float *o = v + (size_t)(j * (gx + 1) + i) * 4;
      o[0] = (float)i / (float)gx * 2 - 1, o[1] = (float)j / (float)gy * 2 - 1;
      o[2] = gu[j * (gx + 1) + i], o[3] = gv[j * (gx + 1) + i];
    }
  glBindVertexArray(G.mesh_vao);
  glBindBuffer(GL_ARRAY_BUFFER, G.mesh_vbo);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(float) * 4 * (size_t)count), v, GL_STREAM_DRAW);
  free(v);
  if (G.mesh_gx != gx || G.mesh_gy != gy) {
    unsigned short *idx = malloc(sizeof(unsigned short) * 6 * (size_t)(gx * gy)), *o = idx;
    for (int j = 0; j < gy; j++)
      for (int i = 0; i < gx; i++) {
        unsigned short a = (unsigned short)(j * (gx + 1) + i), b = (unsigned short)(a + 1);
        unsigned short c = (unsigned short)(a + gx + 1), d = (unsigned short)(c + 1);
        *o++ = a, *o++ = b, *o++ = c, *o++ = b, *o++ = d, *o++ = c;
      }
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(sizeof(unsigned short) * 6 * (size_t)(gx * gy)), idx, GL_STATIC_DRAW);
    free(idx);
    G.mesh_gx = gx, G.mesh_gy = gy;
  }
  target(G.fbo[G.cur ^ 1], G.w, G.h);
  glDisable(GL_BLEND);
  const Pass *p = G.warp.prog ? &G.warp : &G.plain_warp;
  use_pass(p, G.tex[G.cur], env);
  if (!p->custom) {
    glUniform1f(G.u_decay, decay);
    glBindSampler(0, G.samp[0][wrap ? 0 : 1]);
  }
  glDrawElements(GL_TRIANGLES, gx * gy * 6, GL_UNSIGNED_SHORT, NULL);
  done_pass();
  step_done(2);
}

/* The final step; gives the finished frame as an OpenGL texture. `plain`:
   gamma, echo alpha, echo zoom, echo orientation, brighten, darken, solarize, invert. */
unsigned mgl_show(const ShaderEnv *env, const float plain[8]) {
  mgl_flush();
  step_done(3);
  G.cur ^= 1; /* the new picture is now the current one */
  target(G.out_fbo, G.ow, G.oh);
  glDisable(GL_BLEND);
  const Pass *p = G.comp.prog ? &G.comp : &G.plain_comp;
  use_pass(p, G.tex[G.cur], env);
  if (!p->custom) {
    glUniform1f(G.u_comp[0], plain[0]), glUniform1f(G.u_comp[1], plain[1]), glUniform1f(G.u_comp[2], plain[2]);
    for (int i = 3; i < 8; i++) glUniform1i(G.u_comp[i], (int)plain[i]);
  }
  glBindVertexArray(G.vao);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  done_pass();
  glBindVertexArray(0);
  step_done(5);
  return G.out;
}
