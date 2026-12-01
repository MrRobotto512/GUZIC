/*
 * The 2D drawing GuZic's screens need, on OpenGL: filled rectangles, lines,
 * pictures (textures) with fading, clipping, and drawing into a picture.
 *
 * On the console every separate drawing command is costly (about an eighth
 * of a millisecond each), so nothing is drawn when the app asks: rectangles,
 * lines and pictures are gathered up, and sent together whenever what
 * follows cannot join them (a different picture, a different blend, ...).
 * A screen of a few hundred rectangles becomes a handful of commands.
 *
 * The app draws straight onto the screen. Pictures made here keep row 0 as
 * their top row, whether they were filled from pixels or drawn into; the
 * screen itself has row 0 at the bottom, which the one shader evens out.
 *
 * On the console the screen is opened through EGL from the ps5-opengl kit;
 * on a PC through an SDL window.
 */
#define GX_IMPLEMENTATION
#include "app.h"
#include "glx.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef DT_APP
#include <EGL/egl.h>
#include <EGL/eglext.h>
#endif

struct GxTexture {
  GLuint        id, fbo;
  int           w, h;
  SDL_BlendMode blend;
  Uint8         alpha;
};

struct GxRenderer {
  int           w, h; /* the app's drawing area */
  int           screen_w, screen_h;
  int           vx, vy, vw, vh; /* where on the screen the drawing area sits, keeping its shape */
  GxTexture    *target; /* NULL: the screen */
  GLuint        prog, vao, vbo;
  GLint         u_size, u_flip, u_textured;
  Uint8         color[4];
  SDL_BlendMode blend;
  bool          clip;
  SDL_Rect      clip_rect;
#ifdef DT_APP
  EGLDisplay display;
  EGLSurface surface;
  EGLContext context;
#else
  SDL_Window   *win;
  SDL_GLContext ctx;
#endif
};

static GxRenderer g_r;
static bool       g_ready;

/* what has been gathered and not yet sent */
#define BATCH_MAX 24576
typedef struct {
  float x, y, u, v, r, g, b, a;
} Vert;
static Vert g_v[BATCH_MAX];
static int  g_n, g_commands; /* commands: sent since the last gx_stats */
static struct {
  GLenum        mode;
  GLuint        tex;
  SDL_BlendMode blend;
  GxTexture    *target;
  bool          clip;
  SDL_Rect      clip_rect;
} g_b;

static const char *VS = GLSL_HEAD ""
                        "layout(location=0) in vec2 pos;\n"
                        "layout(location=1) in vec2 uv;\n"
                        "layout(location=2) in vec4 col;\n"
                        "uniform vec2 size;\n"
                        "uniform float flip;\n"
                        "out vec2 v;\nout vec4 c;\n"
                        "void main() { v = uv; c = col; vec2 p = pos / size * 2.0 - 1.0; gl_Position = vec4(p.x, p.y * flip, 0.0, 1.0); }\n";
static const char *FS = GLSL_HEAD ""
                        "in vec2 v;\nin vec4 c;\n"
                        "out vec4 o;\n"
                        "uniform sampler2D tex;\n"
                        "uniform int textured;\n"
                        "void main() { o = textured != 0 ? texture(tex, v) * c : c; }\n";

unsigned gx_compile(const char *vs, const char *fs, char *err, size_t errn) {
  GLuint prog = glCreateProgram();
  for (int i = 0; i < 2; i++) {
    const char *src = i ? fs : vs;
    GLuint      sh  = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
    GLint       ok  = GL_FALSE;
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
      if (err) glGetShaderInfoLog(sh, (GLsizei)errn, NULL, err);
      glDeleteShader(sh);
      glDeleteProgram(prog);
      return 0;
    }
    glAttachShader(prog, sh);
    glDeleteShader(sh);
  }
  GLint ok = GL_FALSE;
  glLinkProgram(prog);
  glGetProgramiv(prog, GL_LINK_STATUS, &ok);
  if (!ok) {
    if (err) glGetProgramInfoLog(prog, (GLsizei)errn, NULL, err);
    glDeleteProgram(prog);
    return 0;
  }
  return prog;
}

