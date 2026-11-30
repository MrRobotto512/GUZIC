/*
 * The expression language of MilkDrop presets ("EEL"): the per-frame,
 * per-vertex, custom wave and custom shape equations.
 *
 * Code is a list of statements such as "zoom = 1 + 0.1*sin(time);". Every
 * value is a double. Each block of code belongs to a VM, which holds its
 * variables and its "megabuf" memory; reg00..reg99 and gmegabuf are shared
 * by all VMs. Code is compiled to a tree and run by walking it.
 */
#include "milk.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum {
  O_NUM, O_VAR, O_SEQ, O_SET, O_SETOP, O_NEG, O_NOT,
  O_ADD, O_SUB, O_MUL, O_DIV, O_MOD, O_POW, O_BOR, O_BAND, O_LOR, O_LAND,
  O_EQ, O_NE, O_LT, O_GT, O_LE, O_GE, O_IF, O_MEM, O_GMEM,
  O_SIN, O_COS, O_TAN, O_ASIN, O_ACOS, O_ATAN, O_ATAN2, O_SQR, O_SQRT, O_EXP, O_LOG, O_LOG10,
  O_ABS, O_MIN, O_MAX, O_SIGN, O_RAND, O_INT, O_FLOOR, O_CEIL, O_SIGMOID, O_INVSQRT,
  O_LOOP, O_WHILE
};

struct EelNode {
  short           op, sub;
  struct EelNode *a, *b, *c, *next;
  double         *var;
  double          num;
  EelVM          *vm;
};

static double   g_reg[100];
static double  *g_gmb[EEL_MB_BLOCKS];
static uint32_t g_seed = 0x2545F491u;

static uint32_t rnd(void) {
  g_seed ^= g_seed << 13, g_seed ^= g_seed >> 17, g_seed ^= g_seed << 5;
  return g_seed;
}

double *eel_var(EelVM *vm, const char *name) {
  if (!strncmp(name, "reg", 3) && isdigit((unsigned char)name[3]) && isdigit((unsigned char)name[4]) && !name[5])
    return &g_reg[(name[3] - '0') * 10 + (name[4] - '0')];
  for (int i = 0; i < vm->n; i++)
    if (!strcmp(vm->name[i], name)) return &vm->val[i];
  if (vm->n == EEL_MAXVARS) return &vm->spare;
  vm->name[vm->n] = strdup(name);
  vm->val[vm->n]  = 0;
  return &vm->val[vm->n++];
}

void eel_vm_free(EelVM *vm) {
  for (int i = 0; i < vm->n; i++) free(vm->name[i]);
  for (int i = 0; i < EEL_MB_BLOCKS; i++) free(vm->mb[i]);
  memset(vm, 0, sizeof *vm);
}

void eel_reset_globals(void) {
  memset(g_reg, 0, sizeof g_reg);
  for (int i = 0; i < EEL_MB_BLOCKS; i++) free(g_gmb[i]), g_gmb[i] = NULL;
}

static double *mem_slot(double **blocks, double idx) {
  if (!(idx > -0.5 && idx < (double)EEL_MB_BLOCKS * EEL_MB_SIZE - 1)) return NULL;
  int i = (int)(idx + 0.0001), b = i / EEL_MB_SIZE;
  if (!blocks[b]) blocks[b] = calloc(EEL_MB_SIZE, sizeof(double));
  return blocks[b] ? &blocks[b][i % EEL_MB_SIZE] : NULL;
}

/* ------------------------------------------------------------- compiling */

static struct {
  const char *s;
  EelVM      *vm;
  EelNode    *all;
  bool        err;
  int         depth;
} P;

static EelNode *mk(int op, EelNode *a, EelNode *b, EelNode *c) {
  EelNode *n = calloc(1, sizeof *n);
  n->op = (short)op, n->a = a, n->b = b, n->c = c, n->vm = P.vm;
  n->next = P.all, P.all = n;
  return n;
}

static EelNode *num(double v) {
  EelNode *n = mk(O_NUM, NULL, NULL, NULL);
  n->num = v;
  return n;
}

