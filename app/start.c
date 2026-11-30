/* Startup for GuZic as its own PS5 app (Makefile.app). Adapted from the
 * FLEX PS5 client (github.com/MrRobotto512/FLEX, ps5-client/app/start.c).
 *
 * A payload gets its start from the payload SDK's crt1.o, which expects to be
 * injected into a running app by a loader. An app is started by the system
 * itself: the loader calls _start with the process parameters (argc, then the
 * argv array) and a teardown function. We set up the C library, run the
 * constructors, call main, and when main returns ask the system to close the
 * app, which takes us back to the home screen. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

typedef void (*hook)(void);

void _init_env(void *params);
int  sceSystemServiceLoadExec(const char *path, char *const argv[]);
int  main(int argc, char **argv);

extern hook __preinit_array_start[] __attribute__((weak));
extern hook __preinit_array_end[] __attribute__((weak));
extern hook __init_array_start[] __attribute__((weak));
extern hook __init_array_end[] __attribute__((weak));
extern hook __fini_array_start[] __attribute__((weak));
extern hook __fini_array_end[] __attribute__((weak));

static void run(hook *first, hook *last) {
  if (first && last)
    for (; first != last; first++) (*first)();
}

static void fini(void) {
  if (!__fini_array_start || !__fini_array_end) return;
  for (hook *h = __fini_array_end; h != __fini_array_start;) (*--h)();
}

/* The payload SDK's libc.a (linked for emulated TLS and getaddrinfo) routes
 * dlopen and executable mappings through the payload loader in its crt1.o,
 * which an app doesn't have. GuZic loads nothing at run time and never
 * maps code, so these only need to say no. */
void *__dlopen(const char *path, int mode) {
  (void)path, (void)mode;
  return NULL;
}
void *__dlsym(void *handle, const char *name) {
  (void)handle, (void)name;
  return NULL;
}
int __dlclose(void *handle) {
  (void)handle;
  return -1;
}
char *__dlerror(void) {
  return "no dynamic loading in the GuZic app";
}
int __dladdr(const void *addr, void *info) {
  (void)addr, (void)info;
  return 0;
}
int kernel_mprotect(int pid, intptr_t addr, size_t len, int prot) {
  (void)pid, (void)addr, (void)len, (void)prot;
  return -1;
}

/* System functions the app loader leaves unbound. An app gets only some
 * system modules loaded with it; calls into one that isn't are calls to
 * address 0. SDL's PS5 port sets up the USB keyboard and the system's
 * text-input dialog, which GuZic doesn't use, so Makefile.app routes
 * those calls here (--wrap): they go through when the loader bound the
 * function and fail politely when not. */
#define GUARDED(X)                                                                         \
  X(sceKeyboardInit) X(sceKeyboardOpen) X(sceKeyboardClose) X(sceKeyboardReadState)       \
  X(sceImeDialogInit) X(sceImeDialogGetStatus) X(sceImeDialogGetResult) X(sceImeDialogTerm)
#define WRAP(name)                                                                          \
  extern int __real_##name(long, long, long, long, long, long) __attribute__((weak));       \
  int __wrap_##name(long a, long b, long c, long d, long e, long f) {                       \
    return __real_##name ? __real_##name(a, b, c, d, e, f) : (int)0x80020002; /* not loaded */ \
  }
GUARDED(WRAP)

/* SDL's screen setup takes one 64 MB block of screen memory from
 * sceKernelAllocateMainDirectMemory. A failed allocation is retried the way
 * working apps ask for screen memory, and logged either way. */
size_t sceKernelGetDirectMemorySize(void);
int    sceKernelAvailableDirectMemorySize(long start, long end, size_t align, long *phys, size_t *size);
int    sceKernelAllocateDirectMemory(long start, long end, size_t len, size_t align, int type, long *phys);
int    __real_sceKernelAllocateMainDirectMemory(size_t len, size_t align, int type, long *phys);
int    __real_sceVideoOutOpen(int user, int bus, int index, const void *param);

int __wrap_sceKernelAllocateMainDirectMemory(size_t len, size_t align, int type, long *phys) {
  int r = __real_sceKernelAllocateMainDirectMemory(len, align, type, phys);
  if (r == 0) return 0;
  size_t pool = sceKernelGetDirectMemorySize(), avail = 0;
  long   at   = 0;
  sceKernelAvailableDirectMemorySize(0, (long)pool, align, &at, &avail);
  int again = sceKernelAllocateDirectMemory(0, (long)pool, len, align, type, phys);
  fprintf(stderr,
          "app: screen memory: %zu MB from main direct memory failed (0x%08x); direct memory "
          "%zu MB, %zu MB free; asking directly %s (0x%08x)\n",
          len >> 20, (unsigned)r, pool >> 20, avail >> 20, again == 0 ? "worked" : "failed",
          (unsigned)again);
  return again;
}