static void make_storage(GxTexture *t, int w, int h) {
  glGenTextures(1, &t->id);
  glBindTexture(GL_TEXTURE_2D, t->id);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  t->w = w, t->h = h, t->blend = SDL_BLENDMODE_NONE, t->alpha = 255, t->fbo = 0;
}

static bool make_target(GxTexture *t) {
  if (t->fbo) return true;
  glGenFramebuffers(1, &t->fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->id, 0);
  return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

/* A rectangle of the drawing area, as OpenGL counts it on the screen. */
static void screen_rect(const SDL_Rect *r, int out[4]) {
  float sx = (float)g_r.vw / (float)g_r.w, sy = (float)g_r.vh / (float)g_r.h;
  out[0] = g_r.vx + (int)((float)r->x * sx), out[2] = (int)((float)r->w * sx), out[3] = (int)((float)r->h * sy);
  out[1] = g_r.vy + g_r.vh - (int)((float)(r->y + r->h) * sy);
}

/* A screen of another shape shows the drawing area as large as fits, in the
   middle, with black beside it. */
static void fit(void) {
  GxRenderer *r = &g_r;
  float       s = fminf((float)r->screen_w / (float)r->w, (float)r->screen_h / (float)r->h);
  r->vw = (int)((float)r->w * s + 0.5f), r->vh = (int)((float)r->h * s + 0.5f);
  r->vx = (r->screen_w - r->vw) / 2, r->vy = (r->screen_h - r->vh) / 2;
}

float gx_scale(void) {
  return g_r.h > 0 ? (float)g_r.vh / (float)g_r.h : 1.0f;
}

void gx_point(int wx, int wy, int *x, int *y) {
#ifdef DT_APP
  *x = wx, *y = wy;
#else
  int ww = 0, wh = 0;
  SDL_GetWindowSize(g_r.win, &ww, &wh);
  float px = ww > 0 ? (float)wx / (float)ww * (float)g_r.screen_w : 0;
  float py = wh > 0 ? (float)wy / (float)wh * (float)g_r.screen_h : 0;
  int   top = g_r.screen_h - g_r.vy - g_r.vh; /* vy counts from the bottom */
  *x = g_r.vw > 0 ? (int)((px - (float)g_r.vx) * (float)g_r.w / (float)g_r.vw) : 0;
  *y = g_r.vh > 0 ? (int)((py - (float)top) * (float)g_r.h / (float)g_r.vh) : 0;
#endif
}

/* Aims OpenGL at a target with the app's program: what any 2D drawing needs. */
static void aim(GxTexture *t, bool clip, const SDL_Rect *clip_rect) {
  glBindFramebuffer(GL_FRAMEBUFFER, t ? t->fbo : 0);
  if (t)
    glViewport(0, 0, t->w, t->h);
  else
    glViewport(g_r.vx, g_r.vy, g_r.vw, g_r.vh);
  glUseProgram(g_r.prog);
  glUniform2f(g_r.u_size, (float)(t ? t->w : g_r.w), (float)(t ? t->h : g_r.h));
  glUniform1f(g_r.u_flip, t ? 1.0f : -1.0f);
  glBindVertexArray(g_r.vao);
  glBindBuffer(GL_ARRAY_BUFFER, g_r.vbo);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  if (clip && !t) {
    int s[4];
    screen_rect(clip_rect, s);
    glEnable(GL_SCISSOR_TEST);
    glScissor(s[0], s[1], s[2], s[3]);
  } else
    glDisable(GL_SCISSOR_TEST);
}

/* Sends what has been gathered. */
static void flush(void) {
  if (!g_n) return;
  aim(g_b.target, g_b.clip, &g_b.clip_rect);
  if (g_b.blend == SDL_BLENDMODE_NONE) {
    glDisable(GL_BLEND);
  } else {
    glEnable(GL_BLEND);
    if (g_b.blend == SDL_BLENDMODE_ADD)
      glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE);
    else
      glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  }
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, g_b.tex);
  glUniform1i(g_r.u_textured, g_b.tex != 0);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(Vert) * (size_t)g_n), g_v, GL_STREAM_DRAW);
  glDrawArrays(g_b.mode, 0, g_n);
  g_n = 0;
  g_commands++;
}