static void skip_ws(void) {
  for (;;) {
    while (isspace((unsigned char)*P.s)) P.s++;
    if (P.s[0] == '/' && P.s[1] == '/') {
      while (*P.s && *P.s != '\n') P.s++;
    } else if (P.s[0] == '/' && P.s[1] == '*') {
      P.s += 2;
      while (*P.s && !(P.s[0] == '*' && P.s[1] == '/')) P.s++;
      if (*P.s) P.s += 2;
    } else
      break;
  }
}

static EelNode *block(void);
static EelNode *assign(void);

static const struct {
  const char *name;
  short       op, args;
} FUNCS[] = {
    {"sin", O_SIN, 1},     {"cos", O_COS, 1},       {"tan", O_TAN, 1},     {"asin", O_ASIN, 1},
    {"acos", O_ACOS, 1},   {"atan", O_ATAN, 1},     {"atan2", O_ATAN2, 2}, {"sqr", O_SQR, 1},
    {"sqrt", O_SQRT, 1},   {"pow", O_POW, 2},       {"exp", O_EXP, 1},     {"log", O_LOG, 1},
    {"log10", O_LOG10, 1}, {"abs", O_ABS, 1},       {"min", O_MIN, 2},     {"max", O_MAX, 2},
    {"sign", O_SIGN, 1},   {"rand", O_RAND, 1},     {"int", O_INT, 1},     {"floor", O_FLOOR, 1},
    {"ceil", O_CEIL, 1},   {"sigmoid", O_SIGMOID, 2}, {"invsqrt", O_INVSQRT, 1}, {"if", O_IF, 3},
    {"band", O_LAND, 2},   {"bor", O_LOR, 2},       {"bnot", O_NOT, 1},    {"equal", O_EQ, 2},
    {"above", O_GT, 2},    {"below", O_LT, 2},      {"assign", O_SET, 2},  {"exec2", O_SEQ, 2},
    {"megabuf", O_MEM, 1}, {"gmegabuf", O_GMEM, 1}, {"loop", O_LOOP, 2},   {"while", O_WHILE, 1},
};

static EelNode *primary(void) {
  skip_ws();
  char c = *P.s;
  if (c == '(') {
    P.s++;
    EelNode *e = block();
    skip_ws();
    if (*P.s == ')')
      P.s++;
    else
      P.err = true;
    return e;
  }
  if (isdigit((unsigned char)c) || (c == '.' && isdigit((unsigned char)P.s[1]))) {
    char  *e;
    double v = strtod(P.s, &e);
    P.s      = e;
    return num(v);
  }
  if (c == '$') {
    if (!strncasecmp(P.s, "$pi", 3)) return P.s += 3, num(3.141592653589793);
    if (!strncasecmp(P.s, "$phi", 4)) return P.s += 4, num(1.618033988749895);
    if (!strncasecmp(P.s, "$e", 2)) return P.s += 2, num(2.718281828459045);
    if (tolower((unsigned char)P.s[1]) == 'x') {
      char *e;
      long  v = strtol(P.s + 2, &e, 16);
      P.s     = e;
      return num((double)v);
    }
  }
  if (isalpha((unsigned char)c) || c == '_') {
    char name[64];
    int  n = 0;
    while (isalnum((unsigned char)*P.s) || *P.s == '_') {
      if (n < 63) name[n++] = (char)tolower((unsigned char)*P.s);
      P.s++;
    }
    name[n] = 0;
    skip_ws();
    if (*P.s != '(') {
      EelNode *v = mk(O_VAR, NULL, NULL, NULL);
      v->var     = eel_var(P.vm, name);
      return v;
    }
    P.s++;
    EelNode *arg[3] = {NULL, NULL, NULL}, *extra = NULL;
    int      argc = 0;
    for (;;) {
      skip_ws();
      if (*P.s == ')') {
        P.s++;
        break;
      }
      EelNode *e = block();
      if (argc < 3)
        arg[argc] = e;
      else
        extra = extra ? mk(O_SEQ, extra, e, NULL) : e;
      argc++;
      skip_ws();
      if (*P.s == ',')
        P.s++;
      else if (*P.s != ')' || P.err) {
        P.err = true;
        return num(0);
      }
    }
    for (int i = 0; i < 3; i++)
      if (!arg[i]) arg[i] = num(0);
    if (!strcmp(name, "exec3")) return mk(O_SEQ, arg[0], mk(O_SEQ, arg[1], arg[2], NULL), NULL);
    for (size_t i = 0; i < sizeof FUNCS / sizeof FUNCS[0]; i++)
      if (!strcmp(name, FUNCS[i].name)) return mk(FUNCS[i].op, arg[0], arg[1], arg[2]);
    /* an unknown function: run its arguments and give 0 */
    return mk(O_SEQ, arg[0], mk(O_SEQ, arg[1], mk(O_SEQ, arg[2], num(0), NULL), NULL), NULL);
  }
  P.err = true;
  return num(0);
}

