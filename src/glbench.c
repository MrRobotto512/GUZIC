/*
 * Developer aid: times the kinds of OpenGL work GuZic does, on the machine
 * it runs on, and writes the results to the log. The console's driver is
 * quick at some things and very slow at others, and this is how to tell
 * which without seeing the screen. Run when a file named "glbench" is in the
 * data folder.
 */
#include "app.h"
#include "glx.h"

#include <stdlib.h>
#include <string.h>

static const char *VS = "#version 330 core\n"
                        "layout(location=0) in vec2 pos;\nlayout(location=1) in vec2 uv;\nout vec2 v;\n"
                        "void main() { v = uv; gl_Position = vec4(pos, 0.0, 1.0); }\n";
static const char *FS_PLAIN = "#version 330 core\nin vec2 v;\nout vec4 o;\nuniform float t;\n"
                              "void main() { o = vec4(v, 0.5 + 0.5 * sin(t), 1.0); }\n";
static const char *FS_TEX = "#version 330 core\nin vec2 v;\nout vec4 o;\nuniform sampler2D s;\nuniform float t;\n"
                            "void main() { o = vec4(texture(s, v + 0.001 * sin(t)).rgb * 0.98, 1.0); }\n";
static const char *FS_BIG = "#version 330 core\nin vec2 v;\nout vec4 o;\nuniform sampler2D s;\nuniform float E[880];\n"
                            "void main() { o = vec4(texture(s, v).rgb * E[3] + E[700], 1.0); }\n";

static double now_ms(void) {
  return (double)SDL_GetPerformanceCounter() * 1000.0 / (double)SDL_GetPerformanceFrequency();
}