/* Room for more corners of the given kind, sending first if they cannot
   join what is waiting. */
static Vert *room(GLenum mode, GLuint tex, SDL_BlendMode blend, int count) {
  bool clip = g_r.clip && !g_r.target;
  if (g_n && (mode != g_b.mode || tex != g_b.tex || blend != g_b.blend || g_r.target != g_b.target ||
              clip != g_b.clip || (clip && memcmp(&g_r.clip_rect, &g_b.clip_rect, sizeof(SDL_Rect))) ||
              g_n + count > BATCH_MAX))
    flush();
  g_b.mode = mode, g_b.tex = tex, g_b.blend = blend, g_b.target = g_r.target, g_b.clip = clip;
  g_b.clip_rect = g_r.clip_rect;
  Vert *at = g_v + g_n;
  g_n += count;
  return at;
}

static void quad(GLuint tex, SDL_BlendMode blend, float x0, float y0, float x1, float y1, float u0, float v0,
                 float u1, float v1, const float c[4]) {
  Vert *o = room(GL_TRIANGLES, tex, blend, 6);
  const float px[6] = {x0, x1, x0, x1, x1, x0}, py[6] = {y0, y0, y1, y0, y1, y1};
  const float pu[6] = {u0, u1, u0, u1, u1, u0}, pv[6] = {v0, v0, v1, v0, v1, v1};
  for (int i = 0; i < 6; i++) {
    o[i].x = px[i], o[i].y = py[i], o[i].u = pu[i], o[i].v = pv[i];
    o[i].r = c[0], o[i].g = c[1], o[i].b = c[2], o[i].a = c[3];
  }
}

void gx_restore(void) {
  glActiveTexture(GL_TEXTURE0);
  glBlendEquation(GL_FUNC_ADD);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glDisable(GL_BLEND);
  aim(g_r.target, false, NULL);
}

bool gx_begin_custom(const SDL_Rect *where) {
  flush();
  aim(g_r.target, false, NULL);
  glEnable(GL_SCISSOR_TEST);
  if (g_r.target) {
    glViewport(where->x, where->y, where->w, where->h);
    glScissor(where->x, where->y, where->w, where->h);
  } else {
    int s[4];
    screen_rect(where, s);
    glViewport(s[0], s[1], s[2], s[3]);
    glScissor(s[0], s[1], s[2], s[3]);
  }
  g_commands++;
  return g_r.target == NULL;
}

int gx_stats(void) {
  int n = g_commands;
  g_commands = 0;
  return n;
}