static EelNode *unary(void) {
  skip_ws();
  if (++P.depth > 200) {
    P.err = true, P.depth--;
    return num(0);
  }
  EelNode *r;
  if (*P.s == '-')
    P.s++, r = mk(O_NEG, unary(), NULL, NULL);
  else if (*P.s == '+')
    P.s++, r = unary();
  else if (*P.s == '!')
    P.s++, r = mk(O_NOT, unary(), NULL, NULL);
  else {
    r = primary();
    for (;;) { /* x[i] is megabuf(x + i) */
      skip_ws();
      if (*P.s != '[') break;
      P.s++;
      skip_ws();
      EelNode *idx = *P.s == ']' ? num(0) : block();
      skip_ws();
      if (*P.s == ']')
        P.s++;
      else
        P.err = true;
      r = mk(O_MEM, mk(O_ADD, r, idx, NULL), NULL, NULL);
    }
  }
  P.depth--;
  return r;
}

static EelNode *power(void) {
  EelNode *l = unary();
  for (;;) {
    skip_ws();
    if (*P.s == '^' && P.s[1] != '=')
      P.s++, l = mk(O_POW, l, unary(), NULL);
    else
      return l;
  }
}

static EelNode *mul(void) {
  EelNode *l = power();
  for (;;) {
    skip_ws();
    char c = *P.s;
    if ((c == '*' || c == '/' || c == '%') && P.s[1] != '=')
      P.s++, l = mk(c == '*' ? O_MUL : c == '/' ? O_DIV : O_MOD, l, power(), NULL);
    else
      return l;
  }
}

static EelNode *add(void) {
  EelNode *l = mul();
  for (;;) {
    skip_ws();
    char c = *P.s;
    if ((c == '+' || c == '-') && P.s[1] != '=')
      P.s++, l = mk(c == '+' ? O_ADD : O_SUB, l, mul(), NULL);
    else
      return l;
  }
}

static EelNode *bits(void) {
  EelNode *l = add();
  for (;;) {
    skip_ws();
    char c = *P.s;
    if ((c == '|' || c == '&') && P.s[1] != c && P.s[1] != '=')
      P.s++, l = mk(c == '|' ? O_BOR : O_BAND, l, add(), NULL);
    else
      return l;
  }
}

static EelNode *compare(void) {
  EelNode *l = bits();
  for (;;) {
    skip_ws();
    const char *s = P.s;
    int         op = -1, len = 2;
    if (s[0] == '=' && s[1] == '=') op = O_EQ;
    else if (s[0] == '!' && s[1] == '=') op = O_NE;
    else if (s[0] == '<' && s[1] == '=') op = O_LE;
    else if (s[0] == '>' && s[1] == '=') op = O_GE;
    else if (s[0] == '<') op = O_LT, len = 1;
    else if (s[0] == '>') op = O_GT, len = 1;
    if (op < 0) return l;
    P.s += len;
    if (*P.s == '=') P.s++; /* === and !== */
    l = mk(op, l, bits(), NULL);
  }
}

static EelNode *logic(void) {
  EelNode *l = compare();
  for (;;) {
    skip_ws();
    if (P.s[0] == '&' && P.s[1] == '&')
      P.s += 2, l = mk(O_LAND, l, compare(), NULL);
    else if (P.s[0] == '|' && P.s[1] == '|')
      P.s += 2, l = mk(O_LOR, l, compare(), NULL);
    else
      return l;
  }
}

