/* Shared by the parts of the MilkDrop preset engine: eel.c (the equation
 * language), shader.c (the pixel shader language) and milk.c (the renderer). */
#pragma once

#include "app.h"

/* ------------------------------------------------------------------ eel.c */

#define EEL_MAXVARS   640
#define EEL_MB_BLOCKS 128
#define EEL_MB_SIZE   65536

typedef struct {
  char  *name[EEL_MAXVARS];
  double val[EEL_MAXVARS];
  int    n;
  double *mb[EEL_MB_BLOCKS]; /* megabuf, in blocks made when first touched */
  double spare;
} EelVM;

typedef struct EelNode EelNode;

double  *eel_var(EelVM *vm, const char *name);  /* lower-case name; made if new */
void     eel_vm_free(EelVM *vm);
void     eel_reset_globals(void);               /* reg00..reg99 and gmegabuf */
EelNode *eel_compile(EelVM *vm, const char *src, EelNode **owner); /* NULL on a syntax error */
void     eel_free_nodes(EelNode **owner);
void     eel_run(const EelNode *code);          /* NULL does nothing */

/* --------------------------------------------------------------- shader.c */

#define SH_BATCH   128 /* pixels worked on at a time */
#define SH_WORKERS 8   /* threads that may run a shader at once */

typedef struct {
  float time, fps, frame, progress;
  float bass, mid, treb, vol, bass_att, mid_att, treb_att, vol_att;
  float q[32];
  float aspect[4], texsize[4], rand_frame[4], rand_preset[4];
  float roam_cos[4], roam_sin[4], slow_roam_cos[4], slow_roam_sin[4];
  float hue_shader[4];
  float rot[24][12];      /* rot_s1..4, d, f, vf, uf, rand: rows of a 4x3 matrix */
  float fft[512];         /* the spectrum, about 0..1 */
  const uint32_t *main;   /* sampler_main */
  int             w, h;
  const uint32_t *blur[3];
  int             bw[3], bh[3];
} ShaderEnv;

typedef struct Shader Shader;

void    shader_init(void);
void    shader_textures_reset(void);         /* before compiling a preset's shaders */
const char *shader_texture_name(int slot);   /* an image they asked for, or NULL */
void    shader_texture_set(int slot, const uint8_t *rgba, int w, int h);
Shader *shader_compile(const char *src, char *err, size_t errn);
void    shader_free(Shader *s);
/* For the graphics chip: the shader rewritten as a GLSL fragment shader
   (malloc'd; NULL if it has no translation). tex[i] says what sampler S<i>
   reads: one of the SH_TEX_ kinds, plus the two flags. */
enum { SH_TEX_MAIN, SH_TEX_BLUR1, SH_TEX_BLUR2, SH_TEX_BLUR3, SH_TEX_NOISE_LQ, SH_TEX_NOISE_LITE, SH_TEX_NOISE_MQ,
       SH_TEX_NOISE_HQ, SH_TEX_VOL_LQ, SH_TEX_VOL_HQ, SH_TEX_USER = 32, SH_TEX_POINT = 0x100, SH_TEX_CLAMP = 0x200 };
char   *shader_glsl(const Shader *s, int tex[24], int *ntex);
const uint8_t *shader_noise(int kind, int *size, bool *volume);       /* r, g, b, a */
const uint8_t *shader_texture_pixels(int slot, int *w, int *h);        /* r, g, b, a */
bool    shader_uses(const Shader *s, const char *what); /* "blur1".."blur3", "rad", "ang" */
/* Shades n (<= SH_BATCH) pixels. u, v: the warped position (or the screen
   position, for the composite shader); uo, vo: the screen position. */
void    shader_run(const Shader *s, const ShaderEnv *env, int worker, int n, const float *u,
                   const float *v, const float *uo, const float *vo, const float *rad,
                   const float *ang, uint32_t *out);

/* --------------------------------------------------------------- milkgl.c */

bool     mgl_begin(int w, int h, int out_w, int out_h);
bool     mgl_preset(const Shader *warp, const Shader *comp, char *why, size_t whyn);
void     mgl_onto_previous(void);
void     mgl_warp(const float *gu, const float *gv, int gx, int gy, const ShaderEnv *env, bool blur, float decay, bool wrap);
void     mgl_triangle(const float a[8], const float b[8], const float c[8], bool add, bool textured);
void     mgl_line(float x0, float y0, float x1, float y1, const int c0[4], const int c1[4], bool add);
void     mgl_rect(float x0, float y0, float x1, float y1, const int c[4], bool add);
void     mgl_flush(void);
unsigned mgl_show(const ShaderEnv *env, const float plain[8]);
void     mgl_profile(bool on);
