/*
 * MilkDrop 2 and 3 presets describe their look in pixel shaders: small
 * programs in Microsoft's HLSL that a graphics chip runs for every pixel.
 * GuZic draws without a graphics chip, so this file runs those programs
 * itself: it reads the HLSL, and works it out for a batch of pixels at a
 * time, one operation over the whole batch, which is what lets an
 * interpreter keep up.
 *
 * What is understood: the float, vector and small matrix types, swizzles,
 * the usual operators, if/else, for and while loops, user functions, simple
 * #define macros, MilkDrop's built-in names (time, bass, q1..q32, the rot_
 * matrices, ...), and its textures: the picture itself, its three blurred
 * copies and the noise textures. Presets that load their own image files are
 * turned down when they are compiled.
 */
#include "milk.h"
#include "glsl.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NB        SH_BATCH
#define MAX_SLOTS 2048 /* floats of variables, per pixel */
#define TMP_COMPS 8192 /* floats of scratch space, per pixel */

typedef struct {
  uint8_t n, rows, cols; /* n values; rows > 0 for a matrix */
} Ty;

static Ty tyv(int n) {
  Ty t = {(uint8_t)n, 0, 0};
  return t;
}

/* ------------------------------------------------------------------ tokens */

enum { T_EOF, T_ID, T_NUM, T_P };

typedef struct {
  uint8_t t;
  float   num;
  char    s[48];
} Tok;

typedef struct {
  Tok *v;
  int  n, cap;
} TokVec;

static void tv_push(TokVec *v, const Tok *t) {
  if (v->n == v->cap) v->cap = v->cap ? v->cap * 2 : 256, v->v = realloc(v->v, (size_t)v->cap * sizeof(Tok));
  v->v[v->n++] = *t;
}

typedef struct {
  char   name[48];
  int    nparams; /* -1: no parameter list */
  char   params[8][32];
  TokVec body;
} Macro;

/* -------------------------------------------------------------------- tree */

enum {
  N_CONST, N_VAR, N_UNI, N_CONST4, N_SWIZ, N_NEG, N_NOT, N_BIN, N_SEL, N_CALL, N_UCALL, N_CTOR,
  N_CAST, N_ASSIGN, N_TEX, N_ROW, N_TEXSIZE,
  S_EXPR, S_IF, S_LOOP, S_BLOCK, S_RETURN, S_BREAK
};
enum { B_ADD, B_SUB, B_MUL, B_DIV, B_MOD, B_LT, B_GT, B_LE, B_GE, B_EQ, B_NE, B_AND, B_OR };
enum {
  F_SIN, F_COS, F_TAN, F_ASIN, F_ACOS, F_ATAN, F_SQRT, F_RSQRT, F_EXP, F_EXP2, F_LOG, F_LOG2,
  F_LOG10, F_ABS, F_SIGN, F_FLOOR, F_CEIL, F_FRAC, F_ROUND, F_TRUNC, F_SAT, F_RAD, F_DEG, F_SINH,
  F_COSH, F_TANH, F_ZERO, /* one argument, value by value */
  F_ATAN2, F_POW, F_MIN, F_MAX, F_FMOD, F_STEP, /* two */
  F_LERP, F_CLAMP, F_SMOOTH,                    /* three */
  F_DOT, F_LENGTH, F_DISTANCE, F_NORMALIZE, F_CROSS, F_REFLECT, F_ANY, F_ALL, F_MUL, F_FFT, F_FFT_HZ
};
enum { TEX_MAIN, TEX_BLUR1, TEX_BLUR2, TEX_BLUR3, TEX_NOISE_LQ, TEX_NOISE_LITE, TEX_NOISE_MQ,
       TEX_NOISE_HQ, TEX_VOL_LQ, TEX_VOL_HQ };
#define TEX_USER  32 /* and up: one of the preset's own images */
#define TEX_POINT 0x100
#define TEX_CLAMP 0x200

/* The images the loaded preset's shaders ask for by name. milk.c finds the
   files and hands the pixels over. */
#define USER_TEX 16
static struct {
  char           name[48];
  const uint8_t *px; /* r, g, b, a */
  int            w, h;
} g_user[USER_TEX];

void shader_textures_reset(void) {
  memset(g_user, 0, sizeof g_user);
}
const char *shader_texture_name(int slot) {
  return slot >= 0 && slot < USER_TEX && g_user[slot].name[0] ? g_user[slot].name : NULL;
}
void shader_texture_set(int slot, const uint8_t *rgba, int w, int h) {
  if (slot >= 0 && slot < USER_TEX) g_user[slot].px = rgba, g_user[slot].w = w, g_user[slot].h = h;
}
static int user_slot(const char *name) {
  for (int i = 0; i < USER_TEX; i++) {
    if (!strcasecmp(g_user[i].name, name)) return i;
    if (!g_user[i].name[0]) {
      snprintf(g_user[i].name, sizeof g_user[i].name, "%s", name);
      return i;
    }
  }
  return -1;
}

typedef struct Node {
  uint8_t      op, sub;
  Ty           ty;
  struct Node *a, *b, *c, *next; /* next: the following statement */
  struct Node **args;
  int          nargs;
  int          slot; /* variable: where it lives; uniform: where in ShaderEnv */
  uint8_t      sw[4];
  float        k[4];
  int          fn;
  struct Node *all; /* every node of the shader, for freeing */
} Node;

typedef struct {
  char name[48];
  int  kind; /* 0 variable, 1 uniform, 2 constant, 3 texture */
  int  slot;
  Ty   ty;
  float k[4];
  int  depth;
} Sym;

typedef struct {
  char  name[48];
  Ty    ret;
  int   ret_slot, nparams;
  int   pslot[8];
  Ty    pty[8];
  Node *body;
} Func;

typedef struct {
  int slot;
  Ty  ty;
} VarInfo;

struct Shader {
  Node *all, *init, *body;
  VarInfo *vars; /* every variable, for the translation to GLSL */
  int   nvars, capvars;
  int   nslots;
  bool  blur[3], rad, ang;
  Func *funcs;
  int   nfuncs;
};

/* ------------------------------------------------------------- the compiler */

static struct {
  TokVec  toks;
  int     pos;
  char    err[320];
  bool    failed;
  Sym    *syms;
  int     nsyms, capsyms, depth;
  Func    funcs[64];
  int     nfuncs;
  Func   *cur_fn;
  Macro   macros[160];
  int     nmacros;
  int     nslots;
  Node   *all, **init_tail;
  Shader *sh;
} C;

static void fail(const char *fmt, const char *what) {
  if (C.failed) return;
  C.failed = true;
  int n = snprintf(C.err, sizeof C.err, fmt, what);
  /* and where: the few words before that point */
  n += snprintf(C.err + n, sizeof C.err - (size_t)n, " (near:");
  for (int i = C.pos - 7; i < C.pos + 1 && n < (int)sizeof C.err - 60; i++) {
    if (i < 0 || i >= C.toks.n) continue;
    const Tok *t = &C.toks.v[i];
    if (t->t == T_NUM)
      n += snprintf(C.err + n, sizeof C.err - (size_t)n, " %g", t->num);
    else
      n += snprintf(C.err + n, sizeof C.err - (size_t)n, " %s", t->s);
  }
  snprintf(C.err + n, sizeof C.err - (size_t)n, ")");
}

static Node *mk(int op, Ty ty) {
  Node *n = calloc(1, sizeof *n);
  n->op = (uint8_t)op, n->ty = ty;
  n->all = C.all, C.all = n;
  return n;
}

static Node *konst(float v) {
  Node *n = mk(N_CONST, tyv(1));
  n->k[0] = v;
  return n;
}

/* Turns source text into tokens, taking #define lines out as macros. */
static void lex(const char *s, TokVec *out, bool in_define) {
  bool line_start = true;
  while (*s) {
    if (*s == '\n') {
      if (in_define) return;
      line_start = true, s++;
      continue;
    }
    if (isspace((unsigned char)*s)) {
      s++;
      continue;
    }
    if (s[0] == '/' && s[1] == '/') {
      while (*s && *s != '\n') s++;
      continue;
    }
    if (s[0] == '/' && s[1] == '*') {
      s += 2;
      while (*s && !(s[0] == '*' && s[1] == '/')) s++;
      if (*s) s += 2;
      continue;
    }
    if (*s == '#' && line_start && !in_define) {
      s++;
      while (*s == ' ' || *s == '\t') s++;
      const char *eol = s + strcspn(s, "\n");
      if (!strncmp(s, "define", 6) && isspace((unsigned char)s[6]) && C.nmacros < 160) {
        s += 6;
        while (*s == ' ' || *s == '\t') s++;
        Macro *m = &C.macros[C.nmacros];
        memset(m, 0, sizeof *m);
        int n = 0;
        while (isalnum((unsigned char)*s) || *s == '_') {
          if (n < 47) m->name[n++] = *s;
          s++;
        }
        m->nparams = -1;
        if (*s == '(') { /* directly after the name: it takes arguments */
          s++, m->nparams = 0;
          while (*s && *s != ')' && s < eol) {
            while (*s == ' ' || *s == ',') s++;
            int k = 0;
            while (isalnum((unsigned char)*s) || *s == '_') {
              if (k < 31 && m->nparams < 8) m->params[m->nparams][k++] = *s;
              s++;
            }
            if (k && m->nparams < 8) m->nparams++;
            while (*s == ' ') s++;
          }
          if (*s == ')') s++;
        }
        if (n) {
          char *body = strndup(s, (size_t)(eol - s));
          lex(body, &m->body, true);
          free(body);
          C.nmacros++;
        }
      }
      s = eol;
      continue;
    }
    line_start = false;
    Tok t;
    memset(&t, 0, sizeof t);
    if (isdigit((unsigned char)*s) || (*s == '.' && isdigit((unsigned char)s[1]))) {
      char *e;
      t.t   = T_NUM;
      t.num = strtof(s, &e);
      if (e == s) e = (char *)s + 1;
      s = e;
      while (*s == 'f' || *s == 'F' || *s == 'h' || *s == 'H' || *s == 'u' || *s == 'U' || *s == 'l' || *s == 'L') s++;
    } else if (isalpha((unsigned char)*s) || *s == '_') {
      int n = 0;
      t.t   = T_ID;
      while (isalnum((unsigned char)*s) || *s == '_') {
        if (n < 47) t.s[n++] = *s;
        s++;
      }
    } else {
      static const char *two[] = {"==", "!=", "<=", ">=", "&&", "||", "+=", "-=", "*=", "/=", "%=", "++", "--"};
      t.t    = T_P;
      t.s[0] = *s;
      for (size_t i = 0; i < sizeof two / sizeof two[0]; i++)
        if (s[0] == two[i][0] && s[1] == two[i][1]) t.s[1] = s[1];
      s += t.s[1] ? 2 : 1;
    }
    tv_push(out, &t);
  }
}

static const Macro *find_macro(const char *name) {
  for (int i = C.nmacros - 1; i >= 0; i--)
    if (!strcmp(C.macros[i].name, name)) return &C.macros[i];
  return NULL;
}

/* Copies tokens to `out`, replacing macro names by what they stand for. What
   a macro turns into is read again together with what follows it, so that
   "#define GP GetPixel" followed by "GP(uv)" works. */
static void expand(const Tok *in, int n, TokVec *out) {
  TokVec w = {0};
  for (int i = 0; i < n; i++) tv_push(&w, &in[i]);
  int budget = 200000; /* a macro that names itself would otherwise never end */
  for (int i = 0; i < w.n;) {
    const Macro *m = w.v[i].t == T_ID && w.v[i].num == 0 ? find_macro(w.v[i].s) : NULL;
    bool         call = m && m->nparams >= 0;
    if (!m || (call && !(i + 1 < w.n && w.v[i + 1].t == T_P && w.v[i + 1].s[0] == '(')) || --budget < 0) {
      tv_push(out, &w.v[i++]);
      continue;
    }
    int start[9], end[9], argc = 0, level = 0, j = i;
    if (call) {
      j = i + 2, start[0] = j;
      for (; j < w.n; j++) {
        if (w.v[j].t == T_P && w.v[j].s[0] == '(') level++;
        if (w.v[j].t == T_P && w.v[j].s[0] == ')') {
          if (level == 0) break;
          level--;
        }
        if (w.v[j].t == T_P && w.v[j].s[0] == ',' && level == 0 && argc < 7) {
          end[argc++] = j;
          start[argc] = j + 1;
        }
      }
      end[argc++] = j;
    }
    TokVec sub = {0};
    for (int b = 0; b < m->body.n; b++) {
      int p = -1;
      if (call && m->body.v[b].t == T_ID)
        for (int k = 0; k < m->nparams; k++)
          if (!strcmp(m->body.v[b].s, m->params[k])) p = k;
      if (p >= 0 && p < argc)
        for (int k = start[p]; k < end[p]; k++) tv_push(&sub, &w.v[k]);
      else {
        Tok t = m->body.v[b];
        if (t.t == T_ID && !strcmp(t.s, m->name)) t.num = 1; /* its own name is left alone */
        tv_push(&sub, &t);
      }
    }
    /* put the replacement where the macro (and its arguments) stood */
    TokVec next = {0};
    for (int k = 0; k < i; k++) tv_push(&next, &w.v[k]);
    for (int k = 0; k < sub.n; k++) tv_push(&next, &sub.v[k]);
    for (int k = j + 1; k < w.n; k++) tv_push(&next, &w.v[k]);
    free(sub.v), free(w.v);
    w = next;
  }
  free(w.v);
}