GxRenderer *gx_init(const char *title, int w, int h, bool windowed, bool hidden) {
  GxRenderer *r = &g_r;
  memset(r, 0, sizeof *r);
  r->w = w, r->h = h;
#ifdef DT_APP
  (void)title, (void)windowed, (void)hidden;
  static const EGLint config_attrs[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
                                        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
  static const EGLint context_attrs[] = {EGL_CONTEXT_MAJOR_VERSION_KHR, 3, EGL_CONTEXT_MINOR_VERSION_KHR, 3,
                                         EGL_CONTEXT_OPENGL_PROFILE_MASK_KHR, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT_KHR, EGL_NONE};
  EGLint    count = 0;
  EGLConfig config = NULL;
  r->display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (r->display == EGL_NO_DISPLAY || !eglInitialize(r->display, NULL, NULL) || !eglBindAPI(EGL_OPENGL_API) ||
      !eglChooseConfig(r->display, config_attrs, &config, 1, &count) || count != 1) {
    log_msg("gx: could not start the graphics chip (EGL error 0x%x)", (unsigned)eglGetError());
    return NULL;
  }
  r->surface = eglCreateWindowSurface(r->display, config, (EGLNativeWindowType)0, NULL);
  r->context = eglCreateContext(r->display, config, EGL_NO_CONTEXT, context_attrs);
  if (r->surface == EGL_NO_SURFACE || r->context == EGL_NO_CONTEXT ||
      !eglMakeCurrent(r->display, r->surface, r->surface, r->context)) {
    log_msg("gx: could not open the screen (EGL error 0x%x)", (unsigned)eglGetError());
    return NULL;
  }
  EGLint sw = w, sh = h;
  eglQuerySurface(r->display, r->surface, EGL_WIDTH, &sw);
  eglQuerySurface(r->display, r->surface, EGL_HEIGHT, &sh);
  r->screen_w = sw, r->screen_h = sh;
#else
#ifdef DT_GLES
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
#else
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
#endif
#ifdef __ANDROID__
  const Uint32 whole = SDL_WINDOW_FULLSCREEN; /* the app has the whole screen, whatever its size */
#else
  const Uint32 whole = 0;
#endif
  r->win = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, windowed ? 1280 : w,
                            windowed ? 720 : h,
                            SDL_WINDOW_OPENGL | whole | (windowed ? SDL_WINDOW_RESIZABLE : 0) |
                                (hidden ? SDL_WINDOW_HIDDEN : 0));
  if (!r->win || !(r->ctx = SDL_GL_CreateContext(r->win))) {
    log_msg("gx: could not open an OpenGL window: %s", SDL_GetError());
    return NULL;
  }
  SDL_GL_SetSwapInterval(hidden ? 0 : 1);
  SDL_GL_GetDrawableSize(r->win, &r->screen_w, &r->screen_h);
#endif
  fit();
  log_msg("gx: OpenGL %s on %s, screen %d x %d", (const char *)glGetString(GL_VERSION),
          (const char *)glGetString(GL_RENDERER), r->screen_w, r->screen_h);

  char err[512] = "";
  r->prog = gx_compile(VS, FS, err, sizeof err);
  if (!r->prog) {
    log_msg("gx: the drawing shader did not compile: %s", err);
    return NULL;
  }
  r->u_size = glGetUniformLocation(r->prog, "size"), r->u_flip = glGetUniformLocation(r->prog, "flip");
  r->u_textured = glGetUniformLocation(r->prog, "textured");
  glGenVertexArrays(1, &r->vao);
  glBindVertexArray(r->vao);
  glGenBuffers(1, &r->vbo);
  glBindBuffer(GL_ARRAY_BUFFER, r->vbo);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vert), (void *)0);
  glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Vert), (void *)(sizeof(float) * 2));
  glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(Vert), (void *)(sizeof(float) * 4));
  glEnableVertexAttribArray(0), glEnableVertexAttribArray(1), glEnableVertexAttribArray(2);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1), glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  r->color[3] = 255;
  g_ready = true;
  return r;
}

void gx_shutdown(void) {
  if (!g_ready) return;
  g_ready = false;
#ifdef DT_APP
  eglMakeCurrent(g_r.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  eglDestroyContext(g_r.display, g_r.context);
  eglDestroySurface(g_r.display, g_r.surface);
  eglTerminate(g_r.display);
#else
  SDL_GL_DeleteContext(g_r.ctx);
  SDL_DestroyWindow(g_r.win);
#endif
}

void gx_present(GxRenderer *r) {
  flush();
#ifdef DT_APP
  eglSwapBuffers(r->display, r->surface);
#else
  SDL_GL_SwapWindow(r->win);
  SDL_GL_GetDrawableSize(r->win, &r->screen_w, &r->screen_h);
  fit();
  if (r->vw != r->screen_w || r->vh != r->screen_h) { /* keep what is beside the drawing area black */
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glClear(GL_COLOR_BUFFER_BIT);
  }
#endif
}

GxTexture *gx_create_texture(GxRenderer *r, Uint32 format, int access, int w, int h) {
  (void)r, (void)format;
  GxTexture *t = calloc(1, sizeof *t);
  if (!t) return NULL;
  make_storage(t, w, h);
  if (access == SDL_TEXTUREACCESS_TARGET && !make_target(t)) {
    gx_destroy_texture(t);
    return NULL;
  }
  return t;
}

GxTexture *gx_create_texture_from_surface(GxRenderer *r, SDL_Surface *s) {
  SDL_Surface *c = SDL_ConvertSurfaceFormat(s, SDL_PIXELFORMAT_ARGB8888, 0);
  if (!c) return NULL;
  GxTexture *t = gx_create_texture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, c->w, c->h);
  if (t) {
    gx_update_texture(t, NULL, c->pixels, c->pitch);
    /* as SDL does: a picture with see-through parts is blended by default */
    t->blend = SDL_ISPIXELFORMAT_ALPHA(s->format->format) ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE;
  }
  SDL_FreeSurface(c);
  return t;
}