int __wrap_sceVideoOutOpen(int user, int bus, int index, const void *param) {
  int h = __real_sceVideoOutOpen(user, bus, index, param);
  if (h < 0) fprintf(stderr, "app: sceVideoOutOpen failed (0x%08x)\n", (unsigned)h);
  return h;
}

/* An app's stdout and stderr go nowhere anyone can read, so they go to a file
 * in the app's data folder instead (the previous run's stays as
 * app-log.1.txt). In an app the C library's stderr isn't file descriptor 2,
 * so the streams themselves are swapped. */
#define APP_DIR "/data/homebrew/GuZic"
#define APP_LOG APP_DIR "/app-log"
static void capture_output(void) {
  mkdir(APP_DIR, 0777);
  rename(APP_LOG ".txt", APP_LOG ".1.txt");
  FILE *f = fopen(APP_LOG ".txt", "w");
  if (!f) return;
  setvbuf(f, NULL, _IONBF, 0);
  stdout = f;
  stderr = f;
}

__attribute__((visibility("default"), noreturn)) void _start(void *params, hook teardown) {
  int    argc = *(int *)params;
  char **argv = (char **)((uint8_t *)params + sizeof(uint64_t));
  _init_env(params);
  if (teardown) atexit(teardown);
  atexit(fini);
  run(__preinit_array_start, __preinit_array_end);
  run(__init_array_start, __init_array_end);
  capture_output();
  fprintf(stderr, "app: starting\n");
  int status = main(argc, argv);
  fprintf(stderr, "app: main returned %d, closing the app\n", status);
  sceSystemServiceLoadExec("exit", NULL); /* closes the app; returns only if refused */
  exit(status);
}

/* zstd (pulled in by curl) refers to optional tracing hooks through weak
 * symbols. A payload leaves them at 0; the app converter wants every symbol
 * resolved, so they are defined here. Returning 0 means "not tracing". */
unsigned long long ZSTD_trace_compress_begin(const void *cctx) {
  (void)cctx;
  return 0;
}
void ZSTD_trace_compress_end(unsigned long long ctx, const void *trace) {
  (void)ctx, (void)trace;
}
unsigned long long ZSTD_trace_decompress_begin(const void *dctx) {
  (void)dctx;
  return 0;
}
void ZSTD_trace_decompress_end(unsigned long long ctx, const void *trace) {
  (void)ctx, (void)trace;
}

/* curl marks every socket close-on-exec with fcntl(F_SETFD), and treats a
 * refusal as a failed connection. Inside an app the console's sockets refuse
 * it ("Invalid argument"). Makefile.app routes fcntl here (--wrap): calls go
 * through, and the ones a socket refuses are answered in a way that lets
 * networking code carry on. Each kind of refusal is logged once. */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

int __real_fcntl(int fd, int cmd, ...);

int __wrap_fcntl(int fd, int cmd, ...) {
  static int told;
  va_list    ap;
  va_start(ap, cmd);
  long arg = va_arg(ap, long);
  va_end(ap);

  int r = __real_fcntl(fd, cmd, arg);
  if (r >= 0) return r;
  int why = errno;
  int bit = cmd == F_SETFD ? 1 : cmd == F_GETFD ? 2 : cmd == F_SETFL ? 4 : cmd == F_GETFL ? 8 : 16;
  if (!(told & bit)) {
    told |= bit;
    fprintf(stderr, "app: fcntl(%d, cmd %d, 0x%lx) refused: errno %d\n", fd, cmd, arg, why);
  }
  switch (cmd) {
  case F_SETFD: /* close-on-exec means nothing here: an app never execs */
  case F_GETFD:
    return 0;
  case F_GETFL:
    return O_RDWR;
  case F_SETFL: {
    /* the only flag networking code changes is O_NONBLOCK; set it the
       socket way instead */
    int on = (arg & O_NONBLOCK) != 0;
    if (ioctl(fd, FIONBIO, &on) == 0) return 0;
    if (setsockopt(fd, SOL_SOCKET, 0x1200 /* the console's SO_NBIO */, &on, sizeof on) == 0) return 0;
    if (!(told & 32)) {
      told |= 32;
      fprintf(stderr, "app: could not make socket %d %sblocking: errno %d\n", fd, on ? "non-" : "", errno);
    }
    errno = why;
    return -1;
  }
  default:
    errno = why;
    return -1;
  }
}