static const Tok *peek(void) {
  static const Tok eof = {T_EOF, 0, ""};
  return C.pos < C.toks.n ? &C.toks.v[C.pos] : &eof;
}
static const Tok *peek2(int k) {
  static const Tok eof = {T_EOF, 0, ""};
  return C.pos + k < C.toks.n ? &C.toks.v[C.pos + k] : &eof;
}
static bool is_p(const Tok *t, const char *s) {
  return t->t == T_P && !strcmp(t->s, s);
}
static bool accept(const char *s) {
  if (!is_p(peek(), s)) return false;
  C.pos++;
  return true;
}
static void expect(const char *s) {
  if (!accept(s)) fail("expected '%s'", s);
}

/* "float3", "float2x2", "int", ... */
static bool type_name(const char *s, Ty *out) {
  static const char *base[] = {"float", "half", "double", "int", "uint", "bool"};
  for (size_t i = 0; i < sizeof base / sizeof base[0]; i++) {
    size_t len = strlen(base[i]);
    if (strncmp(s, base[i], len)) continue;
    const char *r = s + len;
    if (!*r) return *out = tyv(1), true;
    if (r[0] >= '1' && r[0] <= '4' && !r[1]) return *out = tyv(r[0] - '0'), true;
    if (r[0] >= '1' && r[0] <= '4' && r[1] == 'x' && r[2] >= '1' && r[2] <= '4' && !r[3]) {
      out->rows = (uint8_t)(r[0] - '0'), out->cols = (uint8_t)(r[2] - '0');
      out->n    = (uint8_t)(out->rows * out->cols);
      return true;
    }
  }
  return false;
}

static bool is_qualifier(const char *s) {
  return !strcmp(s, "const") || !strcmp(s, "static") || !strcmp(s, "uniform") || !strcmp(s, "in") ||
         !strcmp(s, "out") || !strcmp(s, "inout") || !strcmp(s, "extern");
}

static Sym *add_sym(const char *name, int kind, Ty ty) {
  if (C.nsyms == C.capsyms) C.capsyms = C.capsyms ? C.capsyms * 2 : 256, C.syms = realloc(C.syms, (size_t)C.capsyms * sizeof(Sym));
  Sym *s = &C.syms[C.nsyms++];
  memset(s, 0, sizeof *s);
  snprintf(s->name, sizeof s->name, "%s", name);
  s->kind = kind, s->ty = ty, s->depth = C.depth;
  if (kind == 0) {
    s->slot = C.nslots;
    if (C.sh) {
      Shader *sh = C.sh;
      if (sh->nvars == sh->capvars) sh->capvars = sh->capvars ? sh->capvars * 2 : 64, sh->vars = realloc(sh->vars, (size_t)sh->capvars * sizeof(VarInfo));
      sh->vars[sh->nvars].slot = s->slot, sh->vars[sh->nvars].ty = ty, sh->nvars++;
    }
    C.nslots += ty.n;
    if (C.nslots > MAX_SLOTS) fail("too many variables%s", "");
  }
  return s;
}

static Sym *find_sym(const char *name) {
  for (int i = C.nsyms - 1; i >= 0; i--)
    if (!strcmp(C.syms[i].name, name)) return &C.syms[i];
  return NULL;
}

static void pop_scope(void) {
  while (C.nsyms && C.syms[C.nsyms - 1].depth >= C.depth) C.nsyms--;
  C.depth--;
}

static Node *p_expr(void);
static Node *p_unary(void);
static Node *p_statement(void);

static Ty wider(Ty a, Ty b) {
  if (a.n == 1) return b;
  if (b.n == 1) return a;
  return a.n < b.n ? a : b;
}

static const struct {
  const char *name;
  int         fn, args;
} FUNCS[] = {
    {"sin", F_SIN, 1},     {"cos", F_COS, 1},     {"tan", F_TAN, 1},       {"asin", F_ASIN, 1},
    {"acos", F_ACOS, 1},   {"atan", F_ATAN, 1},   {"sqrt", F_SQRT, 1},     {"rsqrt", F_RSQRT, 1},
    {"exp", F_EXP, 1},     {"exp2", F_EXP2, 1},   {"log", F_LOG, 1},       {"log2", F_LOG2, 1},
    {"log10", F_LOG10, 1}, {"abs", F_ABS, 1},     {"sign", F_SIGN, 1},     {"floor", F_FLOOR, 1},
    {"ceil", F_CEIL, 1},   {"frac", F_FRAC, 1},   {"round", F_ROUND, 1},   {"trunc", F_TRUNC, 1},
    {"saturate", F_SAT, 1}, {"radians", F_RAD, 1}, {"degrees", F_DEG, 1},  {"sinh", F_SINH, 1},
    {"cosh", F_COSH, 1},   {"tanh", F_TANH, 1},   {"ddx", F_ZERO, 1},      {"ddy", F_ZERO, 1},
    {"fwidth", F_ZERO, 1}, {"atan2", F_ATAN2, 2}, {"pow", F_POW, 2},       {"min", F_MIN, 2},
    {"max", F_MAX, 2},     {"fmod", F_FMOD, 2},   {"step", F_STEP, 2},     {"lerp", F_LERP, 3},
    {"clamp", F_CLAMP, 3}, {"smoothstep", F_SMOOTH, 3}, {"dot", F_DOT, 2}, {"length", F_LENGTH, 1},
    {"distance", F_DISTANCE, 2}, {"normalize", F_NORMALIZE, 1}, {"cross", F_CROSS, 2},
    {"reflect", F_REFLECT, 2}, {"any", F_ANY, 1}, {"all", F_ALL, 1},       {"mul", F_MUL, 2},
    {"get_fft", F_FFT, 1}, {"get_fft_hz", F_FFT_HZ, 1},
};

static int tex_id(const char *name) {
  if (strncmp(name, "sampler_", 8)) return -1;
  const char *r = name + 8;
  int         flags = 0;
  char        f = (char)tolower((unsigned char)r[0]), w = (char)tolower((unsigned char)r[1]);
  if ((f == 'f' || f == 'p') && (w == 'w' || w == 'c') && r[2] == '_') {
    flags = (f == 'p' ? TEX_POINT : 0) | (w == 'c' ? TEX_CLAMP : 0);
    r += 3;
  }
  static const char *names[] = {"main", "blur1", "blur2", "blur3", "noise_lq", "noise_lq_lite",
                                "noise_mq", "noise_hq", "noisevol_lq", "noisevol_hq"};
  for (int i = 0; i < 10; i++)
    if (!strcmp(r, names[i])) return i | flags;
  int slot = *r ? user_slot(r) : -1;
  return slot < 0 ? -1 : (TEX_USER + slot) | flags;
}

static Node *p_call(const char *name) { /* after "name(" */
  Node *args[16];
  int   argc = 0;
  if (!strcmp(name, "tex2D") || !strcmp(name, "tex3D") || !strcmp(name, "tex2Dlod") || !strcmp(name, "tex2Dbias")) {
    const Tok *t  = peek();
    int        id = t->t == T_ID ? tex_id(t->s) : -1;
    if (id < 0) fail("\"%s\" is not an image", t->s);
    C.pos++;
    expect(",");
    Node *n = mk(N_TEX, tyv(4));
    n->fn   = id < 0 ? 0 : id;
    n->a    = p_expr();
    while (accept(",")) p_expr(); /* gradients or a level: not used */
    expect(")");
    int kind = n->fn & 0xFF;
    if (kind >= TEX_BLUR1 && kind <= TEX_BLUR3) C.sh->blur[kind - TEX_BLUR1] = true;
    return n;
  }
  if (!accept(")")) {
    do {
      Node *a = p_expr();
      if (argc < 16) args[argc++] = a;
    } while (accept(","));
    expect(")");
  }
  for (int i = 0; i < C.nfuncs; i++) {
    Func *f = &C.funcs[i];
    if (strcmp(f->name, name) || f->nparams != argc) continue;
    Node *n  = mk(N_UCALL, f->ret);
    n->fn    = i;
    n->nargs = argc;
    n->args  = malloc(sizeof(Node *) * (size_t)(argc ? argc : 1));
    memcpy(n->args, args, sizeof(Node *) * (size_t)argc);
    return n;
  }
  for (size_t i = 0; i < sizeof FUNCS / sizeof FUNCS[0]; i++) {
    if (strcmp(FUNCS[i].name, name)) continue;
    if (argc != FUNCS[i].args) {
      fail("wrong number of values for %s", name);
      return konst(0);
    }
    int  fn = FUNCS[i].fn;
    Ty   ty = args[0]->ty;
    if (argc >= 2) ty = wider(ty, args[1]->ty);
    if (argc >= 3) ty = wider(ty, args[2]->ty);
    if (fn == F_DOT || fn == F_LENGTH || fn == F_DISTANCE || fn == F_ANY || fn == F_ALL) ty = tyv(1);
    if (fn == F_CROSS) ty = tyv(3);
    if (fn == F_NORMALIZE) ty = tyv(args[0]->ty.n);
    if (fn == F_REFLECT) ty = tyv(args[0]->ty.n < args[1]->ty.n ? args[0]->ty.n : args[1]->ty.n);
    if (fn == F_MUL) {
      Ty a = args[0]->ty, b = args[1]->ty;
      if (!a.rows && b.rows) { /* row vector times matrix */
        if (a.n < b.rows) fail("mul: vector too short%s", "");
        ty = tyv(b.cols);
      } else if (a.rows && !b.rows) {
        if (b.n < a.cols && b.n != 1) fail("mul: vector too short%s", "");
        ty = b.n == 1 ? a : tyv(a.rows);
      } else if (a.rows && b.rows) {
        if (a.cols != b.rows) fail("mul: matrices do not fit%s", "");
        ty.rows = a.rows, ty.cols = b.cols, ty.n = (uint8_t)(a.rows * b.cols);
      }
    }
    Node *n = mk(N_CALL, ty);
    n->fn   = fn;
    n->a = args[0], n->b = argc > 1 ? args[1] : NULL, n->c = argc > 2 ? args[2] : NULL;
    return n;
  }
  fail("unknown function %s", name);
  return konst(0);
}

static Node *p_ctor(Ty ty) { /* after "floatN(" */
  Node *n = mk(N_CTOR, ty);
  Node *args[16];
  int   argc = 0, total = 0;
  do {
    Node *a = p_expr();
    if (argc < 16) args[argc++] = a, total += a->ty.n;
  } while (accept(","));
  expect(")");
  if (total < ty.n && !(argc == 1 && args[0]->ty.n == 1)) fail("too few values in a %s", "constructor");
  n->nargs = argc;
  n->args  = malloc(sizeof(Node *) * (size_t)argc);
  memcpy(n->args, args, sizeof(Node *) * (size_t)argc);
  return n;
}

static Node *swizzle(Node *a, const char *s) {
  int len = (int)strlen(s);
  if (len < 1 || len > 4 || a->ty.rows) {
    fail("cannot take .%s", s);
    return a;
  }
  Node *n = mk(N_SWIZ, tyv(len));
  n->a    = a;
  for (int i = 0; i < len; i++) {
    static const char sets[] = "xyzwrgbastpq";
    const char       *at     = strchr(sets, s[i]);
    int               idx    = at && s[i] ? (int)(at - sets) % 4 : 9;
    if (idx >= a->ty.n) {
      fail("cannot take .%s", s);
      idx = 0;
    }
    n->sw[i] = (uint8_t)idx;
  }
  return n;
}

/* The variable an expression names, for assigning to: its slot and which of
   its values. False if it is not something that can be assigned. */
static bool target(const Node *x, int *slot, uint8_t idx[4], int *n) {
  if (x->op == N_VAR) {
    if (x->ty.n > 4 && x->ty.rows == 0) return false;
    *slot = x->slot, *n = x->ty.n;
    for (int i = 0; i < 4; i++) idx[i] = (uint8_t)i;
    return true;
  }
  if (x->op == N_SWIZ) {
    uint8_t inner[4];
    int     m;
    if (!target(x->a, slot, inner, &m) || m > 4) return false;
    *n = x->ty.n;
    for (int i = 0; i < x->ty.n; i++) idx[i] = inner[x->sw[i]];
    return true;
  }
  return false;
}

static Node *mk_assign(Node *l, Node *r, int op);

/* A shader may write to a built-in such as q7 or time. It then gets its own
   copy, set from the real one before the shader starts, and uses that from
   here on. */
static void own_copy(Node *l) {
  const char *name = NULL;
  for (int i = 0; i < C.nsyms; i++)
    if (C.syms[i].kind == 1 && C.syms[i].slot == l->slot && C.syms[i].ty.n == l->ty.n) name = C.syms[i].name;
  if (!name || !C.init_tail) return;
  Node *from = mk(N_UNI, l->ty), *to = mk(N_VAR, l->ty), *st = mk(S_EXPR, tyv(1));
  from->slot = l->slot;
  Sym *s     = add_sym(name, 0, l->ty);
  s->depth   = 0;
  to->slot   = s->slot;
  st->a      = mk_assign(to, from, -1);
  *C.init_tail = st, C.init_tail = &st->next;
  l->op = N_VAR, l->slot = s->slot;
}