void gx_destroy_texture(GxTexture *t) {
  if (!t) return;
  flush(); /* something waiting may still use it */
  if (g_r.target == t) g_r.target = NULL;
  if (t->fbo) glDeleteFramebuffers(1, &t->fbo);
  glDeleteTextures(1, &t->id);
  free(t);
}

int gx_update_texture(GxTexture *t, const SDL_Rect *rect, const void *pixels, int pitch) {
  SDL_Rect all = {0, 0, t->w, t->h};
  if (!rect) rect = &all;
  if (g_n && g_b.tex == t->id) flush();
  glBindTexture(GL_TEXTURE_2D, t->id);
#ifdef DT_GLES
  /* OpenGL ES takes red first, the app's pixels have blue first */
  uint8_t *tmp = malloc((size_t)rect->w * (size_t)rect->h * 4);
  if (!tmp) return -1;
  for (int y = 0; y < rect->h; y++) {
    const uint8_t *in  = (const uint8_t *)pixels + (size_t)y * (size_t)pitch;
    uint8_t       *out = tmp + (size_t)y * (size_t)rect->w * 4;
    for (int x = 0; x < rect->w; x++, in += 4, out += 4) out[0] = in[2], out[1] = in[1], out[2] = in[0], out[3] = in[3];
  }
  glTexSubImage2D(GL_TEXTURE_2D, 0, rect->x, rect->y, rect->w, rect->h, GL_RGBA, GL_UNSIGNED_BYTE, tmp);
  free(tmp);
#else
  glPixelStorei(GL_UNPACK_ROW_LENGTH, pitch / 4);
  glTexSubImage2D(GL_TEXTURE_2D, 0, rect->x, rect->y, rect->w, rect->h, GL_BGRA, GL_UNSIGNED_BYTE, pixels);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
#endif
  return 0;
}

int gx_set_texture_blend(GxTexture *t, SDL_BlendMode mode) {
  t->blend = mode;
  return 0;
}

int gx_set_texture_alpha(GxTexture *t, Uint8 alpha) {
  t->alpha = alpha;
  return 0;
}

unsigned gx_texture_id(GxTexture *t) {
  return t->id;
}

static void picture(GLuint id, int tw, int th, SDL_BlendMode blend, const SDL_Rect *src, const SDL_Rect *dst,
                    float alpha, bool flip) {
  SDL_Rect full = {0, 0, g_r.target ? g_r.target->w : g_r.w, g_r.target ? g_r.target->h : g_r.h}, whole = {0, 0, tw, th};
  if (!dst) dst = &full;
  if (!src) src = &whole;
  float u0 = (float)src->x / (float)tw, v0 = (float)src->y / (float)th;
  float u1 = (float)(src->x + src->w) / (float)tw, v1 = (float)(src->y + src->h) / (float)th;
  if (flip) v0 = 1 - v0, v1 = 1 - v1;
  const float c[4] = {1, 1, 1, alpha};
  quad(id, blend, (float)dst->x, (float)dst->y, (float)(dst->x + dst->w), (float)(dst->y + dst->h), u0, v0, u1, v1, c);
}