static EelNode *assign(void) {
  EelNode *l = logic();
  skip_ws();
  if (*P.s == '?') {
    P.s++;
    EelNode *a = assign(), *b = NULL;
    skip_ws();
    if (*P.s == ':') P.s++, b = assign();
    return mk(O_IF, l, a, b ? b : num(0));
  }
  if (*P.s == '=' && P.s[1] != '=') {
    P.s++;
    return mk(O_SET, l, assign(), NULL);
  }
  static const char  ops[]  = "+-*/%^|&";
  static const short code[] = {O_ADD, O_SUB, O_MUL, O_DIV, O_MOD, O_POW, O_BOR, O_BAND};
  const char        *at     = *P.s ? strchr(ops, *P.s) : NULL;
  if (at && P.s[1] == '=') {
    P.s += 2;
    EelNode *n = mk(O_SETOP, l, assign(), NULL);
    n->sub     = code[at - ops];
    return n;
  }
  return l;
}

/* Statements up to the end, a ')' or a ','; the value is the last one's. */
static EelNode *block(void) {
  EelNode *head = NULL, *tail = NULL; /* s1, or SEQ(s1, SEQ(s2, s3)) with tail the innermost SEQ */
  for (;;) {
    skip_ws();
    if (!*P.s || *P.s == ')' || *P.s == ',' || *P.s == ']' || P.err) break;
    if (*P.s == ';') {
      P.s++;
      continue;
    }
    const char *before = P.s;
    EelNode    *e      = assign();
    if (P.s == before) P.err = true;
    if (!head)
      head = e;
    else if (!tail)
      head = tail = mk(O_SEQ, head, e, NULL);
    else
      tail->b = mk(O_SEQ, tail->b, e, NULL), tail = tail->b;
  }
  return head ? head : num(0);
}

EelNode *eel_compile(EelVM *vm, const char *src, EelNode **owner) {
  if (!src) return NULL;
  P.s = src, P.vm = vm, P.all = *owner, P.err = false, P.depth = 0;
  EelNode *root = block();
  skip_ws();
  if (*P.s) P.err = true;
  *owner = P.all;
  return P.err ? NULL : root;
}

void eel_free_nodes(EelNode **owner) {
  for (EelNode *n = *owner, *next; n; n = next) next = n->next, free(n);
  *owner = NULL;
}

/* --------------------------------------------------------------- running */

#define NZ(x) (fabs(x) > 0.00001)

static double binop(int op, double a, double b) {
  switch (op) {
  case O_ADD: return a + b;
  case O_SUB: return a - b;
  case O_MUL: return a * b;
  case O_DIV: return b == 0 ? 0 : a / b;
  case O_MOD: {
    if (!(fabs(a) < 2e9) || !(fabs(b) < 2e9)) return 0;
    int ib = (int)b;
    return ib ? (double)((int)a % ib) : 0;
  }
  case O_POW: {
    double r = pow(a, b);
    return isfinite(r) ? r : 0;
  }
  case O_BOR:  return (fabs(a) < 2e9 && fabs(b) < 2e9) ? (double)((int)a | (int)b) : 0;
  case O_BAND: return (fabs(a) < 2e9 && fabs(b) < 2e9) ? (double)((int)a & (int)b) : 0;
  }
  return 0;
}

static double ev(const EelNode *n);

static double *lvalue(const EelNode *n) {
  switch (n->op) {
  case O_VAR:  return n->var;
  case O_MEM:  return mem_slot(n->vm->mb, ev(n->a));
  case O_GMEM: return mem_slot(g_gmb, ev(n->a));
  }
  return NULL;
}