static Node *mk_assign(Node *l, Node *r, int op) { /* op: -1 for plain = */
  if (l->op == N_UNI && !l->ty.rows) own_copy(l);
  if (l->op == N_SWIZ && l->a->op == N_UNI) own_copy(l->a);
  Node *n = mk(N_ASSIGN, l->ty);
  n->a = r, n->b = l, n->sub = (uint8_t)(op + 1);
  int     cnt;
  uint8_t idx[4] = {0, 1, 2, 3};
  if (l->op == N_VAR && l->ty.n > 4) { /* a whole matrix */
    n->slot = l->slot, n->fn = l->ty.n;
    if (r->ty.n != l->ty.n && r->ty.n != 1) fail("matrix sizes differ%s", "");
    return n;
  }
  if (!target(l, &n->slot, idx, &cnt)) {
    fail("cannot assign to that%s", "");
    return n;
  }
  memcpy(n->sw, idx, 4);
  n->fn = cnt;
  return n;
}

static Node *p_primary(void) {
  const Tok *t = peek();
  if (t->t == T_NUM) return C.pos++, konst(t->num);
  if (accept("(")) {
    Node *e = p_expr();
    while (accept(",")) e = p_expr(); /* the comma operator: the last value */
    expect(")");
    return e;
  }
  if (t->t == T_ID) {
    char name[48];
    snprintf(name, sizeof name, "%s", t->s);
    C.pos++;
    Ty ty;
    if (is_p(peek(), "(")) {
      C.pos++;
      if (type_name(name, &ty)) return p_ctor(ty);
      return p_call(name);
    }
    if (!strcmp(name, "true")) return konst(1);
    if (!strcmp(name, "false")) return konst(0);
    Sym *s = find_sym(name);
    if (!s && !strncmp(name, "texsize_", 8)) { /* the size of one of the preset's images */
      Node *n = mk(N_TEXSIZE, tyv(4));
      n->fn   = user_slot(name + 8);
      return n;
    }
    if (!s) {
      fail("unknown name %s", name);
      return konst(0);
    }
    if (s->kind == 2) {
      Node *n = mk(N_CONST4, s->ty);
      memcpy(n->k, s->k, sizeof n->k);
      return n;
    }
    Node *n = mk(s->kind == 1 ? N_UNI : N_VAR, s->ty);
    n->slot = s->slot;
    if (!strcmp(name, "rad")) C.sh->rad = true;
    if (!strcmp(name, "ang")) C.sh->ang = true;
    return n;
  }
  fail("unexpected '%s'", t->t == T_EOF ? "end" : t->s);
  C.pos++;
  return konst(0);
}

static Node *p_postfix(void) {
  Node *e = p_primary();
  for (;;) {
    if (accept(".")) {
      const Tok *t = peek();
      if (t->t != T_ID) {
        fail("bad member%s", "");
        return e;
      }
      C.pos++;
      e = swizzle(e, t->s);
    } else if (accept("[")) {
      const Tok *t = peek();
      if (t->t != T_NUM || !is_p(peek2(1), "]")) {
        fail("only fixed positions can be picked with [ ]%s", "");
        return e;
      }
      C.pos += 2;
      if (e->ty.rows) { /* a row of a matrix */
        Node *n = mk(N_ROW, tyv(e->ty.cols));
        n->a = e, n->fn = (int)t->num < e->ty.rows ? (int)t->num : 0;
        e = n;
      } else {
        char s[2] = {"xyzw"[(int)t->num & 3], 0};
        e         = swizzle(e, s);
      }
    } else if (is_p(peek(), "++") || is_p(peek(), "--")) {
      int op = peek()->s[0] == '+' ? B_ADD : B_SUB;
      C.pos++;
      e = mk_assign(e, konst(1), op);
    } else
      return e;
  }
}

static Node *p_unary(void) {
  if (accept("-")) {
    Node *a = p_unary(), *n = mk(N_NEG, a->ty);
    n->a = a;
    return n;
  }
  if (accept("+")) return p_unary();
  if (accept("!")) {
    Node *a = p_unary(), *n = mk(N_NOT, a->ty);
    n->a = a;
    return n;
  }
  if (is_p(peek(), "++") || is_p(peek(), "--")) {
    int op = peek()->s[0] == '+' ? B_ADD : B_SUB;
    C.pos++;
    return mk_assign(p_unary(), konst(1), op);
  }
  Ty ty;
  if (is_p(peek(), "(") && peek2(1)->t == T_ID && type_name(peek2(1)->s, &ty) && is_p(peek2(2), ")")) {
    bool whole = !strncmp(peek2(1)->s, "int", 3) || !strncmp(peek2(1)->s, "uint", 4);
    C.pos += 3;
    Node *a = p_unary(), *n = mk(N_CAST, ty);
    n->a = a;
    if (ty.rows && !(a->ty.rows >= ty.rows && a->ty.cols >= ty.cols)) fail("cannot convert to that matrix%s", "");
    if (!ty.rows && a->ty.n < ty.n && a->ty.n != 1) fail("cannot convert to a longer vector%s", "");
    n->sub = whole;
    return n;
  }
  return p_postfix();
}

static Node *p_binary(int min_prec) {
  static const struct {
    const char *s;
    int         prec, op;
  } OPS[] = {{"||", 1, B_OR}, {"&&", 2, B_AND}, {"==", 3, B_EQ}, {"!=", 3, B_NE}, {"<", 4, B_LT},
             {">", 4, B_GT},  {"<=", 4, B_LE},  {">=", 4, B_GE}, {"+", 5, B_ADD}, {"-", 5, B_SUB},
             {"*", 6, B_MUL}, {"/", 6, B_DIV},  {"%", 6, B_MOD}};
  Node *l = p_unary();
  for (;;) {
    const Tok *t  = peek();
    int        at = -1;
    if (t->t == T_P)
      for (int i = 0; i < 13; i++)
        if (!strcmp(t->s, OPS[i].s)) at = i;
    if (at < 0 || OPS[at].prec < min_prec) return l;
    C.pos++;
    Node *r = p_binary(OPS[at].prec + 1);
    Ty    ty = wider(l->ty, r->ty);
    if (l->ty.rows && r->ty.rows) ty = l->ty;
    Node *n = mk(N_BIN, ty);
    n->sub = (uint8_t)OPS[at].op, n->a = l, n->b = r;
    l = n;
  }
}

static Node *p_expr(void) {
  Node *l = p_binary(1);
  if (accept("?")) {
    Node *a = p_expr();
    expect(":");
    Node *b = p_expr();
    Node *n = mk(N_SEL, wider(wider(a->ty, b->ty), l->ty.n == 1 ? a->ty : l->ty));
    n->ty   = wider(a->ty, b->ty);
    n->a = l, n->b = a, n->c = b;
    return n;
  }
  static const struct {
    const char *s;
    int         op;
  } AS[] = {{"=", -1}, {"+=", B_ADD}, {"-=", B_SUB}, {"*=", B_MUL}, {"/=", B_DIV}, {"%=", B_MOD}};
  for (int i = 0; i < 6; i++)
    if (is_p(peek(), AS[i].s)) {
      C.pos++;
      return mk_assign(l, p_expr(), AS[i].op);
    }
  return l;
}

/* "float3 a = ..., b;" after the type: a chain of assignments. */
static Node *p_declaration(Ty ty) {
  Node *first = NULL, **link = &first;
  do {
    const Tok *t = peek();
    if (t->t != T_ID) {
      fail("expected a name%s", "");
      return first;
    }
    char name[48];
    snprintf(name, sizeof name, "%s", t->s);
    C.pos++;
    if (is_p(peek(), "[")) fail("arrays are not supported%s", "");
    if (!strncmp(name, "texsize_", 8) && !is_p(peek(), "=")) continue; /* filled in by GuZic */
    Node *init = accept("=") ? p_expr() : NULL;
    Sym  *s    = add_sym(name, 0, ty);
    Node *v    = mk(N_VAR, ty);
    v->slot    = s->slot;
    Node *st   = mk(S_EXPR, tyv(1));
    st->a      = mk_assign(v, init ? init : konst(0), -1);
    *link = st, link = &st->next;
  } while (accept(","));
  expect(";");
  return first;
}

static Node *p_block_body(void) { /* after "{" */
  Node *blk = mk(S_BLOCK, tyv(1)), **link = &blk->a;
  C.depth++;
  while (!is_p(peek(), "}") && peek()->t != T_EOF && !C.failed) {
    Node *st = p_statement();
    *link    = st;
    while (*link) link = &(*link)->next;
  }
  expect("}");
  pop_scope();
  return blk;
}

static Node *p_statement(void) {
  if (accept(";")) return NULL;
  if (accept("{")) return p_block_body();
  const Tok *t = peek();
  if (t->t == T_ID) {
    if (!strcmp(t->s, "if")) {
      C.pos++;
      expect("(");
      Node *st = mk(S_IF, tyv(1));
      st->a    = p_expr();
      expect(")");
      st->b = p_statement();
      if (peek()->t == T_ID && !strcmp(peek()->s, "else")) C.pos++, st->c = p_statement();
      return st;
    }
    if (!strcmp(t->s, "for") || !strcmp(t->s, "while")) {
      bool is_for = t->s[0] == 'f';
      C.pos++;
      expect("(");
      C.depth++;
      Node *blk = mk(S_BLOCK, tyv(1)), *loop = mk(S_LOOP, tyv(1));
      if (is_for) {
        blk->a = p_statement(); /* the start; ends at its ';' */
        loop->a = is_p(peek(), ";") ? konst(1) : p_expr();
        expect(";");
        if (!is_p(peek(), ")")) {
          Node *step = mk(S_EXPR, tyv(1)), *last = step;
          step->a = p_expr();
          while (accept(",")) {
            Node *more = mk(S_EXPR, tyv(1));
            more->a    = p_expr();
            last->next = more, last = more;
          }
          loop->c = step;
        }
      } else
        loop->a = p_expr();
      expect(")");
      loop->b = p_statement();
      Node **link = &blk->a;
      while (*link) link = &(*link)->next;
      *link = loop;
      pop_scope();
      return blk;
    }
    if (!strcmp(t->s, "return")) {
      C.pos++;
      Node *st = mk(S_RETURN, tyv(1));
      if (!is_p(peek(), ";")) st->a = p_expr();
      expect(";");
      if (!C.cur_fn) {
        fail("return outside a function%s", "");
        return st;
      }
      st->slot = C.cur_fn->ret_slot;
      st->fn   = C.cur_fn->ret.n;
      if (st->a && st->a->ty.n != 1 && st->a->ty.n < st->fn) st->fn = st->a->ty.n;
      return st;
    }
    if (!strcmp(t->s, "break")) {
      C.pos++;
      expect(";");
      return mk(S_BREAK, tyv(1));
    }
    if (!strcmp(t->s, "continue") || !strcmp(t->s, "do") || !strcmp(t->s, "switch")) {
      fail("'%s' is not supported", t->s);
      return NULL;
    }
    while (peek()->t == T_ID && is_qualifier(peek()->s)) C.pos++;
    Ty ty;
    if (peek()->t == T_ID && type_name(peek()->s, &ty) && peek2(1)->t == T_ID) {
      C.pos++;
      return p_declaration(ty);
    }
  }
  Node *st = mk(S_EXPR, tyv(1));
  st->a    = p_expr();
  while (accept(",")) {
    Node *more = mk(S_EXPR, tyv(1));
    more->a    = p_expr();
    Node **link = &st->next;
    while (*link) link = &(*link)->next;
    *link = more;
  }
  expect(";");
  return st;
}

static void p_function(Ty ret, const char *name) { /* after "type name(" */
  if (C.nfuncs == 64) {
    fail("too many functions%s", "");
    return;
  }
  Func *f = &C.funcs[C.nfuncs];
  memset(f, 0, sizeof *f);
  snprintf(f->name, sizeof f->name, "%s", name);
  f->ret = ret;
  C.depth++;
  if (!accept(")")) {
    do {
      while (peek()->t == T_ID && is_qualifier(peek()->s)) C.pos++;
      Ty         ty;
      const Tok *t = peek();
      if (t->t != T_ID || !type_name(t->s, &ty) || peek2(1)->t != T_ID || f->nparams == 8) {
        fail("bad parameters for %s", name);
        return;
      }
      Sym *s               = add_sym(peek2(1)->s, 0, ty);
      f->pslot[f->nparams] = s->slot, f->pty[f->nparams] = ty, f->nparams++;
      C.pos += 2;
    } while (accept(","));
    expect(")");
  }
  f->ret_slot = C.nslots;
  C.nslots += ret.n ? ret.n : 1;
  expect("{");
  C.cur_fn = f;
  C.nfuncs++; /* visible to itself, though recursion cannot work */
  f->body  = p_block_body();
  C.cur_fn = NULL;
  pop_scope();
}

#define UNI(name, field, n) \
  { Sym *s_ = add_sym(name, 1, tyv(n)); s_->slot = (int)(offsetof(ShaderEnv, field) / sizeof(float)); }

static void add_const(const char *name, int n, float a, float b, float c, float d) {
  Sym *s = add_sym(name, 2, tyv(n));
  s->k[0] = a, s->k[1] = b, s->k[2] = c, s->k[3] = d;
}

static const char PRELUDE[] =
    "#define M_PI 3.14159265359\n#define M_PI_2 6.28318530718\n#define M_INV_PI_2 0.159154943091895\n"
    "#define GetMain(uv) (tex2D(sampler_main,uv).xyz)\n#define GetPixel(uv) (tex2D(sampler_main,uv).xyz)\n"
    "#define GetBlur1(uv) (tex2D(sampler_blur1,uv).xyz)\n#define GetBlur2(uv) (tex2D(sampler_blur2,uv).xyz)\n"
    "#define GetBlur3(uv) (tex2D(sampler_blur3,uv).xyz)\n#define lum(x) (dot(x,float3(0.32,0.49,0.29)))\n"
    "#define tex2d tex2D\n#define tex3d tex3D\n#define sampler_FC_main sampler_fc_main\n"
    "#define sampler_PC_main sampler_pc_main\n#define sampler_FW_main sampler_fw_main\n"
    "#define sampler_PW_main sampler_pw_main\n";