int gx_copy(GxRenderer *r, GxTexture *t, const SDL_Rect *src, const SDL_Rect *dst) {
  (void)r;
  if (!t) return -1;
  picture(t->id, t->w, t->h, t->blend, src, dst, (float)t->alpha / 255.0f, false);
  return 0;
}

void gx_draw_gl_texture(unsigned gl_texture, const SDL_Rect *dst, bool flip_y) {
  picture(gl_texture, 1, 1, SDL_BLENDMODE_NONE, &(SDL_Rect){0, 0, 1, 1}, dst, 1, flip_y);
  flush(); /* its owner may draw into it again straight away */
}

int gx_set_target(GxRenderer *r, GxTexture *t) {
  if (t && !make_target(t)) return -1;
  r->target = t;
  return 0;
}

int gx_set_color(GxRenderer *r, Uint8 red, Uint8 green, Uint8 blue, Uint8 alpha) {
  r->color[0] = red, r->color[1] = green, r->color[2] = blue, r->color[3] = alpha;
  return 0;
}

int gx_set_blend(GxRenderer *r, SDL_BlendMode mode) {
  r->blend = mode;
  return 0;
}

static void current_color(float c[4]) {
  for (int i = 0; i < 4; i++) c[i] = (float)g_r.color[i] / 255.0f;
}

int gx_fill_rect(GxRenderer *r, const SDL_Rect *rect) {
  SDL_Rect full = {0, 0, r->target ? r->target->w : r->w, r->target ? r->target->h : r->h};
  if (!rect) rect = &full;
  float c[4];
  current_color(c);
  /* solid colour is drawn without a picture: texture 0 */
  quad(0, r->blend, (float)rect->x, (float)rect->y, (float)(rect->x + rect->w), (float)(rect->y + rect->h), 0, 0, 0, 0, c);
  return 0;
}

int gx_draw_line(GxRenderer *r, int x1, int y1, int x2, int y2) {
  float c[4];
  current_color(c);
  Vert *o = room(GL_LINES, 0, r->blend, 2);
  o[0] = (Vert){(float)x1 + 0.5f, (float)y1 + 0.5f, 0, 0, c[0], c[1], c[2], c[3]};
  o[1] = (Vert){(float)x2 + 0.5f, (float)y2 + 0.5f, 0, 0, c[0], c[1], c[2], c[3]};
  return 0;
}

int gx_set_clip(GxRenderer *r, const SDL_Rect *rect) {
  r->clip = rect != NULL;
  if (rect) r->clip_rect = *rect;
  return 0;
}

/* The screen as drawn so far, top row first. For tests on a PC. */
int gx_read_pixels(GxRenderer *r, const SDL_Rect *rect, Uint32 format, void *pixels, int pitch) {
  (void)rect;
  if (format != SDL_PIXELFORMAT_BGR24 || pitch != r->w * 3 || r->screen_w != r->w || r->screen_h != r->h) return -1;
  flush();
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glFinish();
  uint8_t *px = pixels;
#ifdef DT_GLES
  uint8_t *all = malloc((size_t)r->w * (size_t)r->h * 4);
  if (!all) return -1;
  glReadPixels(0, 0, r->w, r->h, GL_RGBA, GL_UNSIGNED_BYTE, all);
  for (size_t i = 0, n = (size_t)r->w * (size_t)r->h; i < n; i++)
    px[i * 3] = all[i * 4 + 2], px[i * 3 + 1] = all[i * 4 + 1], px[i * 3 + 2] = all[i * 4];
  free(all);
#else
  glReadPixels(0, 0, r->w, r->h, GL_BGR, GL_UNSIGNED_BYTE, pixels);
#endif
  uint8_t *row = malloc((size_t)pitch);
  for (int y = 0; row && y < r->h / 2; y++) {
    uint8_t *a = px + (size_t)y * (size_t)pitch, *b = px + (size_t)(r->h - 1 - y) * (size_t)pitch;
    memcpy(row, a, (size_t)pitch), memcpy(a, b, (size_t)pitch), memcpy(b, row, (size_t)pitch);
  }
  free(row);
  return 0;
}