static double ev(const EelNode *n) {
  for (;;) {
    double a;
    switch (n->op) {
    case O_NUM: return n->num;
    case O_VAR: return *n->var;
    case O_SEQ:
      ev(n->a);
      n = n->b;
      continue;
    case O_SET: {
      double  v = ev(n->b);
      double *p = lvalue(n->a);
      if (p) *p = v;
      return v;
    }
    case O_SETOP: {
      double  v = ev(n->b);
      double *p = lvalue(n->a);
      if (!p) return 0;
      return *p = binop(n->sub, *p, v);
    }
    case O_NEG: return -ev(n->a);
    case O_NOT: return NZ(ev(n->a)) ? 0 : 1;
    case O_ADD: case O_SUB: case O_MUL: case O_DIV: case O_MOD: case O_POW: case O_BOR: case O_BAND:
      a = ev(n->a);
      return binop(n->op, a, ev(n->b));
    case O_LOR:  return (NZ(ev(n->a)) || NZ(ev(n->b))) ? 1 : 0;
    case O_LAND: return (NZ(ev(n->a)) && NZ(ev(n->b))) ? 1 : 0;
    case O_EQ: a = ev(n->a); return fabs(a - ev(n->b)) < 0.00001 ? 1 : 0;
    case O_NE: a = ev(n->a); return fabs(a - ev(n->b)) < 0.00001 ? 0 : 1;
    case O_LT: a = ev(n->a); return a < ev(n->b) ? 1 : 0;
    case O_GT: a = ev(n->a); return a > ev(n->b) ? 1 : 0;
    case O_LE: a = ev(n->a); return a <= ev(n->b) ? 1 : 0;
    case O_GE: a = ev(n->a); return a >= ev(n->b) ? 1 : 0;
    case O_IF:
      n = NZ(ev(n->a)) ? n->b : n->c;
      continue;
    case O_MEM: {
      double *p = mem_slot(n->vm->mb, ev(n->a));
      return p ? *p : 0;
    }
    case O_GMEM: {
      double *p = mem_slot(g_gmb, ev(n->a));
      return p ? *p : 0;
    }
    case O_SIN:   return sin(ev(n->a));
    case O_COS:   return cos(ev(n->a));
    case O_TAN:   return tan(ev(n->a));
    case O_ASIN:  a = ev(n->a); return asin(a < -1 ? -1 : a > 1 ? 1 : a);
    case O_ACOS:  a = ev(n->a); return acos(a < -1 ? -1 : a > 1 ? 1 : a);
    case O_ATAN:  return atan(ev(n->a));
    case O_ATAN2: a = ev(n->a); return atan2(a, ev(n->b));
    case O_SQR:   a = ev(n->a); return a * a;
    case O_SQRT:  return sqrt(fabs(ev(n->a)));
    case O_INVSQRT: a = fabs(ev(n->a)); return a > 0 ? 1.0 / sqrt(a) : 0;
    case O_EXP:   a = exp(ev(n->a)); return isfinite(a) ? a : 0;
    case O_LOG:   a = ev(n->a); return a > 0 ? log(a) : 0;
    case O_LOG10: a = ev(n->a); return a > 0 ? log10(a) : 0;
    case O_ABS:   return fabs(ev(n->a));
    case O_MIN: { a = ev(n->a); double b = ev(n->b); return a < b ? a : b; }
    case O_MAX: { a = ev(n->a); double b = ev(n->b); return a > b ? a : b; }
    case O_SIGN:  a = ev(n->a); return a < 0 ? -1 : a > 0 ? 1 : 0;
    case O_RAND: {
      a = floor(ev(n->a));
      if (!(a >= 1)) a = 1;
      if (a > 2e9) a = 2e9;
      return (double)(rnd() % (uint32_t)a);
    }
    case O_INT:   a = ev(n->a); return isfinite(a) ? trunc(a) : 0;
    case O_FLOOR: a = ev(n->a); return isfinite(a) ? floor(a) : 0;
    case O_CEIL:  a = ev(n->a); return isfinite(a) ? ceil(a) : 0;
    case O_SIGMOID: {
      a        = ev(n->a);
      double t = 1 + exp(-a * ev(n->b));
      return NZ(t) && isfinite(t) ? 1.0 / t : 0;
    }
    case O_LOOP: {
      a = ev(n->a);
      int count = a > 1048576 ? 1048576 : a >= 1 ? (int)a : 0;
      while (count-- > 0) ev(n->b);
      return 0;
    }
    case O_WHILE: {
      int cap = 1048576;
      while (cap-- > 0 && NZ(ev(n->a))) {}
      return 0;
    }
    }
    return 0;
  }
}

void eel_run(const EelNode *code) {
  if (code) ev(code);
}