enum { SLOT_UV = 0, SLOT_UV_ORIG = 2, SLOT_RAD = 4, SLOT_ANG = 5, SLOT_RET = 6, SLOT_FIRST = 9 };

Shader *shader_compile(const char *src, char *err, size_t errn) {
  memset(&C, 0, sizeof C);
  Shader *sh = calloc(1, sizeof *sh);
  C.sh       = sh;
  TokVec raw = {0};
  lex(PRELUDE, &raw, false);
  raw.n = 0;
  lex(src, &raw, false);
  expand(raw.v, raw.n, &C.toks);
  free(raw.v);

  /* names every shader starts with */
  add_sym("uv", 0, tyv(2));
  add_sym("uv_orig", 0, tyv(2));
  add_sym("rad", 0, tyv(1));
  add_sym("ang", 0, tyv(1));
  add_sym("ret", 0, tyv(3));
  UNI("time", time, 1) UNI("fps", fps, 1) UNI("frame", frame, 1) UNI("progress", progress, 1)
  UNI("bass", bass, 1) UNI("mid", mid, 1) UNI("treb", treb, 1) UNI("vol", vol, 1)
  UNI("bass_att", bass_att, 1) UNI("mid_att", mid_att, 1) UNI("treb_att", treb_att, 1) UNI("vol_att", vol_att, 1)
  UNI("aspect", aspect, 4) UNI("texsize", texsize, 4) UNI("rand_frame", rand_frame, 4)
  UNI("rand_preset", rand_preset, 4) UNI("roam_cos", roam_cos, 4) UNI("roam_sin", roam_sin, 4)
  UNI("slow_roam_cos", slow_roam_cos, 4) UNI("slow_roam_sin", slow_roam_sin, 4) UNI("hue_shader", hue_shader, 3)
  for (int i = 0; i < 32; i++) {
    char name[8];
    snprintf(name, sizeof name, "q%d", i + 1);
    Sym *s  = add_sym(name, 1, tyv(1));
    s->slot = (int)(offsetof(ShaderEnv, q) / sizeof(float)) + i;
  }
  for (int i = 0; i < 8; i++) {
    char name[8];
    snprintf(name, sizeof name, "_q%c", 'a' + i);
    Sym *s  = add_sym(name, 1, tyv(4));
    s->slot = (int)(offsetof(ShaderEnv, q) / sizeof(float)) + i * 4;
  }
  static const char *rots[] = {"s", "d", "f", "vf", "uf", "rand"};
  for (int i = 0; i < 24; i++) {
    char name[16];
    snprintf(name, sizeof name, "rot_%s%d", rots[i / 4], i % 4 + 1);
    Ty m    = {12, 4, 3};
    Sym *s  = add_sym(name, 1, m);
    s->slot = (int)(offsetof(ShaderEnv, rot) / sizeof(float)) + i * 12;
  }
  add_const("mouse", 4, 0.5f, 0.5f, 0, 0);
  add_const("blur1_min", 1, 0, 0, 0, 0), add_const("blur1_max", 1, 1, 0, 0, 0);
  add_const("blur2_min", 1, 0, 0, 0, 0), add_const("blur2_max", 1, 1, 0, 0, 0);
  add_const("blur3_min", 1, 0, 0, 0, 0), add_const("blur3_max", 1, 1, 0, 0, 0);
  add_const("texsize_noise_lq", 4, 256, 256, 1 / 256.f, 1 / 256.f);
  add_const("texsize_noise_mq", 4, 256, 256, 1 / 256.f, 1 / 256.f);
  add_const("texsize_noise_hq", 4, 256, 256, 1 / 256.f, 1 / 256.f);
  add_const("texsize_noise_lq_lite", 4, 32, 32, 1 / 32.f, 1 / 32.f);
  add_const("texsize_noisevol_lq", 4, 32, 32, 1 / 32.f, 1 / 32.f);
  add_const("texsize_noisevol_hq", 4, 32, 32, 1 / 32.f, 1 / 32.f);
  C.depth = 1;

  C.init_tail = &sh->init;
  bool body   = false;
  while (peek()->t != T_EOF && !C.failed) {
    const Tok *t = peek();
    if (t->t == T_ID && !strcmp(t->s, "shader_body")) {
      C.pos++;
      expect("{");
      sh->body = p_block_body();
      body     = true;
      break;
    }
    while (peek()->t == T_ID && is_qualifier(peek()->s)) C.pos++;
    t = peek();
    Ty ty;
    if (t->t == T_ID && (type_name(t->s, &ty) || !strcmp(t->s, "void")) && peek2(1)->t == T_ID) {
      if (!strcmp(t->s, "void")) ty = tyv(0);
      if (is_p(peek2(2), "(")) {
        char name[48];
        snprintf(name, sizeof name, "%s", peek2(1)->s);
        C.pos += 3;
        p_function(ty, name);
      } else {
        C.pos++;
        *C.init_tail = p_declaration(ty);
        while (*C.init_tail) C.init_tail = &(*C.init_tail)->next;
      }
    } else if (t->t == T_ID && (!strncmp(t->s, "sampler", 7) || !strcmp(t->s, "texture"))) {
      while (peek()->t != T_EOF && !accept(";")) C.pos++; /* a texture's declaration: nothing to do */
    } else if (accept(";")) {
    } else {
      fail("unexpected '%s'", t->s);
    }
  }
  if (!body && !C.failed) fail("no shader_body%s", "");

  sh->all    = C.all;
  sh->nslots = C.nslots;
  sh->nfuncs = C.nfuncs;
  sh->funcs  = malloc(sizeof(Func) * (size_t)(C.nfuncs ? C.nfuncs : 1));
  memcpy(sh->funcs, C.funcs, sizeof(Func) * (size_t)C.nfuncs);
  free(C.toks.v);
  free(C.syms);
  for (int i = 0; i < C.nmacros; i++) free(C.macros[i].body.v);
  if (C.failed) {
    if (err) snprintf(err, errn, "%s", C.err);
    shader_free(sh);
    return NULL;
  }
  return sh;
}

void shader_free(Shader *s) {
  if (!s) return;
  for (Node *n = s->all, *next; n; n = next) {
    next = n->all;
    free(n->args);
    free(n);
  }
  free(s->funcs);
  free(s->vars);
  free(s);
}

bool shader_uses(const Shader *s, const char *what) {
  if (!strncmp(what, "blur", 4)) return s->blur[what[4] - '1'];
  return !strcmp(what, "rad") ? s->rad : !strcmp(what, "ang") ? s->ang : false;
}

/* --------------------------------------------------------------- textures */

static uint8_t g_noise[4][256 * 256 * 4]; /* lq, lite (32x32 used), mq, hq */
static uint8_t g_vol[2][32 * 32 * 32 * 4];
static bool    g_noise_ready;

static uint32_t g_rs = 0x9E3779B9u;
static uint32_t rs(void) {
  g_rs ^= g_rs << 13, g_rs ^= g_rs >> 17, g_rs ^= g_rs << 5;
  return g_rs;
}