static void make(GLuint *tex, GLuint *fbo, int w, int h) {
  glGenTextures(1, tex);
  glBindTexture(GL_TEXTURE_2D, *tex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glGenFramebuffers(1, fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *tex, 0);
}

#define TIME(label, reps, ...)                                                                   \
  do {                                                                                           \
    glFinish();                                                                                  \
    double t0_ = now_ms();                                                                       \
    for (int rep = 0; rep < (reps); rep++) { __VA_ARGS__; }                                            \
    double mid_ = now_ms();                                                                      \
    glFinish();                                                                                  \
    double end_ = now_ms();                                                                      \
    log_msg("glbench: %-46s %7.2f ms each (%.2f to ask, %.2f waiting for the chip)", label,      \
            (end_ - t0_) / (reps), (mid_ - t0_) / (reps), (end_ - mid_) / (reps));               \
  } while (0)

void gl_benchmark(int screen_w, int screen_h) {
  char   err[300] = "";
  GLuint plain = gx_compile(VS, FS_PLAIN, err, sizeof err), tex = gx_compile(VS, FS_TEX, err, sizeof err);
  GLuint big = gx_compile(VS, FS_BIG, err, sizeof err);
  if (!plain || !tex || !big) {
    log_msg("glbench: a shader did not compile: %s", err);
    return;
  }
  static const float quad[] = {-1, -1, 0, 0, 1, -1, 1, 0, -1, 1, 0, 1, 1, 1, 1, 1};
  GLuint vao, vbo, a, fa, b, fb, small[3], fsmall[3];
  glGenVertexArrays(1, &vao);
  glBindVertexArray(vao);
  glGenBuffers(1, &vbo);
  glBindBuffer(GL_ARRAY_BUFFER, vbo);
  glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
  glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);
  glEnableVertexAttribArray(0), glEnableVertexAttribArray(1);
  make(&a, &fa, 1280, 720), make(&b, &fb, 1280, 720);
  for (int i = 0; i < 3; i++) make(&small[i], &fsmall[i], 640 >> i, 360 >> i);
  glDisable(GL_BLEND), glDisable(GL_SCISSOR_TEST), glDisable(GL_DEPTH_TEST);
  glActiveTexture(GL_TEXTURE0);
  float     t = 0;
  static float env[880];
  uint32_t *pixels = calloc(1280 * 720, 4);

#define SCREEN() (glBindFramebuffer(GL_FRAMEBUFFER, 0), glViewport(0, 0, screen_w, screen_h))
#define INTO(f, w, h) (glBindFramebuffer(GL_FRAMEBUFFER, f), glViewport(0, 0, w, h))
#define DRAW() glDrawArrays(GL_TRIANGLE_STRIP, 0, 4)

  log_msg("glbench: starting; screen %d x %d", screen_w, screen_h);
  glUseProgram(plain);
  GLint ut = glGetUniformLocation(plain, "t");
  TIME("1 plain quad to the screen", 20, (SCREEN(), glUniform1f(ut, t += 0.1f), DRAW()));
  TIME("100 plain quads to the screen", 5, { SCREEN(); for (int i = 0; i < 100; i++) { glUniform1f(ut, t += 0.1f); DRAW(); } });
  TIME("1 plain quad into a 1280x720 picture", 20, (INTO(fa, 1280, 720), glUniform1f(ut, t += 0.1f), DRAW()));
  TIME("the same picture again, without leaving it", 20, (glUniform1f(ut, t += 0.1f), DRAW()));

  glUseProgram(tex);
  GLint us = glGetUniformLocation(tex, "s"), ut2 = glGetUniformLocation(tex, "t");
  glUniform1i(us, 0);
  TIME("a 1280x720 picture shown on the screen", 20, (SCREEN(), glBindTexture(GL_TEXTURE_2D, a), glUniform1f(ut2, t += 0.1f), DRAW()));
  TIME("picture A drawn into picture B", 20, (INTO(fb, 1280, 720), glBindTexture(GL_TEXTURE_2D, a), glUniform1f(ut2, t += 0.1f), DRAW()));
  TIME("A into B then B into A (feedback, 2 steps)", 20, {
    INTO(fb, 1280, 720), glBindTexture(GL_TEXTURE_2D, a), DRAW();
    INTO(fa, 1280, 720), glBindTexture(GL_TEXTURE_2D, b), DRAW();
  });
  TIME("draw into A, then show A on the screen", 20, {
    INTO(fa, 1280, 720), glBindTexture(GL_TEXTURE_2D, b), DRAW();
    SCREEN(), glBindTexture(GL_TEXTURE_2D, a), DRAW();
  });
  TIME("3 shrinking pictures in a chain (the blurs)", 20, {
    GLuint from = a;
    for (int i = 0; i < 3; i++) { INTO(fsmall[i], 640 >> i, 360 >> i); glBindTexture(GL_TEXTURE_2D, from); DRAW(); from = small[i]; }
  });
  TIME("copy A to the screen with glBlitFramebuffer", 10, {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fa), glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glBlitFramebuffer(0, 0, 1280, 720, 0, screen_h, screen_w, 0, GL_COLOR_BUFFER_BIT, GL_LINEAR);
  });
  TIME("fill a 512x256 picture from memory", 20, (glBindTexture(GL_TEXTURE_2D, small[0]), glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 512, 256, GL_RGBA, GL_UNSIGNED_BYTE, pixels)));
  TIME("fill a 1280x720 picture from memory", 10, (glBindTexture(GL_TEXTURE_2D, a), glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1280, 720, GL_RGBA, GL_UNSIGNED_BYTE, pixels)));
  TIME("send 2000 corners (glBufferData) and draw", 20, {
    SCREEN(), glUseProgram(plain);
    GLuint tmp;
    glGenBuffers(1, &tmp), glBindBuffer(GL_ARRAY_BUFFER, tmp);
    glBufferData(GL_ARRAY_BUFFER, 2000 * 16, pixels, GL_STREAM_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, vbo), glDeleteBuffers(1, &tmp), DRAW();
  });
  glUseProgram(big);
  GLint ue = glGetUniformLocation(big, "E");
  glUniform1i(glGetUniformLocation(big, "s"), 0);
  TIME("a shader given 880 numbers, into picture B", 20, (INTO(fb, 1280, 720), glBindTexture(GL_TEXTURE_2D, a), glUniform1fv(ue, 880, env), DRAW()));
  TIME("clear a 1280x720 picture", 20, (INTO(fa, 1280, 720), glClear(GL_COLOR_BUFFER_BIT)));
  log_msg("glbench: finished (GL error 0x%x)", (unsigned)glGetError());

  free(pixels);
  glDeleteTextures(1, &a), glDeleteTextures(1, &b), glDeleteTextures(3, small);
  glDeleteFramebuffers(1, &fa), glDeleteFramebuffers(1, &fb), glDeleteFramebuffers(3, fsmall);
  glDeleteProgram(plain), glDeleteProgram(tex), glDeleteProgram(big);
  glDeleteBuffers(1, &vbo), glDeleteVertexArrays(1, &vao);
  gx_restore();
}