/* Random values on a grid `zoom` texels apart, smoothly joined; it repeats. */
static void make_noise(uint8_t *out, int size, int zoom, int dims) {
  int      cells = size / zoom, total = dims == 3 ? cells * cells * cells : cells * cells;
  uint8_t *lat   = malloc((size_t)total * 4);
  for (int i = 0; i < total * 4; i++) lat[i] = (uint8_t)(rs() >> 11);
  int depth = dims == 3 ? size : 1;
  for (int z = 0; z < depth; z++)
    for (int y = 0; y < size; y++)
      for (int x = 0; x < size; x++) {
        float fx = (float)x / (float)zoom, fy = (float)y / (float)zoom, fz = (float)z / (float)zoom;
        int   x0 = (int)fx, y0 = (int)fy, z0 = (int)fz;
        float tx = fx - (float)x0, ty = fy - (float)y0, tz = fz - (float)z0;
        tx = tx * tx * (3 - 2 * tx), ty = ty * ty * (3 - 2 * ty), tz = tz * tz * (3 - 2 * tz);
        int x1 = (x0 + 1) % cells, y1 = (y0 + 1) % cells, z1 = dims == 3 ? (z0 + 1) % cells : 0;
        for (int ch = 0; ch < 4; ch++) {
          float v = 0;
          for (int k = 0; k < (dims == 3 ? 2 : 1); k++) {
            const uint8_t *p = lat + (size_t)(k ? z1 : z0) * (size_t)(dims == 3 ? cells * cells * 4 : 0);
            float a = p[(y0 * cells + x0) * 4 + ch], b = p[(y0 * cells + x1) * 4 + ch];
            float c = p[(y1 * cells + x0) * 4 + ch], d = p[(y1 * cells + x1) * 4 + ch];
            float s = (a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * ty;
            v += dims == 3 ? s * (k ? tz : 1 - tz) : s;
          }
          out[(((size_t)z * (size_t)size + (size_t)y) * (size_t)size + (size_t)x) * 4 + (size_t)ch] = (uint8_t)v;
        }
      }
  free(lat);
}

void shader_init(void) {
  if (g_noise_ready) return;
  make_noise(g_noise[0], 256, 1, 2);
  make_noise(g_noise[1], 32, 1, 2);
  make_noise(g_noise[2], 256, 4, 2);
  make_noise(g_noise[3], 256, 8, 2);
  make_noise(g_vol[0], 32, 1, 3);
  make_noise(g_vol[1], 32, 4, 3);
  g_noise_ready = true;
}

static inline int wrapi(int i, int n) {
  i %= n;
  return i < 0 ? i + n : i;
}
static inline int clampi(int i, int n) {
  return i < 0 ? 0 : i >= n ? n - 1 : i;
}
static inline float sane(float x) {
  return x > -1e5f && x < 1e5f ? x : 0;
}

/* Looks up n positions in a picture of 4-byte pixels; o gets 4 values each.
   `bgra`: the bytes are in screen order (b, g, r, a) rather than (r, g, b, a). */
static void sample2d(const uint8_t *tex, int w, int h, bool point, bool clamp, bool bgra,
                     const float *u, const float *v, float *o, int n) {
  const float k  = 1.0f / 255.0f;
  const int   ri = bgra ? 2 : 0, bi = bgra ? 0 : 2;
  const bool  pow2 = !(w & (w - 1)) && !(h & (h - 1));
  const int   mx = w - 1, my = h - 1;
  for (int i = 0; i < n; i++) {
    float fx = sane(u[i]) * (float)w - 0.5f, fy = sane(v[i]) * (float)h - 0.5f;
    if (point) fx += 0.5f, fy += 0.5f;
    float flx = floorf(fx), fly = floorf(fy);
    int   x0 = (int)flx, y0 = (int)fly, x1 = x0 + 1, y1 = y0 + 1;
    if (clamp)
      x0 = clampi(x0, w), x1 = clampi(x1, w), y0 = clampi(y0, h), y1 = clampi(y1, h);
    else if (pow2)
      x0 &= mx, x1 &= mx, y0 &= my, y1 &= my;
    else
      x0 = wrapi(x0, w), x1 = wrapi(x1, w), y0 = wrapi(y0, h), y1 = wrapi(y1, h);
    const uint8_t *a = tex + ((size_t)y0 * (size_t)w + (size_t)x0) * 4;
    if (point) {
      o[i] = a[ri] * k, o[i + n] = a[1] * k, o[i + 2 * n] = a[bi] * k, o[i + 3 * n] = 1;
      continue;
    }
    const uint8_t *b = tex + ((size_t)y0 * (size_t)w + (size_t)x1) * 4;
    const uint8_t *c = tex + ((size_t)y1 * (size_t)w + (size_t)x0) * 4;
    const uint8_t *d = tex + ((size_t)y1 * (size_t)w + (size_t)x1) * 4;
    float tx = fx - flx, ty = fy - fly;
    float w00 = (1 - tx) * (1 - ty) * k, w10 = tx * (1 - ty) * k, w01 = (1 - tx) * ty * k, w11 = tx * ty * k;
    o[i]         = a[ri] * w00 + b[ri] * w10 + c[ri] * w01 + d[ri] * w11;
    o[i + n]     = a[1] * w00 + b[1] * w10 + c[1] * w01 + d[1] * w11;
    o[i + 2 * n] = a[bi] * w00 + b[bi] * w10 + c[bi] * w01 + d[bi] * w11;
    o[i + 3 * n] = bgra ? 1 : a[3] * w00 + b[3] * w10 + c[3] * w01 + d[3] * w11;
  }
}

static void sample3d(const uint8_t *tex, int s, const float *u, const float *v, const float *w, float *o, int n) {
  const float k = 1.0f / 255.0f;
  for (int i = 0; i < n; i++) {
    float f[3] = {sane(u[i]) * (float)s - 0.5f, sane(v[i]) * (float)s - 0.5f, sane(w[i]) * (float)s - 0.5f};
    int   i0[3], i1[3];
    float t[3];
    for (int a = 0; a < 3; a++) {
      float fl = floorf(f[a]);
      t[a]  = f[a] - fl;
      i0[a] = wrapi((int)fl, s), i1[a] = wrapi((int)fl + 1, s);
    }
    float acc[4] = {0, 0, 0, 0};
    for (int c = 0; c < 8; c++) {
      int   x = c & 1 ? i1[0] : i0[0], y = c & 2 ? i1[1] : i0[1], z = c & 4 ? i1[2] : i0[2];
      float wt = (c & 1 ? t[0] : 1 - t[0]) * (c & 2 ? t[1] : 1 - t[1]) * (c & 4 ? t[2] : 1 - t[2]) * k;
      const uint8_t *p = tex + (((size_t)z * (size_t)s + (size_t)y) * (size_t)s + (size_t)x) * 4;
      acc[0] += p[0] * wt, acc[1] += p[1] * wt, acc[2] += p[2] * wt, acc[3] += p[3] * wt;
    }
    o[i] = acc[0], o[i + n] = acc[1], o[i + 2 * n] = acc[2], o[i + 3 * n] = acc[3];
  }
}

/* ---------------------------------------------------------------- running */

typedef struct {
  float           *vars, *tmp;
  int              top, n;
  const ShaderEnv *env;
  const Shader    *sh;
  uint8_t         *returned; /* per pixel: the function being run has returned */
  uint8_t         *looping;  /* per pixel: still inside the innermost loop */
  bool             overflow;
} Ctx;

static Ctx g_ctx[SH_WORKERS];

static float *talloc(Ctx *c, int comps) {
  if (c->top + comps > TMP_COMPS) {
    c->overflow = true;
    c->top      = 0;
  }
  float *p = c->tmp + (size_t)c->top * NB;
  c->top += comps;
  return p;
}

/* Sine and cosine good to about a millionth: plenty for a picture, and far
   quicker than the library's when done for a whole batch. */
static inline float fast_sin(float x) {
  float k = x * 0.15915494f;
  k -= floorf(k + 0.5f); /* in turns, -0.5..0.5 */
  float h = k > 0 ? 0.5f : -0.5f;
  k       = fabsf(k) > 0.25f ? h - k : k;
  float r = k * 6.2831853f, r2 = r * r;
  return r * (1 + r2 * (-0.16666667f + r2 * (0.0083333310f + r2 * (-0.00019840874f + r2 * 2.7525562e-6f))));
}
static inline float fast_cos(float x) {
  return fast_sin(x + 1.5707963f);
}
static inline float usable(float x) { /* huge or not a number: the fast forms above want neither */
  return x > -1e6f && x < 1e6f ? x : 0;
}

#define EACH(expr) for (int i = 0; i < n; i++) { float x = a[i]; o[i] = (expr); } break;

static void unary_fn(int fn, float *o, const float *a, int n) {
  switch (fn) {
  case F_SIN:   EACH(fast_sin(usable(x)))
  case F_COS:   EACH(fast_cos(usable(x)))
  case F_TAN:   EACH(tanf(x))
  case F_ASIN:  EACH(asinf(x < -1 ? -1 : x > 1 ? 1 : x))
  case F_ACOS:  EACH(acosf(x < -1 ? -1 : x > 1 ? 1 : x))
  case F_ATAN:  EACH(atanf(x))
  case F_SQRT:  EACH(x > 0 ? sqrtf(x) : 0)
  case F_RSQRT: EACH(x > 0 ? 1.0f / sqrtf(x) : 0)
  case F_EXP:   EACH(expf(x))
  case F_EXP2:  EACH(exp2f(x))
  case F_LOG:   EACH(logf(x > 1e-20f ? x : 1e-20f))
  case F_LOG2:  EACH(log2f(x > 1e-20f ? x : 1e-20f))
  case F_LOG10: EACH(log10f(x > 1e-20f ? x : 1e-20f))
  case F_ABS:   EACH(fabsf(x))
  case F_SIGN:  EACH(x > 0 ? 1.0f : x < 0 ? -1.0f : 0.0f)
  case F_FLOOR: EACH(floorf(x))
  case F_CEIL:  EACH(ceilf(x))
  case F_FRAC:  EACH(x - floorf(x))
  case F_ROUND: EACH(floorf(x + 0.5f))
  case F_TRUNC: EACH(truncf(x))
  case F_SAT:   EACH(x < 0 ? 0 : x > 1 ? 1 : x)
  case F_RAD:   EACH(x * 0.017453292f)
  case F_DEG:   EACH(x * 57.29578f)
  case F_SINH:  EACH(sinhf(x))
  case F_COSH:  EACH(coshf(x))
  case F_TANH:  EACH(tanhf(x))
  default:      EACH(x * 0)
  }
}

#define EACH2(expr) for (int i = 0; i < n; i++) { float x = a[i], y = b[i]; o[i] = (expr); } break;

static void binary_op(int op, float *o, const float *a, const float *b, int n) {
  switch (op) {
  case B_ADD: EACH2(x + y)
  case B_SUB: EACH2(x - y)
  case B_MUL: EACH2(x * y)
  case B_DIV: EACH2(x / y)
  case B_MOD: EACH2(y != 0 ? fmodf(x, y) : 0)
  case B_LT:  EACH2(x < y ? 1.0f : 0.0f)
  case B_GT:  EACH2(x > y ? 1.0f : 0.0f)
  case B_LE:  EACH2(x <= y ? 1.0f : 0.0f)
  case B_GE:  EACH2(x >= y ? 1.0f : 0.0f)
  case B_EQ:  EACH2(x == y ? 1.0f : 0.0f)
  case B_NE:  EACH2(x != y ? 1.0f : 0.0f)
  case B_AND: EACH2(x != 0 && y != 0 ? 1.0f : 0.0f)
  case B_OR:  EACH2(x != 0 || y != 0 ? 1.0f : 0.0f)
  }
}

static void binary_fn(int fn, float *o, const float *a, const float *b, int n) {
  switch (fn) {
  case F_ATAN2: EACH2(atan2f(x, y))
  case F_POW:   EACH2(powf(fabsf(x), y))
  case F_MIN:   EACH2(x < y ? x : y)
  case F_MAX:   EACH2(x > y ? x : y)
  case F_FMOD:  EACH2(y != 0 ? fmodf(x, y) : 0)
  case F_STEP:  EACH2(y >= x ? 1.0f : 0.0f)
  }
}

static float *eval(Ctx *c, const Node *x);
static void   exec_list(Ctx *c, const Node *st, const uint8_t *mask);

/* The k-th value of an evaluated expression, a lone value standing for all. */
#define COMP(ptr, ty, k) ((ptr) + (size_t)((ty).n == 1 ? 0 : (k)) * NB)

static void store(float *dst, const float *src, const uint8_t *mask, int n) {
  if (!mask)
    memcpy(dst, src, sizeof(float) * (size_t)n);
  else
    for (int i = 0; i < n; i++) dst[i] = mask[i] ? src[i] : dst[i];
}

static float *eval_call(Ctx *c, const Node *x) {
  const int n = c->n;
  float    *a = eval(c, x->a), *b = x->b ? eval(c, x->b) : NULL, *d = x->c ? eval(c, x->c) : NULL;
  Ty        ta = x->a->ty, tb = x->b ? x->b->ty : tyv(1), tc = x->c ? x->c->ty : tyv(1);
  int       fn = x->fn, m = x->ty.n;
  float    *o  = talloc(c, m ? m : 1);
  if (fn <= F_ZERO) {
    unary_fn(fn, o, a, n * m);
    return o;
  }
  if (fn <= F_STEP) {
    for (int k = 0; k < m; k++) binary_fn(fn, o + (size_t)k * NB, COMP(a, ta, k), COMP(b, tb, k), n);
    return o;
  }
  switch (fn) {
  case F_FFT:
  case F_FFT_HZ:
    for (int i = 0; i < n; i++) {
      float pos = (fn == F_FFT ? a[i] : a[i] / 24000.0f) * 511.0f;
      pos       = pos > 0 ? (pos < 510.99f ? pos : 510.99f) : 0;
      int   at  = (int)pos;
      o[i]      = c->env->fft[at] + (c->env->fft[at + 1] - c->env->fft[at]) * (pos - (float)at);
    }
    break;
  case F_LERP:
    for (int k = 0; k < m; k++) {
      const float *p = COMP(a, ta, k), *q = COMP(b, tb, k), *t = COMP(d, tc, k);
      float       *r = o + (size_t)k * NB;
      for (int i = 0; i < n; i++) r[i] = p[i] + (q[i] - p[i]) * t[i];
    }
    break;
  case F_CLAMP:
    for (int k = 0; k < m; k++) {
      const float *p = COMP(a, ta, k), *lo = COMP(b, tb, k), *hi = COMP(d, tc, k);
      float       *r = o + (size_t)k * NB;
      for (int i = 0; i < n; i++) r[i] = p[i] < lo[i] ? lo[i] : p[i] > hi[i] ? hi[i] : p[i];
    }
    break;
  case F_SMOOTH:
    for (int k = 0; k < m; k++) {
      const float *e0 = COMP(a, ta, k), *e1 = COMP(b, tb, k), *p = COMP(d, tc, k);
      float       *r = o + (size_t)k * NB;
      for (int i = 0; i < n; i++) {
        float t = (p[i] - e0[i]) / (e1[i] - e0[i]);
        t       = t > 0 ? (t < 1 ? t : 1) : 0; /* also 0 when it is not a number */
        r[i]    = t * t * (3 - 2 * t);
      }
    }
    break;
  case F_DOT:
  case F_DISTANCE:
  case F_LENGTH:
  case F_NORMALIZE: {
    int   dims = fn == F_DOT || fn == F_DISTANCE ? (ta.n == 1 ? tb.n : tb.n == 1 ? ta.n : ta.n < tb.n ? ta.n : tb.n) : ta.n;
    float *acc = fn == F_NORMALIZE ? talloc(c, 1) : o;
    memset(acc, 0, sizeof(float) * (size_t)n);
    for (int k = 0; k < dims; k++) {
      const float *p = COMP(a, ta, k), *q = fn == F_DOT || fn == F_DISTANCE ? COMP(b, tb, k) : p;
      if (fn == F_DISTANCE)
        for (int i = 0; i < n; i++) acc[i] += (p[i] - q[i]) * (p[i] - q[i]);
      else
        for (int i = 0; i < n; i++) acc[i] += p[i] * q[i];
    }
    if (fn == F_LENGTH || fn == F_DISTANCE)
      for (int i = 0; i < n; i++) acc[i] = sqrtf(acc[i]);
    if (fn == F_NORMALIZE) {
      for (int i = 0; i < n; i++) acc[i] = acc[i] > 0 ? 1.0f / sqrtf(acc[i]) : 0;
      for (int k = 0; k < m; k++) {
        const float *p = COMP(a, ta, k);
        float       *r = o + (size_t)k * NB;
        for (int i = 0; i < n; i++) r[i] = p[i] * acc[i];
      }
    }
    break;
  }
  case F_CROSS: {
    const float *ax = COMP(a, ta, 0), *ay = COMP(a, ta, 1), *az = COMP(a, ta, 2);
    const float *bx = COMP(b, tb, 0), *by = COMP(b, tb, 1), *bz = COMP(b, tb, 2);
    for (int i = 0; i < n; i++) {
      o[i]          = ay[i] * bz[i] - az[i] * by[i];
      o[i + NB]     = az[i] * bx[i] - ax[i] * bz[i];
      o[i + 2 * NB] = ax[i] * by[i] - ay[i] * bx[i];
    }
    break;
  }
  case F_REFLECT: {
    float *dt = talloc(c, 1);
    memset(dt, 0, sizeof(float) * (size_t)n);
    for (int k = 0; k < m; k++) {
      const float *p = COMP(a, ta, k), *q = COMP(b, tb, k);
      for (int i = 0; i < n; i++) dt[i] += p[i] * q[i];
    }
    for (int k = 0; k < m; k++) {
      const float *p = COMP(a, ta, k), *q = COMP(b, tb, k);
      float       *r = o + (size_t)k * NB;
      for (int i = 0; i < n; i++) r[i] = p[i] - 2 * dt[i] * q[i];
    }
    break;
  }
  case F_ANY:
  case F_ALL:
    for (int i = 0; i < n; i++) o[i] = fn == F_ALL ? 1 : 0;
    for (int k = 0; k < ta.n; k++) {
      const float *p = a + (size_t)k * NB;
      for (int i = 0; i < n; i++)
        o[i] = fn == F_ALL ? (o[i] != 0 && p[i] != 0 ? 1.0f : 0.0f) : (o[i] != 0 || p[i] != 0 ? 1.0f : 0.0f);
    }
    break;
  case F_MUL:
    if (!ta.rows && !tb.rows) {
      for (int k = 0; k < m; k++) binary_op(B_MUL, o + (size_t)k * NB, COMP(a, ta, k), COMP(b, tb, k), n);
    } else if (ta.rows && tb.n == 1 && !tb.rows) {
      for (int k = 0; k < m; k++) binary_op(B_MUL, o + (size_t)k * NB, a + (size_t)k * NB, b, n);
    } else if (!ta.rows) { /* row vector times matrix */
      for (int j = 0; j < tb.cols; j++) {
        float *r = o + (size_t)j * NB;
        memset(r, 0, sizeof(float) * (size_t)n);
        for (int k = 0; k < tb.rows; k++) {
          const float *p = a + (size_t)k * NB, *q = b + (size_t)(k * tb.cols + j) * NB;
          for (int i = 0; i < n; i++) r[i] += p[i] * q[i];
        }
      }
    } else if (!tb.rows) { /* matrix times column vector */
      for (int k = 0; k < ta.rows; k++) {
        float *r = o + (size_t)k * NB;
        memset(r, 0, sizeof(float) * (size_t)n);
        for (int j = 0; j < ta.cols; j++) {
          const float *p = a + (size_t)(k * ta.cols + j) * NB, *q = b + (size_t)j * NB;
          for (int i = 0; i < n; i++) r[i] += p[i] * q[i];
        }
      }
    } else {
      for (int r0 = 0; r0 < ta.rows; r0++)
        for (int j = 0; j < tb.cols; j++) {
          float *r = o + (size_t)(r0 * tb.cols + j) * NB;
          memset(r, 0, sizeof(float) * (size_t)n);
          for (int k = 0; k < ta.cols; k++) {
            const float *p = a + (size_t)(r0 * ta.cols + k) * NB, *q = b + (size_t)(k * tb.cols + j) * NB;
            for (int i = 0; i < n; i++) r[i] += p[i] * q[i];
          }
        }
    }
    break;
  }
  return o;
}

static float *eval(Ctx *c, const Node *x) {
  const int n = c->n;
  switch (x->op) {
  case N_CONST: {
    float *o = talloc(c, 1);
    for (int i = 0; i < n; i++) o[i] = x->k[0];
    return o;
  }
  case N_CONST4: {
    float *o = talloc(c, x->ty.n);
    for (int k = 0; k < x->ty.n; k++)
      for (int i = 0; i < n; i++) o[(size_t)k * NB + (size_t)i] = x->k[k];
    return o;
  }
  case N_VAR: return c->vars + (size_t)x->slot * NB;
  case N_ROW: return eval(c, x->a) + (size_t)(x->fn * x->a->ty.cols) * NB;
  case N_TEXSIZE: {
    float  tw = x->fn >= 0 && g_user[x->fn].px ? (float)g_user[x->fn].w : 256, th = x->fn >= 0 && g_user[x->fn].px ? (float)g_user[x->fn].h : 256;
    float  k[4] = {tw, th, 1 / tw, 1 / th};
    float *o = talloc(c, 4);
    for (int j = 0; j < 4; j++)
      for (int i = 0; i < n; i++) o[(size_t)j * NB + (size_t)i] = k[j];
    return o;
  }
  case N_UNI: {
    const float *u = (const float *)c->env + x->slot;
    float       *o = talloc(c, x->ty.n);
    for (int k = 0; k < x->ty.n; k++)
      for (int i = 0; i < n; i++) o[(size_t)k * NB + (size_t)i] = u[k];
    return o;
  }
  case N_SWIZ: {
    float *a     = eval(c, x->a);
    bool   plain = true;
    for (int k = 0; k < x->ty.n; k++) plain = plain && x->sw[k] == k;
    if (plain) return a;
    float *o = talloc(c, x->ty.n);
    for (int k = 0; k < x->ty.n; k++) memcpy(o + (size_t)k * NB, a + (size_t)x->sw[k] * NB, sizeof(float) * (size_t)n);
    return o;
  }
  case N_NEG:
  case N_NOT: {
    float *a = eval(c, x->a), *o = talloc(c, x->ty.n);
    for (int k = 0; k < x->ty.n; k++) {
      const float *p = a + (size_t)k * NB;
      float       *r = o + (size_t)k * NB;
      if (x->op == N_NEG)
        for (int i = 0; i < n; i++) r[i] = -p[i];
      else
        for (int i = 0; i < n; i++) r[i] = p[i] == 0 ? 1.0f : 0.0f;
    }
    return o;
  }
  case N_BIN: {
    float *a = eval(c, x->a), *b = eval(c, x->b), *o = talloc(c, x->ty.n);
    for (int k = 0; k < x->ty.n; k++)
      binary_op(x->sub, o + (size_t)k * NB, COMP(a, x->a->ty, k), COMP(b, x->b->ty, k), n);
    return o;
  }
  case N_SEL: {
    float *s = eval(c, x->a), *a = eval(c, x->b), *b = eval(c, x->c), *o = talloc(c, x->ty.n);
    for (int k = 0; k < x->ty.n; k++) {
      const float *q = COMP(s, x->a->ty, k), *p = COMP(a, x->b->ty, k), *r = COMP(b, x->c->ty, k);
      float       *w = o + (size_t)k * NB;
      for (int i = 0; i < n; i++) w[i] = q[i] != 0 ? p[i] : r[i];
    }
    return o;
  }
  case N_CALL: return eval_call(c, x);
  case N_TEX: {
    float *uv = eval(c, x->a), *o = talloc(c, 4);
    float *tv = x->a->ty.n == 1 ? uv : uv + NB; /* one number stands for both directions */
    int    kind = x->fn & 0xFF;
    bool   point = x->fn & TEX_POINT, clamp = x->fn & TEX_CLAMP;
    const ShaderEnv *e = c->env;
    if (kind == TEX_MAIN || (kind <= TEX_BLUR3 && !e->blur[kind - 1]))
      sample2d((const uint8_t *)e->main, e->w, e->h, point, clamp, true, uv, tv, o, n);
    else if (kind <= TEX_BLUR3)
      sample2d((const uint8_t *)e->blur[kind - 1], e->bw[kind - 1], e->bh[kind - 1], false, true, true, uv, tv, o, n);
    else if (kind >= TEX_USER) {
      if (g_user[kind - TEX_USER].px)
        sample2d(g_user[kind - TEX_USER].px, g_user[kind - TEX_USER].w, g_user[kind - TEX_USER].h, point, clamp, false, uv, tv, o, n);
      else
        memset(o, 0, sizeof(float) * 4 * NB);
    } else if (kind <= TEX_NOISE_HQ)
      sample2d(g_noise[kind - TEX_NOISE_LQ], kind == TEX_NOISE_LITE ? 32 : 256, kind == TEX_NOISE_LITE ? 32 : 256,
               point, false, false, uv, tv, o, n);
    else if (x->a->ty.n >= 3)
      sample3d(g_vol[kind - TEX_VOL_LQ], 32, uv, uv + NB, uv + 2 * NB, o, n);
    else
      memset(o, 0, sizeof(float) * 4 * NB);
    return o;
  }
  case N_CTOR: {
    float *o = talloc(c, x->ty.n);
    if (x->nargs == 1 && x->args[0]->ty.n == 1) {
      float *a = eval(c, x->args[0]);
      for (int k = 0; k < x->ty.n; k++) memcpy(o + (size_t)k * NB, a, sizeof(float) * (size_t)n);
      return o;
    }
    int at = 0;
    for (int j = 0; j < x->nargs && at < x->ty.n; j++) {
      float *a = eval(c, x->args[j]);
      for (int k = 0; k < x->args[j]->ty.n && at < x->ty.n; k++, at++)
        memcpy(o + (size_t)at * NB, a + (size_t)k * NB, sizeof(float) * (size_t)n);
    }
    for (; at < x->ty.n; at++) memset(o + (size_t)at * NB, 0, sizeof(float) * (size_t)n);
    return o;
  }
  case N_CAST: {
    float *a = eval(c, x->a);
    Ty     from = x->a->ty, to = x->ty;
    if (!to.rows && !x->sub && (from.n >= to.n)) return a;
    float *o = talloc(c, to.n);
    if (to.rows) {
      for (int r = 0; r < to.rows; r++)
        for (int j = 0; j < to.cols; j++)
          memcpy(o + (size_t)(r * to.cols + j) * NB, a + (size_t)(r * from.cols + j) * NB, sizeof(float) * (size_t)n);
      return o;
    }
    for (int k = 0; k < to.n; k++) {
      const float *p = COMP(a, from, k);
      float       *r = o + (size_t)k * NB;
      if (x->sub)
        for (int i = 0; i < n; i++) r[i] = truncf(p[i]);
      else
        memcpy(r, p, sizeof(float) * (size_t)n);
    }
    return o;
  }
  case N_UCALL: {
    const Func *f = &c->sh->funcs[x->fn];
    float      *args[8];
    for (int j = 0; j < f->nparams; j++) args[j] = eval(c, x->args[j]);
    for (int j = 0; j < f->nparams; j++)
      for (int k = 0; k < f->pty[j].n; k++)
        memcpy(c->vars + (size_t)(f->pslot[j] + k) * NB, COMP(args[j], x->args[j]->ty, k), sizeof(float) * (size_t)n);
    uint8_t *saved_ret = c->returned, *saved_loop = c->looping;
    c->returned = (uint8_t *)talloc(c, (NB + 3) / 4 / NB + 1);
    memset(c->returned, 0, (size_t)n);
    c->looping = NULL;
    exec_list(c, f->body, NULL);
    c->returned = saved_ret, c->looping = saved_loop;
    float *o = talloc(c, f->ret.n ? f->ret.n : 1);
    memcpy(o, c->vars + (size_t)f->ret_slot * NB, sizeof(float) * NB * (size_t)(f->ret.n ? f->ret.n : 1));
    return o;
  }
  case N_ASSIGN: {
    float *v = eval(c, x->a);
    return v; /* assignments as values are handled by exec; this is the plain value */
  }
  }
  return c->tmp;
}

/* Carries out an assignment for the pixels in `mask` (NULL: all). */
static void do_assign(Ctx *c, const Node *x, const uint8_t *mask) {
  const int n   = c->n;
  float    *v   = eval(c, x->a);
  Ty        vt  = x->a->ty;
  int       cnt = x->fn;
  float    *base = c->vars + (size_t)x->slot * NB;
  if (cnt > 4) { /* a whole matrix */
    for (int k = 0; k < cnt; k++) store(base + (size_t)k * NB, COMP(v, vt, k), mask, n);
    return;
  }
  /* the value may be the variable itself, read through other names of its parts */
  if (v >= base && v < base + (size_t)16 * NB) {
    float *copy = talloc(c, vt.n);
    memcpy(copy, v, sizeof(float) * NB * (size_t)vt.n);
    v = copy;
  }
  for (int k = 0; k < cnt; k++) {
    float       *dst = base + (size_t)x->sw[k] * NB;
    const float *src = vt.n == 1 ? v : k < vt.n ? v + (size_t)k * NB : NULL;
    if (!src) continue;
    if (x->sub) {
      float *t = talloc(c, 1);
      binary_op(x->sub - 1, t, dst, src, n);
      src = t;
    }
    store(dst, src, mask, n);
  }
}

/* Runs an expression for what it changes: assignments, also nested ones. */
static void run_effects(Ctx *c, const Node *x, const uint8_t *mask) {
  if (!x) return;
  if (x->op == N_ASSIGN) {
    if (x->a->op == N_ASSIGN) run_effects(c, x->a, mask); /* a = b = c */
    do_assign(c, x, mask);
  } else if (x->op == N_UCALL) {
    eval(c, x);
  }
}

static bool any_set(const uint8_t *m, int n) {
  for (int i = 0; i < n; i++)
    if (m[i]) return true;
  return false;
}

static uint8_t *new_mask(Ctx *c) {
  return (uint8_t *)talloc(c, 1); /* NB floats hold NB bytes with room to spare */
}

static void exec_list(Ctx *c, const Node *st, const uint8_t *mask) {
  const int n = c->n;
  for (; st; st = st->next) {
    int            mark = c->top;
    const uint8_t *m    = mask;
    /* pixels that have returned, or left the loop, sit the rest out */
    if (c->returned || c->looping) {
      uint8_t *live = new_mask(c);
      for (int i = 0; i < n; i++)
        live[i] = (!mask || mask[i]) && !(c->returned && c->returned[i]) && !(c->looping && !c->looping[i]);
      if (!any_set(live, n)) {
        c->top = mark;
        return;
      }
      m = live;
    }
    switch (st->op) {
    case S_EXPR: run_effects(c, st->a, m); break;
    case S_BLOCK: exec_list(c, st->a, m); break;
    case S_IF: {
      float   *cond = eval(c, st->a);
      uint8_t *yes = new_mask(c), *no = new_mask(c);
      bool     any_yes = false, any_no = false;
      for (int i = 0; i < n; i++) {
        bool live = !m || m[i], t = cond[i] != 0;
        yes[i] = live && t, no[i] = live && !t;
        any_yes |= yes[i], any_no |= no[i];
      }
      if (any_yes && st->b) exec_list(c, st->b->op == S_BLOCK ? st->b->a : st->b, yes);
      if (any_no && st->c) {
        /* a lone statement must not drag its followers along */
        if (st->c->op == S_BLOCK)
          exec_list(c, st->c->a, no);
        else {
          Node one = *st->c;
          one.next = NULL;
          exec_list(c, &one, no);
        }
      }
      break;
    }
    case S_LOOP: {
      uint8_t *saved = c->looping, *live = new_mask(c);
      for (int i = 0; i < n; i++) live[i] = !m || m[i];
      c->looping = NULL;
      for (int it = 0; it < 512; it++) {
        int    inner = c->top;
        float *cond  = eval(c, st->a);
        for (int i = 0; i < n; i++) live[i] = live[i] && cond[i] != 0 && !(c->returned && c->returned[i]);
        if (!any_set(live, n)) break;
        c->looping = live;
        if (st->b) {
          if (st->b->op == S_BLOCK)
            exec_list(c, st->b->a, live);
          else {
            Node one = *st->b;
            one.next = NULL;
            exec_list(c, &one, live);
          }
        }
        if (st->c) exec_list(c, st->c, live);
        c->looping = NULL;
        c->top     = inner;
      }
      c->looping = saved;
      break;
    }
    case S_RETURN: {
      if (st->a) {
        float *v = eval(c, st->a);
        for (int k = 0; k < st->fn; k++)
          store(c->vars + (size_t)(st->slot + k) * NB, COMP(v, st->a->ty, k), m, n);
      }
      if (c->returned)
        for (int i = 0; i < n; i++)
          if (!m || m[i]) c->returned[i] = 1;
      break;
    }
    case S_BREAK:
      if (c->looping)
        for (int i = 0; i < n; i++)
          if (!m || m[i]) c->looping[i] = 0;
      break;
    }
    c->top = mark;
  }
}

void shader_run(const Shader *s, const ShaderEnv *env, int worker, int n, const float *u,
                const float *v, const float *uo, const float *vo, const float *rad,
                const float *ang, uint32_t *out) {
  Ctx *c = &g_ctx[worker % SH_WORKERS];
  if (!c->vars) {
    c->vars = malloc(sizeof(float) * NB * MAX_SLOTS);
    c->tmp  = malloc(sizeof(float) * NB * (TMP_COMPS + 32));
    if (!c->vars || !c->tmp) return;
  }
  c->n = n, c->env = env, c->sh = s, c->top = 0, c->returned = NULL, c->looping = NULL;
  const size_t bytes = sizeof(float) * (size_t)n;
  memcpy(c->vars + (size_t)SLOT_UV * NB, u, bytes);
  memcpy(c->vars + (size_t)(SLOT_UV + 1) * NB, v, bytes);
  memcpy(c->vars + (size_t)SLOT_UV_ORIG * NB, uo, bytes);
  memcpy(c->vars + (size_t)(SLOT_UV_ORIG + 1) * NB, vo, bytes);
  if (rad) memcpy(c->vars + (size_t)SLOT_RAD * NB, rad, bytes);
  if (ang) memcpy(c->vars + (size_t)SLOT_ANG * NB, ang, bytes);
  memset(c->vars + (size_t)SLOT_RET * NB, 0, sizeof(float) * NB * 3);
  exec_list(c, s->init, NULL);
  exec_list(c, s->body ? s->body->a : NULL, NULL);
  const float *r = c->vars + (size_t)SLOT_RET * NB, *g = r + NB, *b = g + NB;
  for (int i = 0; i < n; i++) {
    /* written so that "not a number" comes out as black */
    int ri = r[i] > 0 ? (r[i] < 1 ? (int)(r[i] * 255.0f + 0.5f) : 255) : 0;
    int gi = g[i] > 0 ? (g[i] < 1 ? (int)(g[i] * 255.0f + 0.5f) : 255) : 0;
    int bi = b[i] > 0 ? (b[i] < 1 ? (int)(b[i] * 255.0f + 0.5f) : 255) : 0;
    out[i] = 0xFF000000u | (uint32_t)ri << 16 | (uint32_t)gi << 8 | (uint32_t)bi;
  }
}

/* ------------------------------------------------- translation to GLSL */

/* For the graphics chip the shader is not run here but rewritten in OpenGL's
   shading language. Variables become v<slot>, functions f<n>; MilkDrop's
   built-in values arrive as one array of numbers, E[], laid out exactly like
   ShaderEnv, so no table of names is needed. Values keep this file's rules:
   comparisons give 1.0 or 0.0, and sizes are matched explicitly, because GLSL
   does not shorten or widen vectors by itself as HLSL does. */

typedef struct {
  char  *s;
  size_t n, cap;
  const Shader *sh;
  int    tex[24], ntex; /* the (kind | flags) of each sampler used */
  bool   bad;
} Out;

int g_bad_at; /* where the translation gave up, for the log */

static void sp(Out *o, const char *fmt, ...) {
  char    buf[512];
  va_list ap;
  va_start(ap, fmt);
  int len = vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  if (len < 0) return;
  if ((size_t)len >= sizeof buf) len = (int)sizeof buf - 1;
  if (o->n + (size_t)len + 1 > o->cap) o->cap = (o->cap + (size_t)len) * 2 + 256, o->s = realloc(o->s, o->cap);
  memcpy(o->s + o->n, buf, (size_t)len + 1);
  o->n += (size_t)len;
}

static const char *gl_type(Ty t) {
  static const char *vec[] = {"float", "float", "vec2", "vec3", "vec4"};
  static char        mat[16];
  if (!t.rows) return vec[t.n <= 4 ? t.n : 4];
  if (t.rows == t.cols)
    snprintf(mat, sizeof mat, "mat%d", t.rows);
  else
    snprintf(mat, sizeof mat, "mat%dx%d", t.cols, t.rows); /* GLSL names columns first */
  return mat;
}

static void gl_expr(Out *o, const Node *x);

/* x as exactly n values: a lone value repeated, a longer one cut short. */
static void gl_as(Out *o, const Node *x, int n) {
  int m = x->ty.n;
  if (x->ty.rows || m == n) {
    gl_expr(o, x);
  } else if (m == 1) {
    sp(o, "%s(", gl_type(tyv(n))), gl_expr(o, x), sp(o, ")");
  } else if (m > n) {
    sp(o, "("), gl_expr(o, x), sp(o, ").%.*s", n, "xyzw");
  } else {
    sp(o, "%s(", gl_type(tyv(n))), gl_expr(o, x);
    for (int i = m; i < n; i++) sp(o, ", 0.0");
    sp(o, ")");
  }
}

static void gl_num(Out *o, float k) {
  char buf[40];
  snprintf(buf, sizeof buf, "%.9g", (double)k);
  if (!strpbrk(buf, ".eEn")) strcat(buf, ".0"); /* GLSL wants 2.0, not 2 */
  if (strpbrk(buf, "n")) snprintf(buf, sizeof buf, "0.0");
  sp(o, k < 0 ? "(%s)" : "%s", buf);
}

static void gl_call(Out *o, const Node *x) {
  static const char *one[] = {"sin", "cos", "tan", "asin", "acos", "atan", NULL, NULL, "exp", "exp2", NULL, NULL,
                              NULL, "abs", "sign", "floor", "ceil", "fract", NULL, "trunc", NULL, "radians",
                              "degrees", "sinh", "cosh", "tanh", NULL};
  int fn = x->fn, n = x->ty.n;
  Ty  ta = x->a->ty, tb = x->b ? x->b->ty : tyv(1);
#define A gl_as(o, x->a, n)
#define B gl_as(o, x->b, n)
#define C3 gl_as(o, x->c, n)
  if (fn <= F_ZERO && one[fn]) {
    sp(o, "%s(", one[fn]), A, sp(o, ")");
    return;
  }
  switch (fn) {
  case F_SQRT:  sp(o, "sqrt(max("), A, sp(o, ", 0.0))"); break;
  case F_RSQRT: sp(o, "inversesqrt(max("), A, sp(o, ", 1e-20))"); break;
  case F_LOG:   sp(o, "log(max("), A, sp(o, ", 1e-20))"); break;
  case F_LOG2:  sp(o, "log2(max("), A, sp(o, ", 1e-20))"); break;
  case F_LOG10: sp(o, "(log(max("), A, sp(o, ", 1e-20)) / 2.302585093)"); break;
  case F_ROUND: sp(o, "floor("), A, sp(o, " + 0.5)"); break;
  case F_SAT:   sp(o, "clamp("), A, sp(o, ", 0.0, 1.0)"); break;
  case F_ZERO:  sp(o, "("), A, sp(o, " * 0.0)"); break;
  case F_ATAN2: sp(o, "atan("), A, sp(o, ", "), B, sp(o, ")"); break;
  case F_POW:   sp(o, "pow(abs("), A, sp(o, "), "), B, sp(o, ")"); break;
  case F_MIN:   sp(o, "min("), A, sp(o, ", "), B, sp(o, ")"); break;
  case F_MAX:   sp(o, "max("), A, sp(o, ", "), B, sp(o, ")"); break;
  case F_FMOD:  sp(o, "fmodh("), A, sp(o, ", "), B, sp(o, ")"); break;
  case F_STEP:  sp(o, "step("), A, sp(o, ", "), B, sp(o, ")"); break;
  case F_LERP:  sp(o, "mix("), A, sp(o, ", "), B, sp(o, ", "), C3, sp(o, ")"); break;
  case F_CLAMP: sp(o, "clamp("), A, sp(o, ", "), B, sp(o, ", "), C3, sp(o, ")"); break;
  case F_SMOOTH: sp(o, "smoothstep("), A, sp(o, ", "), B, sp(o, ", "), C3, sp(o, ")"); break;
  case F_DOT:
  case F_DISTANCE: {
    int d = ta.n == 1 ? tb.n : tb.n == 1 ? ta.n : ta.n < tb.n ? ta.n : tb.n;
    if (d == 1 && fn == F_DOT)
      sp(o, "("), gl_expr(o, x->a), sp(o, " * "), gl_expr(o, x->b), sp(o, ")");
    else
      sp(o, fn == F_DOT ? "dot(" : "distance("), gl_as(o, x->a, d), sp(o, ", "), gl_as(o, x->b, d), sp(o, ")");
    break;
  }
  case F_LENGTH:    sp(o, "length("), gl_expr(o, x->a), sp(o, ")"); break;
  case F_NORMALIZE: sp(o, "normalize("), gl_expr(o, x->a), sp(o, ")"); break;
  case F_CROSS:     sp(o, "cross("), gl_as(o, x->a, 3), sp(o, ", "), gl_as(o, x->b, 3), sp(o, ")"); break;
  case F_REFLECT:   sp(o, "reflect("), A, sp(o, ", "), B, sp(o, ")"); break;
  case F_ANY:
  case F_ALL:
    if (ta.n == 1)
      sp(o, "float("), gl_expr(o, x->a), sp(o, " != 0.0)");
    else
      sp(o, "float(%s(notEqual(", fn == F_ANY ? "any" : "all"), gl_expr(o, x->a), sp(o, ", %s(0.0))))", gl_type(ta));
    break;
  case F_MUL:
    if (!ta.rows && !tb.rows)
      sp(o, "("), A, sp(o, " * "), B, sp(o, ")");
    else if (ta.rows && tb.rows)
      sp(o, "("), gl_expr(o, x->a), sp(o, " * "), gl_expr(o, x->b), sp(o, ")");
    else if (ta.rows && tb.n == 1)
      sp(o, "("), gl_expr(o, x->a), sp(o, " * "), gl_expr(o, x->b), sp(o, ")");
    else if (!ta.rows)
      sp(o, "("), gl_as(o, x->a, tb.rows), sp(o, " * "), gl_expr(o, x->b), sp(o, ")");
    else
      sp(o, "("), gl_expr(o, x->a), sp(o, " * "), gl_as(o, x->b, ta.cols), sp(o, ")");
    break;
  case F_FFT:    sp(o, "fftv("), gl_as(o, x->a, 1), sp(o, ")"); break;
  case F_FFT_HZ: sp(o, "fftv("), gl_as(o, x->a, 1), sp(o, " / 24000.0)"); break;
  default: o->bad = true, g_bad_at = __LINE__;
  }
#undef A
#undef B
#undef C3
}

static void gl_lvalue(Out *o, const Node *x) { /* x: an N_ASSIGN */
  const VarInfo *var = NULL;
  for (int i = 0; i < o->sh->nvars; i++)
    if (o->sh->vars[i].slot == x->slot) var = &o->sh->vars[i];
  if (!var) {
    o->bad = true, g_bad_at = __LINE__;
    return;
  }
  sp(o, "v%d", x->slot);
  bool whole = x->fn == var->ty.n;
  for (int k = 0; k < x->fn && whole && x->fn <= 4; k++) whole = x->sw[k] == k;
  if (!whole && x->fn <= 4 && var->ty.n > 1) {
    sp(o, ".");
    for (int k = 0; k < x->fn; k++) sp(o, "%c", "xyzw"[x->sw[k] & 3]);
  }
}

/* One of the built-in numbers, by its place in ShaderEnv. */
static void gl_env(Out *o, int slot) {
  sp(o, "E[%d].%c", slot / 4, "xyzw"[slot % 4]);
}

static void gl_expr(Out *o, const Node *x) {
  int n = x->ty.n;
  switch (x->op) {
  case N_CONST: gl_num(o, x->k[0]); break;
  case N_CONST4:
    if (n == 1) {
      gl_num(o, x->k[0]);
      break;
    }
    sp(o, "%s(", gl_type(x->ty));
    for (int k = 0; k < n; k++) sp(o, k ? ", " : ""), gl_num(o, x->k[k]);
    sp(o, ")");
    break;
  case N_VAR: sp(o, "v%d", x->slot); break;
  case N_UNI:
    if (x->ty.rows) { /* E holds it row by row; GLSL builds column by column */
      sp(o, "%s(", gl_type(x->ty));
      for (int c = 0; c < x->ty.cols; c++)
        for (int r = 0; r < x->ty.rows; r++) sp(o, "%s", c || r ? ", " : ""), gl_env(o, x->slot + r * x->ty.cols + c);
      sp(o, ")");
    } else if (n == 1) {
      gl_env(o, x->slot);
    } else {
      sp(o, "%s(", gl_type(x->ty));
      for (int k = 0; k < n; k++) sp(o, "%s", k ? ", " : ""), gl_env(o, x->slot + k);
      sp(o, ")");
    }
    break;
  case N_ROW:
    sp(o, "%s(", gl_type(x->ty));
    for (int c = 0; c < x->a->ty.cols; c++) sp(o, c ? ", " : ""), sp(o, "("), gl_expr(o, x->a), sp(o, ")[%d][%d]", c, x->fn);
    sp(o, ")");
    break;
  case N_TEXSIZE: sp(o, "TS[%d]", x->fn < 0 ? 0 : x->fn); break;
  case N_SWIZ:
    if (x->a->ty.n == 1) {
      sp(o, "%s(", gl_type(x->ty)), gl_expr(o, x->a), sp(o, ")");
    } else {
      sp(o, "("), gl_expr(o, x->a), sp(o, ").");
      for (int k = 0; k < n; k++) sp(o, "%c", "xyzw"[x->sw[k] & 3]);
    }
    break;
  case N_NEG: sp(o, "(-"), gl_expr(o, x->a), sp(o, ")"); break;
  case N_NOT:
    if (n == 1)
      sp(o, "float("), gl_expr(o, x->a), sp(o, " == 0.0)");
    else
      sp(o, "%s(equal(", gl_type(x->ty)), gl_expr(o, x->a), sp(o, ", %s(0.0)))", gl_type(x->ty));
    break;
  case N_BIN: {
    static const char *arith[] = {"+", "-", "*", "/"};
    static const char *cmp1[]  = {"<", ">", "<=", ">=", "==", "!="};
    static const char *cmpn[]  = {"lessThan", "greaterThan", "lessThanEqual", "greaterThanEqual", "equal", "notEqual"};
    int  op  = x->sub;
    bool mat = x->a->ty.rows || x->b->ty.rows;
    if (op <= B_DIV) {
      sp(o, "(");
      if (mat) gl_expr(o, x->a); else gl_as(o, x->a, n);
      sp(o, " %s ", arith[op]);
      if (mat) gl_expr(o, x->b); else gl_as(o, x->b, n);
      sp(o, ")");
    } else if (op == B_MOD) {
      sp(o, "fmodh("), gl_as(o, x->a, n), sp(o, ", "), gl_as(o, x->b, n), sp(o, ")");
    } else if (op <= B_NE) {
      if (n == 1)
        sp(o, "float("), gl_as(o, x->a, 1), sp(o, " %s ", cmp1[op - B_LT]), gl_as(o, x->b, 1), sp(o, ")");
      else
        sp(o, "%s(%s(", gl_type(x->ty), cmpn[op - B_LT]), gl_as(o, x->a, n), sp(o, ", "), gl_as(o, x->b, n), sp(o, "))");
    } else if (n == 1) {
      sp(o, "float("), gl_as(o, x->a, 1), sp(o, " != 0.0 %s ", op == B_AND ? "&&" : "||"), gl_as(o, x->b, 1), sp(o, " != 0.0)");
    } else if (op == B_AND) {
      sp(o, "%s(notEqual(", gl_type(x->ty)), gl_as(o, x->a, n), sp(o, " * "), gl_as(o, x->b, n), sp(o, ", %s(0.0)))", gl_type(x->ty));
    } else {
      sp(o, "%s(notEqual(abs(", gl_type(x->ty)), gl_as(o, x->a, n), sp(o, ") + abs("), gl_as(o, x->b, n), sp(o, "), %s(0.0)))", gl_type(x->ty));
    }
    break;
  }
  case N_SEL:
    if (x->a->ty.n == 1) {
      sp(o, "("), gl_expr(o, x->a), sp(o, " != 0.0 ? "), gl_as(o, x->b, n), sp(o, " : "), gl_as(o, x->c, n), sp(o, ")");
    } else {
      sp(o, "mix("), gl_as(o, x->c, n), sp(o, ", "), gl_as(o, x->b, n);
      sp(o, ", %s(notEqual(", gl_type(tyv(n))), gl_as(o, x->a, n), sp(o, ", %s(0.0))))", gl_type(tyv(n)));
    }
    break;
  case N_CALL: gl_call(o, x); break;
  case N_TEX: {
    int at = -1, kind = x->fn & 0xFF;
    for (int i = 0; i < o->ntex; i++)
      if (o->tex[i] == x->fn) at = i;
    if (at < 0 && o->ntex < 24) at = o->ntex, o->tex[o->ntex++] = x->fn;
    if (at < 0) {
      o->bad = true, g_bad_at = __LINE__;
      break;
    }
    bool vol = kind == TEX_VOL_LQ || kind == TEX_VOL_HQ, rgb = kind <= TEX_BLUR3;
    sp(o, rgb ? "vec4(texture(S%d, " : "texture(S%d, ", at), gl_as(o, x->a, vol ? 3 : 2), sp(o, rgb ? ").rgb, 1.0)" : ")");
    break;
  }
  case N_CTOR:
    if (x->ty.rows) {
      if (x->nargs == 1 && x->args[0]->ty.n == 1) { /* one number: every entry */
        sp(o, "(%s(1.0) * ", gl_type(x->ty)), gl_expr(o, x->args[0]), sp(o, ")");
        break;
      }
      /* the values come row by row; GLSL wants them column by column */
      const Node *from[16];
      int         part[16], total = 0;
      for (int j = 0; j < x->nargs; j++)
        for (int k = 0; k < x->args[j]->ty.n && total < 16; k++) from[total] = x->args[j], part[total] = k, total++;
      if (total < x->ty.n) {
        o->bad = true, g_bad_at = __LINE__;
        break;
      }
      sp(o, "%s(", gl_type(x->ty));
      for (int c = 0; c < x->ty.cols; c++)
        for (int r = 0; r < x->ty.rows; r++) {
          int at = r * x->ty.cols + c;
          sp(o, c || r ? ", " : "");
          if (from[at]->ty.n == 1)
            gl_expr(o, from[at]);
          else if (from[at]->ty.rows)
            sp(o, "("), gl_expr(o, from[at]), sp(o, ")[%d][%d]", part[at] % from[at]->ty.cols, part[at] / from[at]->ty.cols);
          else
            sp(o, "("), gl_expr(o, from[at]), sp(o, ").%c", "xyzw"[part[at] & 3]);
        }
      sp(o, ")");
      break;
    }
    if (n == 1) {
      gl_as(o, x->args[0], 1);
      break;
    }
    sp(o, "%s(", gl_type(x->ty));
    for (int j = 0, got = 0; j < x->nargs && got < n; got += x->args[j]->ty.n, j++) sp(o, j ? ", " : ""), gl_expr(o, x->args[j]);
    sp(o, ")");
    break;
  case N_CAST:
    if (x->ty.rows) {
      sp(o, "%s(", gl_type(x->ty)), gl_expr(o, x->a), sp(o, ")");
    } else if (x->sub) {
      sp(o, "trunc("), gl_as(o, x->a, n), sp(o, ")");
    } else
      gl_as(o, x->a, n);
    break;
  case N_UCALL: {
    const Func *f = &o->sh->funcs[x->fn];
    sp(o, "f%d(", x->fn);
    for (int j = 0; j < f->nparams; j++) sp(o, j ? ", " : ""), gl_as(o, x->args[j], f->pty[j].n);
    sp(o, ")");
    break;
  }
  case N_ASSIGN: {
    static const char *ops[] = {"=", "+=", "-=", "*=", "/="};
    int cnt = x->fn;
    sp(o, "(");
    gl_lvalue(o, x);
    if (x->sub - 1 == B_MOD) {
      sp(o, " = fmodh("), gl_lvalue(o, x), sp(o, ", "), gl_as(o, x->a, cnt > 4 ? x->a->ty.n : cnt), sp(o, "))");
      break;
    }
    if (x->sub > 5) {
      o->bad = true, g_bad_at = __LINE__;
      break;
    }
    sp(o, " %s ", ops[x->sub]);
    if (cnt > 4) gl_expr(o, x->a); else gl_as(o, x->a, cnt);
    sp(o, ")");
    break;
  }
  default: o->bad = true, g_bad_at = __LINE__;
  }
}

static void gl_block(Out *o, const Node *st, const Func *fn);

static void gl_one(Out *o, const Node *st, const Func *fn) { /* a statement on its own, as a block */
  sp(o, "{\n");
  if (st) {
    if (st->op == S_BLOCK)
      gl_block(o, st->a, fn);
    else {
      Node one = *st;
      one.next = NULL;
      gl_block(o, &one, fn);
    }
  }
  sp(o, "}\n");
}

static void gl_block(Out *o, const Node *st, const Func *fn) {
  for (; st && !o->bad; st = st->next) {
    switch (st->op) {
    case S_EXPR:
      if (st->a && (st->a->op == N_ASSIGN || st->a->op == N_UCALL)) gl_expr(o, st->a), sp(o, ";\n");
      break;
    case S_BLOCK: sp(o, "{\n"), gl_block(o, st->a, fn), sp(o, "}\n"); break;
    case S_IF:
      sp(o, "if ("), gl_as(o, st->a, 1), sp(o, " != 0.0) ");
      gl_one(o, st->b, fn);
      if (st->c) sp(o, "else "), gl_one(o, st->c, fn);
      break;
    case S_LOOP:
      sp(o, "for (int guard = 0; guard < 512 && "), gl_as(o, st->a, 1), sp(o, " != 0.0; guard++) {\n");
      gl_one(o, st->b, fn);
      gl_block(o, st->c, fn);
      sp(o, "}\n");
      break;
    case S_RETURN:
      if (st->a && fn && fn->ret.n)
        sp(o, "return "), gl_as(o, st->a, fn->ret.n), sp(o, ";\n");
      else
        sp(o, "return;\n");
      break;
    case S_BREAK: sp(o, "break;\n"); break;
    }
  }
}

/* The shader as a GLSL fragment shader, malloc'd; NULL if it uses something
   that has no translation. `tex` gets the texture each sampler S<i> wants. */
char *shader_glsl(const Shader *s, int tex[24], int *ntex) {
  Out body = {0}, head = {0};
  body.sh = head.sh = s;
  for (int i = 0; i < s->nfuncs && !body.bad; i++) {
    const Func *f = &s->funcs[i];
    sp(&body, "%s f%d(", f->ret.n ? gl_type(f->ret) : "void", i);
    for (int j = 0; j < f->nparams; j++) sp(&body, "%s%s a%d", j ? ", " : "", gl_type(f->pty[j]), j);
    sp(&body, ") {\n");
    for (int j = 0; j < f->nparams; j++) sp(&body, "v%d = a%d;\n", f->pslot[j], j);
    gl_block(&body, f->body, f);
    if (f->ret.n) sp(&body, "return %s(0.0);\n", gl_type(f->ret));
    sp(&body, "}\n");
  }
  sp(&body, "void main() {\nv0 = uv_in; v2 = uvo_in;\n"
            "vec2 d_ = vec2((uvo_in.x * 2.0 - 1.0) * asp.x, (1.0 - uvo_in.y * 2.0) * asp.y);\n"
            "v4 = length(d_); v5 = atan(d_.y, d_.x);\n");
  gl_block(&body, s->init, NULL);
  gl_block(&body, s->body ? s->body->a : NULL, NULL);
  sp(&body, "o = vec4(v6, 1.0);\n}\n");

  /* The built-in values go four to a vec4: OpenGL ES promises room for only
     224 such values in a shader, and counts a lone number as a whole one.
     The spectrum has its own array, declared only by the shaders that read it. */
  bool fft = body.s && strstr(body.s, "fftv(");
  sp(&head, GLSL_HEAD "uniform vec4 E[%d];\nuniform vec4 TS[16];\nuniform vec2 asp;\n"
            "in vec2 uv_in;\nin vec2 uvo_in;\nout vec4 o;\n", (int)(offsetof(ShaderEnv, fft) / sizeof(float) + 3) / 4);
  for (int i = 0; i < body.ntex; i++) {
    int kind = body.tex[i] & 0xFF;
    sp(&head, "uniform %s S%d;\n", kind == TEX_VOL_LQ || kind == TEX_VOL_HQ ? "sampler3D" : "sampler2D", i);
  }
  sp(&head, "float fmodh(float a, float b) { return a - b * trunc(a / b); }\n"
            "vec2 fmodh(vec2 a, vec2 b) { return a - b * trunc(a / b); }\n"
            "vec3 fmodh(vec3 a, vec3 b) { return a - b * trunc(a / b); }\n"
            "vec4 fmodh(vec4 a, vec4 b) { return a - b * trunc(a / b); }\n");
  if (fft)
    sp(&head, "uniform vec4 F[128];\nfloat ffte(int i) { return F[i >> 2][i & 3]; }\n"
              "float fftv(float p) { p = clamp(p, 0.0, 1.0) * 510.99; int i = int(p); return mix(ffte(i), ffte(i + 1), p - float(i)); }\n");
  for (int i = 0; i < s->nvars; i++) {
    Ty t = s->vars[i].ty;
    sp(&head, "%s v%d = %s(0.0);\n", gl_type(t), s->vars[i].slot, gl_type(t));
  }
  if (body.bad) {
    free(body.s), free(head.s);
    return NULL;
  }
  sp(&head, "%s", "");
  size_t total = head.n + body.n + 1;
  char  *out   = malloc(total);
  memcpy(out, head.s, head.n);
  memcpy(out + head.n, body.s ? body.s : "", body.n + (body.s ? 1 : 0));
  out[total - 1] = 0;
  memcpy(tex, body.tex, sizeof body.tex);
  *ntex = body.ntex;
  free(body.s), free(head.s);
  return out;
}

/* The noise pictures, for milkgl.c to hand to the graphics chip. */
const uint8_t *shader_noise(int kind, int *size, bool *volume) {
  *volume = kind >= TEX_VOL_LQ;
  *size   = *volume || kind == TEX_NOISE_LITE ? 32 : 256;
  return *volume ? g_vol[kind - TEX_VOL_LQ] : g_noise[kind - TEX_NOISE_LQ];
}

const uint8_t *shader_texture_pixels(int slot, int *w, int *h) {
  if (slot < 0 || slot >= USER_TEX || !g_user[slot].px) return NULL;
  return *w = g_user[slot].w, *h = g_user[slot].h, g_user[slot].px;
}
