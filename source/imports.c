/* Bionic (Android libc) -> newlib/libnx shims for the GD .so files */
#define _GNU_SOURCE
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <wchar.h>
#include <wctype.h>
#include <math.h>
#include <time.h>
#include <locale.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <malloc.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <EGL/egl.h>
#include "common.h"
#include "so_util.h"

/* ------------------------------------------------------------------ */
/* stdio: bionic's stdin/stdout/stderr live in __sF[3] (152 bytes each) */
#define BIONIC_FILE_SIZE 152
static char b_sF[3 * BIONIC_FILE_SIZE];
uint64_t b_stack_chk_guard = 0x5a17c0de5a17c0deULL;

/* bionic also exports stdin/stdout/stderr as FILE* variables */
static void *b_stdin_p = b_sF, *b_stdout_p = b_sF + BIONIC_FILE_SIZE, *b_stderr_p = b_sF + 2 * BIONIC_FILE_SIZE;

static FILE *F(FILE *fp) {
  char *p = (char *)fp;
  if (p >= b_sF && p < b_sF + sizeof(b_sF)) {
    int idx = (p - b_sF) / BIONIC_FILE_SIZE;
    if (idx == 0) return stdin;
    return g_log ? g_log : stderr; /* stdout/stderr -> our log */
  }
  return fp;
}

/* Android-specific paths -> our save directory */
static const char *remap_path(const char *in, char *buf, size_t len) {
  static const char *prefixes[] = {"/data/data/", "/data/user/0/", "/data/user_de/0/"};
  if (!in) return in;
  /* Geode builds "<base>/save/..." from getBaseDirectory(): follow the active profile's save dir */
  {
    static char legacy[300];
    if (!legacy[0]) snprintf(legacy, sizeof(legacy), "%s/save", g_base_dir);
    size_t ll = strlen(legacy);
    if (strcmp(legacy, g_save_dir) && !strncmp(in, legacy, ll) && (in[ll] == '/' || in[ll] == 0)) {
      snprintf(buf, len, "%s%s", g_save_dir, in + ll);
      return buf;
    }
  }
  /* OpenSSL's compiled-in CA bundle path (from the developer's machine) -> our bundle */
  if (strstr(in, "/ssl/cert.pem") || strstr(in, "ca-certificates.crt")) { snprintf(buf, len, "%s/cacert.pem", g_base_dir); return buf; }
  for (int i = 0; i < 3; i++) {
    size_t pl = strlen(prefixes[i]);
    if (strncmp(in, prefixes[i], pl)) continue;
    const char *rest = in + pl;
    const char *slash = strchr(rest, '/'); /* skip package name */
    snprintf(buf, len, "%s%s", g_save_dir, slash ? slash : "/");
    return buf;
  }
  return in;
}

/* /dev/urandom & co. do not exist on Horizon: emulate them with the system RNG */
#define URANDOM_FD 0x7ff0
static int is_random_path(const char *p) {
  return p && (!strcmp(p, "/dev/urandom") || !strcmp(p, "/dev/random") || !strcmp(p, "/dev/srandom"));
}
static int rand_readfn(void *c, char *buf, size_t n) { (void)c; randomGet(buf, n); return n; }

/* The .apk is read as a zip with many tiny seeks; keep it in RAM once and serve it from there. */
static char *g_apk_buf;
static size_t g_apk_size;
static int load_apk(const char *p) {
  if (g_apk_buf) return 0;
  uint64_t t0 = now_ms();
  FILE *f = fopen(p, "rb");
  if (!f) return -1;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  char *b = malloc(sz);
  if (!b) { fclose(f); log_printf("apk: no memory for %ld bytes", sz); return -1; }
  size_t got = 0;
  while (got < (size_t)sz) {
    size_t r = fread(b + got, 1, (size_t)sz - got > 0x400000 ? 0x400000 : (size_t)sz - got, f);
    if (!r) break;
    got += r;
  }
  fclose(f);
  if (got != (size_t)sz) { free(b); log_printf("apk: short read %zu/%ld", got, sz); return -1; }
  g_apk_buf = b;
  g_apk_size = sz;
  log_printf("apk: %s loaded into RAM (%ld MB) in %llu ms", p, sz >> 20, (unsigned long long)(now_ms() - t0));
  return 0;
}

/* ---- Android AAssetManager over the in-RAM APK (FMOD loads GD's built-in sounds this way) ---- */
static char g_apk_path[512];
typedef struct { const uint8_t *data; int64_t len, pos; uint8_t *own; } b_asset;
/* deflated APK entries are inflated with GD's own zlib */
typedef struct { const uint8_t *next_in; unsigned avail_in; unsigned long total_in; uint8_t *next_out; unsigned avail_out;
                 unsigned long total_out; const char *msg; void *state, *zalloc, *zfree, *opaque; int data_type;
                 unsigned long adler, reserved; } b_zstream;
static uint8_t *apk_inflate(const uint8_t *src, uint32_t csize, uint32_t usize) {
  static int (*init2)(b_zstream *, int, const char *, int);
  static int (*inf)(b_zstream *, int);
  static int (*end)(b_zstream *);
  if (!init2) {
    so_module *gd = so_by_name("libcocos2dcpp.so");
    if (!gd) return NULL;
    init2 = so_symbol(gd, "inflateInit2_"); inf = so_symbol(gd, "inflate"); end = so_symbol(gd, "inflateEnd");
    if (!init2 || !inf || !end) { init2 = NULL; return NULL; }
  }
  uint8_t *out = malloc(usize ? usize : 1);
  if (!out) return NULL;
  b_zstream z;
  memset(&z, 0, sizeof(z));
  z.next_in = src; z.avail_in = csize; z.next_out = out; z.avail_out = usize;
  if (init2(&z, -15, "1.2.8", (int)sizeof(z)) != 0) { free(out); return NULL; }
  int r = inf(&z, 4 /* Z_FINISH */);
  end(&z);
  if (r != 1 /* Z_STREAM_END */ || z.total_out != usize) { log_printf("apk: inflate failed (%d)", r); free(out); return NULL; }
  return out;
}
static const uint8_t *apk_find_ex(const char *name, int64_t *len, uint8_t **own);
static const uint8_t *apk_find_ex(const char *name, int64_t *len, uint8_t **own) {
  if (!g_apk_buf && (!g_apk_path[0] || load_apk(g_apk_path))) return NULL;
  const uint8_t *z = (const uint8_t *)g_apk_buf;
  size_t n = g_apk_size, eocd = 0;
  for (size_t i = n >= 22 ? n - 22 : 0; i > 0 && i + 0x10000 + 22 > n; i--)
    if (z[i] == 0x50 && z[i + 1] == 0x4b && z[i + 2] == 5 && z[i + 3] == 6) { eocd = i; break; }
  if (!eocd) return NULL;
  uint16_t cnt; uint32_t cd;
  memcpy(&cnt, z + eocd + 10, 2); memcpy(&cd, z + eocd + 16, 4);
  size_t nl = strlen(name);
  for (uint32_t k = 0, p = cd; k < cnt && p + 46 <= n; k++) {
    uint16_t method, fnl, exl, cml; uint32_t csize, usize, loff;
    memcpy(&method, z + p + 10, 2); memcpy(&csize, z + p + 20, 4); memcpy(&usize, z + p + 24, 4);
    memcpy(&fnl, z + p + 28, 2); memcpy(&exl, z + p + 30, 2); memcpy(&cml, z + p + 32, 2); memcpy(&loff, z + p + 42, 4);
    if (fnl == nl + 7 && !memcmp(z + p + 46, "assets/", 7) && !memcmp(z + p + 53, name, nl)) {
      uint16_t lfn, lex;
      memcpy(&lfn, z + loff + 26, 2); memcpy(&lex, z + loff + 28, 2);
      const uint8_t *data = z + loff + 30 + lfn + lex;
      *len = usize;
      if (method == 0) return data;
      if (method != 8) { log_printf("asset %s: compression method %u unsupported", name, method); return NULL; }
      *own = apk_inflate(data, csize, usize);
      return *own;
    }
    p += 46 + fnl + exl + cml;
  }
  return NULL;
}
static void *b_AAssetManager_fromJava(void *env, void *obj) { (void)env; (void)obj; return (void *)0x1000; }
static void *b_AAssetManager_open(void *mgr, const char *name, int mode) {
  (void)mgr; (void)mode;
  while (name && *name == '/') name++;
  int64_t len = 0;
  uint8_t *own = NULL;
  const uint8_t *d = name ? apk_find_ex(name, &len, &own) : NULL;
  static int lg;
  if (!d) { if (lg++ < 60) log_printf("AAssetManager_open(%s): not found", name ? name : "-"); return NULL; }
  b_asset *a = calloc(1, sizeof(*a));
  if (!a) { free(own); return NULL; }
  a->data = d; a->len = len; a->own = own;
  return a;
}
static int b_AAsset_read(b_asset *a, void *buf, size_t n) {
  int64_t left = a->len - a->pos;
  if ((int64_t)n > left) n = left;
  memcpy(buf, a->data + a->pos, n);
  a->pos += n;
  return (int)n;
}
static int64_t b_AAsset_seek64(b_asset *a, int64_t off, int whence) {
  int64_t np = whence == 0 ? off : whence == 1 ? a->pos + off : whence == 2 ? a->len + off : -1;
  if (np < 0 || np > a->len) return -1;
  return a->pos = np;
}
static long b_AAsset_seek(b_asset *a, long off, int whence) { return (long)b_AAsset_seek64(a, off, whence); }
static int64_t b_AAsset_getLength64(b_asset *a) { return a->len; }
static long b_AAsset_getLength(b_asset *a) { return (long)a->len; }
static int64_t b_AAsset_getRemainingLength64(b_asset *a) { return a->len - a->pos; }
static long b_AAsset_getRemainingLength(b_asset *a) { return (long)(a->len - a->pos); }
static const void *b_AAsset_getBuffer(b_asset *a) { return a->data; }
static int b_AAsset_openFileDescriptor(b_asset *a, long *start, long *len) { (void)a; (void)start; (void)len; return -1; }
static int b_AAsset_isAllocated(b_asset *a) { (void)a; return 0; }
static void b_AAsset_close(b_asset *a) { if (a) free(a->own); free(a); }

static int g_fopen_count;
/* Save files are written to "<name>.tmp" and only replace the real file once fclose succeeded, so a crash or a
   power-off in the middle of a save never destroys the previous one (GD truncates and rewrites in place). */
typedef struct { FILE *f; char tmp[520], dst[512]; } b_pending;
static b_pending g_pending_w[16];
static Mutex g_pending_lock;
static FILE *open_atomic(const char *p, const char *mode) {
  size_t sl = strlen(g_save_dir);
  if (mode[0] != 'w' || strchr(mode, '+') || strncmp(p, g_save_dir, sl) || p[sl] != '/') return NULL;
  mutexLock(&g_pending_lock);
  b_pending *slot = NULL;
  for (int i = 0; i < 16; i++) if (!g_pending_w[i].f) { slot = &g_pending_w[i]; break; }
  FILE *f = NULL;
  if (slot) {
    snprintf(slot->dst, sizeof(slot->dst), "%s", p);
    snprintf(slot->tmp, sizeof(slot->tmp), "%s.tmp", p);
    f = fopen(slot->tmp, mode);
    slot->f = f;
  }
  mutexUnlock(&g_pending_lock);
  return f;
}
static int close_atomic(FILE *f) {
  mutexLock(&g_pending_lock);
  b_pending *slot = NULL;
  for (int i = 0; i < 16; i++) if (g_pending_w[i].f == f) { slot = &g_pending_w[i]; break; }
  if (!slot) { mutexUnlock(&g_pending_lock); return fclose(f); }
  b_pending s = *slot;
  slot->f = NULL;
  mutexUnlock(&g_pending_lock);
  int err = ferror(f);
  int r = fclose(f);
  if (r == 0 && !err) {
    remove(s.dst);
    if (rename(s.tmp, s.dst) != 0) { log_printf("save: rename %s failed (errno %d)", s.tmp, errno); return EOF; }
  } else {
    log_printf("save: writing %s failed, previous file kept", s.dst);
    remove(s.tmp);
    return EOF;
  }
  return 0;
}

static FILE *b_fopen(const char *path, const char *mode) {
  char buf[512];
  const char *p = remap_path(path, buf, sizeof(buf));
  if (is_random_path(p)) return funopen(NULL, rand_readfn, NULL, NULL, NULL);
  int readonly = mode && mode[0] == 'r' && !strchr(mode, '+');
  size_t pl = p ? strlen(p) : 0;
  if (readonly && pl > 4 && !strcasecmp(p + pl - 4, ".apk") && !g_apk_path[0]) snprintf(g_apk_path, sizeof(g_apk_path), "%s", p);
  if (readonly && pl > 4 && !strcasecmp(p + pl - 4, ".apk") && load_apk(p) == 0) {
    if (g_fopen_count++ < 300) log_printf("fopen(%s) -> RAM copy", p);
    return fmemopen(g_apk_buf, g_apk_size, "rb");
  }
  FILE *f = open_atomic(p, mode);
  if (!f) f = fopen(p, mode);
  if (!f) { log_printf("fopen(%s, %s) failed (errno %d)", p, mode, errno); return NULL; }
  /* the SD card is slow per request: big buffers (GD copies 20+ MB save files a few bytes at a time) */
  setvbuf(f, NULL, _IOFBF, readonly ? 0x10000 : 0x40000);
  if (g_fopen_count++ < 300) log_printf("fopen(%s, %s)", p, mode);
  return f;
}
static FILE *b_fdopen(int fd, const char *mode) { return fdopen(fd, mode); }
static int close_atomic(FILE *f);
static int b_fclose(FILE *f) { FILE *r = F(f); if (r == g_log || r == stdin) return 0; return close_atomic(r); }
static size_t b_fread(void *p, size_t s, size_t n, FILE *f) { return fread(p, s, n, F(f)); }
static size_t b_fwrite(const void *p, size_t s, size_t n, FILE *f) { return fwrite(p, s, n, F(f)); }
static int b_fseek(FILE *f, long o, int w) { return fseek(F(f), o, w); }
static int b_fseeko(FILE *f, off_t o, int w) { return fseeko(F(f), o, w); }
static long b_ftell(FILE *f) { return ftell(F(f)); }
static off_t b_ftello(FILE *f) { return ftello(F(f)); }
static int b_feof(FILE *f) { return feof(F(f)); }
static int b_ferror(FILE *f) { return ferror(F(f)); }
static int b_fflush(FILE *f) { return fflush(f ? F(f) : NULL); }
static char *b_fgets(char *s, int n, FILE *f) { return fgets(s, n, F(f)); }
static int b_fputs(const char *s, FILE *f) { return fputs(s, F(f)); }
static int b_fputc(int c, FILE *f) { return fputc(c, F(f)); }
static int b_getc(FILE *f) { return getc(F(f)); }
static int b_ungetc(int c, FILE *f) { return ungetc(c, F(f)); }
static int b_fileno(FILE *f) { return fileno(F(f)); }
static void b_setbuf(FILE *f, char *b) { (void)f; (void)b; }
static int b_vfprintf(FILE *f, const char *fmt, va_list ap) { return vfprintf(F(f), fmt, ap); }
static int b_fprintf(FILE *f, const char *fmt, ...) {
  va_list ap; va_start(ap, fmt); int r = vfprintf(F(f), fmt, ap); va_end(ap); return r;
}
static int b_printf(const char *fmt, ...) {
  va_list ap; va_start(ap, fmt); int r = vfprintf(g_log ? g_log : stdout, fmt, ap); va_end(ap); return r;
}

/* ------------------------------------------------------------------ */
/* files / fds */
struct bionic_stat {
  uint64_t st_dev, st_ino;
  uint32_t st_mode, st_nlink, st_uid, st_gid;
  uint64_t st_rdev, pad1;
  int64_t st_size;
  int32_t st_blksize, pad2;
  int64_t st_blocks;
  int64_t st_atime_, st_atime_ns, st_mtime_, st_mtime_ns, st_ctime_, st_ctime_ns;
  uint32_t unused4, unused5;
};
_Static_assert(sizeof(struct bionic_stat) == 128, "bionic stat size");

static void conv_stat(const struct stat *s, struct bionic_stat *b) {
  memset(b, 0, sizeof(*b));
  b->st_ino = s->st_ino;
  b->st_mode = s->st_mode;
  b->st_nlink = 1;
  b->st_size = s->st_size;
  b->st_blksize = 512;
  b->st_blocks = (s->st_size + 511) / 512;
  b->st_atime_ = s->st_atime;
  b->st_mtime_ = s->st_mtime;
  b->st_ctime_ = s->st_ctime;
}
static int b_stat(const char *path, struct bionic_stat *out) {
  char buf[512];
  struct stat s;
  int r = stat(remap_path(path, buf, sizeof(buf)), &s);
  if (r == 0) conv_stat(&s, out);
  return r;
}
static ssize_t b_read(int fd, void *buf, size_t n) {
  if (fd == URANDOM_FD) { randomGet(buf, n); return n; }
  if (net_fake_fd(fd)) return net_fake_read(fd, buf, n);
  return read(fd, buf, n);
}
static ssize_t b_write(int fd, const void *buf, size_t n) {
  if (net_fake_fd(fd)) return net_fake_write(fd, buf, n);
  return write(fd, buf, n);
}
static int b_close(int fd) {
  if (fd == URANDOM_FD) return 0;
  if (net_fake_fd(fd)) return net_fake_close(fd);
  return close(fd);
}
static int b_fstat(int fd, struct bionic_stat *out) {
  if (fd == URANDOM_FD) { memset(out, 0, sizeof(*out)); out->st_mode = 0020666; return 0; }
  struct stat s;
  int r = fstat(fd, &s);
  if (r == 0) conv_stat(&s, out);
  return r;
}
static int b_access(const char *path, int mode) {
  char buf[512];
  struct stat s;
  (void)mode;
  return stat(remap_path(path, buf, sizeof(buf)), &s);
}
static int b_open(const char *path, int flags, ...) {
  char buf[512];
  int mode = 0666;
  if (flags & 0100) { va_list ap; va_start(ap, flags); mode = va_arg(ap, int); va_end(ap); }
  int f = flags & 3;
  if (flags & 0100) f |= O_CREAT;
  if (flags & 0200) f |= O_EXCL;
  if (flags & 01000) f |= O_TRUNC;
  if (flags & 02000) f |= O_APPEND;
  const char *p = remap_path(path, buf, sizeof(buf));
  if (is_random_path(p)) return URANDOM_FD;
  int r = open(p, f, mode);
  if (r < 0) log_printf("open(%s, 0%o) failed (errno %d)", p, flags, errno);
  return r;
}
static int b_fcntl(int fd, int cmd, ...) {
  va_list ap; va_start(ap, cmd); long arg = va_arg(ap, long); va_end(ap);
  return net_fcntl(fd, cmd, arg);
}
static int b_mkdir(const char *path, mode_t m) { char buf[512]; return mkdir(remap_path(path, buf, sizeof(buf)), m); }
static int b_remove(const char *path) { char buf[512]; return remove(remap_path(path, buf, sizeof(buf))); }
static int b_rename(const char *a, const char *b) {
  char b1[512], b2[512];
  return rename(remap_path(a, b1, sizeof(b1)), remap_path(b, b2, sizeof(b2)));
}
static int b_chmod(const char *p, mode_t m) { (void)p; (void)m; return 0; }
static mode_t b_umask(mode_t m) { (void)m; return 022; }
static int b_dup2(int a, int b) { (void)a; (void)b; errno = EBADF; return -1; }
static int b_ioctl(int fd, unsigned long req, ...) {
  va_list ap; va_start(ap, req); void *arg = va_arg(ap, void *); va_end(ap);
  return net_ioctl(fd, req, arg);
}

struct bionic_dirent {
  uint64_t d_ino;
  int64_t d_off;
  uint16_t d_reclen;
  uint8_t d_type;
  char d_name[256];
};
static DIR *b_opendir(const char *path) { char buf[512]; return opendir(remap_path(path, buf, sizeof(buf))); }
static __thread struct bionic_dirent tl_dirent;
static struct bionic_dirent *b_readdir(DIR *d) {
  struct dirent *e = readdir(d);
  if (!e) return NULL;
  memset(&tl_dirent, 0, sizeof(tl_dirent));
  tl_dirent.d_ino = 1;
  tl_dirent.d_reclen = sizeof(tl_dirent);
#ifdef DT_DIR
  tl_dirent.d_type = e->d_type == DT_DIR ? 4 : 8;
#else
  tl_dirent.d_type = 8;
#endif
  strncpy(tl_dirent.d_name, e->d_name, 255);
  return &tl_dirent;
}
static int b_closedir(DIR *d) { return closedir(d); }

/* ------------------------------------------------------------------ */
/* memory mapping (anonymous memory and read-only file maps only) */
static void *b_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
  (void)addr;
  if ((prot & 4 /* PROT_EXEC */) && (flags & 0x20)) {
    void *x = xmem_alloc(len);
    if (!x) { errno = ENOMEM; return (void *)-1; }
    return x;
  }
  size_t sz = (len + 0xfff) & ~0xfffUL;
  void *p = memalign(0x1000, sz);
  if (!p) { errno = ENOMEM; return (void *)-1; }
  memset(p, 0, sz);
  if (!(flags & 0x20 /* MAP_ANONYMOUS */) && fd >= 0) {
    lseek(fd, off, SEEK_SET);
    if (read(fd, p, len) < 0) log_printf("mmap: read from fd %d failed", fd);
  }
  return p;
}
static int b_munmap(void *p, size_t len) { (void)len; if (!xmem_free(p)) free(p); return 0; }
static int b_mprotect(void *p, size_t l, int prot) { return xmem_protect(p, l, prot); }
static int b_madvise(void *p, size_t l, int a) { (void)p; (void)l; (void)a; return 0; }
static int b_mlock(const void *p, size_t l) { (void)p; (void)l; return 0; }

/* ------------------------------------------------------------------ */
/* time: newlib's gettimeofday on Horizon is coarse; GD derives its frame delta (and so
   its 240 TPS physics) from it. Use wall-clock seconds once, then the system tick. */
static int64_t g_rt_base_us;
static uint64_t g_mono_base_ns;
static void clock_init(void) {
  struct timeval tv;
  gettimeofday(&tv, NULL);
  g_rt_base_us = (int64_t)tv.tv_sec * 1000000LL + tv.tv_usec;
  g_mono_base_ns = now_ns();
}
static int b_gettimeofday(struct timeval *tv, void *tz) {
  int64_t us = g_rt_base_us + (int64_t)((now_ns() - g_mono_base_ns) / 1000ULL);
  if (tv) { tv->tv_sec = us / 1000000LL; tv->tv_usec = us % 1000000LL; }
  if (tz) memset(tz, 0, 8);
  return 0;
}
static long b_clock(void) { return (long)((now_ns() - g_mono_base_ns) / 1000ULL); } /* CLOCKS_PER_SEC = 1e6 on Android */
static int b_clock_gettime(int id, struct timespec *ts) {
  if (id == 0 || id == 5 /* REALTIME(_COARSE) */) {
    struct timeval tv;
    b_gettimeofday(&tv, NULL);
    ts->tv_sec = tv.tv_sec;
    ts->tv_nsec = tv.tv_usec * 1000;
    return 0;
  }
  uint64_t ns = now_ns();
  ts->tv_sec = ns / 1000000000ULL;
  ts->tv_nsec = ns % 1000000000ULL;
  return 0;
}
static int b_nanosleep(const struct timespec *req, struct timespec *rem) {
  svcSleepThread((s64)req->tv_sec * 1000000000LL + req->tv_nsec);
  if (rem) { rem->tv_sec = 0; rem->tv_nsec = 0; }
  return 0;
}
static int b_usleep(useconds_t us) { svcSleepThread((s64)us * 1000); return 0; }
static int b_sched_yield(void) { svcSleepThread(0); return 0; }

struct bionic_tm { int v[9]; long gmtoff; const char *zone; };
static struct bionic_tm *conv_tm(struct tm *t, struct bionic_tm *o) {
  if (!t) return NULL;
  o->v[0] = t->tm_sec; o->v[1] = t->tm_min; o->v[2] = t->tm_hour; o->v[3] = t->tm_mday;
  o->v[4] = t->tm_mon; o->v[5] = t->tm_year; o->v[6] = t->tm_wday; o->v[7] = t->tm_yday; o->v[8] = t->tm_isdst;
  o->gmtoff = 0; o->zone = "UTC";
  return o;
}
static __thread struct bionic_tm tl_tm;
static struct bionic_tm *b_localtime(const time_t *t) { return conv_tm(localtime(t), &tl_tm); }
static struct bionic_tm *b_gmtime(const time_t *t) { return conv_tm(gmtime(t), &tl_tm); }
static struct bionic_tm *b_gmtime_r(const time_t *t, struct bionic_tm *o) {
  struct tm tmp;
  return conv_tm(gmtime_r(t, &tmp), o);
}
static size_t b_strftime(char *s, size_t n, const char *f, const struct bionic_tm *bt) {
  struct tm t;
  memset(&t, 0, sizeof(t));
  t.tm_sec = bt->v[0]; t.tm_min = bt->v[1]; t.tm_hour = bt->v[2]; t.tm_mday = bt->v[3];
  t.tm_mon = bt->v[4]; t.tm_year = bt->v[5]; t.tm_wday = bt->v[6]; t.tm_yday = bt->v[7]; t.tm_isdst = bt->v[8];
  return strftime(s, n, f, &t);
}
static size_t b_strftime_l(char *s, size_t n, const char *f, const struct bionic_tm *bt, void *l) {
  (void)l; return b_strftime(s, n, f, bt);
}

/* ------------------------------------------------------------------ */
/* threads: bionic pthread objects hold a pointer to our own object at +8 */
static Mutex g_init_lock;

typedef struct { int type; Mutex m; uint64_t owner; uint32_t count; } bmutex;
typedef struct { CondVar cv; } bcond;
typedef struct { RwLock rw; } brw;

static inline uint64_t thread_tag(void) { return (uint64_t)(uintptr_t)armGetTls(); }

static void *get_ptr(void *obj) { void *p; memcpy(&p, (char *)obj + 8, sizeof(p)); __atomic_thread_fence(__ATOMIC_ACQUIRE); return p; }
static void set_ptr(void *obj, void *p) { __atomic_thread_fence(__ATOMIC_RELEASE); memcpy((char *)obj + 8, &p, sizeof(p)); }

static bmutex *get_mutex(void *obj) {
  bmutex *m = get_ptr(obj);
  if (m) return m;
  mutexLock(&g_init_lock);
  m = get_ptr(obj);
  if (!m) {
    m = calloc(1, sizeof(*m));
    int v = *(int *)obj;
    m->type = ((v >> 14) & 3) == 1 ? 1 : ((v >> 14) & 3) == 2 ? 2 : 0;
    set_ptr(obj, m);
  }
  mutexUnlock(&g_init_lock);
  return m;
}
static int b_pthread_mutexattr_init(int *a) { *a = 0; return 0; }
static int b_pthread_mutexattr_destroy(int *a) { (void)a; return 0; }
static int b_pthread_mutexattr_settype(int *a, int t) { *a = t; return 0; }
static int b_pthread_mutex_init(void *obj, const int *attr) {
  bmutex *m = calloc(1, sizeof(*m));
  m->type = attr ? (*attr & 3) : 0;
  memset(obj, 0, 8);
  set_ptr(obj, m);
  return 0;
}
static int b_pthread_mutex_destroy(void *obj) {
  bmutex *m = get_ptr(obj);
  if (m) { set_ptr(obj, NULL); free(m); }
  return 0;
}
static int b_pthread_mutex_lock(void *obj) {
  bmutex *m = get_mutex(obj);
  uint64_t me = thread_tag();
  if (m->owner == me) {
    if (m->type == 1) { m->count++; return 0; }
    if (m->type == 2) return 35; /* EDEADLK */
  }
  mutexLock(&m->m);
  m->owner = me;
  m->count = 1;
  return 0;
}
static int b_pthread_mutex_trylock(void *obj) {
  bmutex *m = get_mutex(obj);
  uint64_t me = thread_tag();
  if (m->owner == me && m->type == 1) { m->count++; return 0; }
  if (!mutexTryLock(&m->m)) return 16; /* EBUSY */
  m->owner = me;
  m->count = 1;
  return 0;
}
static int b_pthread_mutex_unlock(void *obj) {
  bmutex *m = get_mutex(obj);
  if (m->count > 1) { m->count--; return 0; }
  m->count = 0;
  m->owner = 0;
  mutexUnlock(&m->m);
  return 0;
}

static bcond *get_cond(void *obj) {
  bcond *c = get_ptr(obj);
  if (c) return c;
  mutexLock(&g_init_lock);
  c = get_ptr(obj);
  if (!c) { c = calloc(1, sizeof(*c)); condvarInit(&c->cv); set_ptr(obj, c); }
  mutexUnlock(&g_init_lock);
  return c;
}
static int b_pthread_cond_init(void *obj, const void *attr) {
  (void)attr;
  bcond *c = calloc(1, sizeof(*c));
  condvarInit(&c->cv);
  memset(obj, 0, 8);
  set_ptr(obj, c);
  return 0;
}
static int b_pthread_cond_destroy(void *obj) {
  bcond *c = get_ptr(obj);
  if (c) { set_ptr(obj, NULL); free(c); }
  return 0;
}
static int cond_wait_ns(void *cobj, void *mobj, int64_t ns) {
  bcond *c = get_cond(cobj);
  bmutex *m = get_mutex(mobj);
  uint32_t saved = m->count;
  m->owner = 0;
  m->count = 0;
  Result rc = ns < 0 ? condvarWait(&c->cv, &m->m) : condvarWaitTimeout(&c->cv, &m->m, ns);
  m->owner = thread_tag();
  m->count = saved;
  return R_FAILED(rc) ? 110 /* ETIMEDOUT */ : 0;
}
static int b_pthread_cond_wait(void *c, void *m) { return cond_wait_ns(c, m, -1); }
static int b_pthread_cond_timedwait(void *c, void *m, const struct timespec *abs) {
  struct timeval tv;
  b_gettimeofday(&tv, NULL);
  int64_t ns = (int64_t)(abs->tv_sec - tv.tv_sec) * 1000000000LL + (abs->tv_nsec - (int64_t)tv.tv_usec * 1000);
  if (ns < 0) ns = 0;
  return cond_wait_ns(c, m, ns);
}
static int b_pthread_cond_signal(void *c) { condvarWakeOne(&get_cond(c)->cv); return 0; }
static int b_pthread_cond_broadcast(void *c) { condvarWakeAll(&get_cond(c)->cv); return 0; }

static brw *get_rw(void *obj) {
  brw *r = get_ptr(obj);
  if (r) return r;
  mutexLock(&g_init_lock);
  r = get_ptr(obj);
  if (!r) { r = calloc(1, sizeof(*r)); rwlockInit(&r->rw); set_ptr(obj, r); }
  mutexUnlock(&g_init_lock);
  return r;
}
static int b_pthread_rwlock_init(void *obj, const void *a) {
  (void)a;
  brw *r = calloc(1, sizeof(*r));
  rwlockInit(&r->rw);
  memset(obj, 0, 8);
  set_ptr(obj, r);
  return 0;
}
static int b_pthread_rwlock_destroy(void *obj) {
  brw *r = get_ptr(obj);
  if (r) { set_ptr(obj, NULL); free(r); }
  return 0;
}
static int b_pthread_rwlock_rdlock(void *obj) { rwlockReadLock(&get_rw(obj)->rw); return 0; }
static int b_pthread_rwlock_wrlock(void *obj) { rwlockWriteLock(&get_rw(obj)->rw); return 0; }
static int b_pthread_rwlock_unlock(void *obj) {
  brw *r = get_rw(obj);
  if (rwlockIsWriteLockHeldByCurrentThread(&r->rw)) rwlockWriteUnlock(&r->rw);
  else rwlockReadUnlock(&r->rw);
  return 0;
}

static RMutex g_once_lock;
static int b_pthread_once(int *once, void (*fn)(void)) {
  if (__atomic_load_n(once, __ATOMIC_ACQUIRE) == 2) return 0;
  rmutexLock(&g_once_lock);
  if (*once != 2) {
    *once = 1;
    fn();
    __atomic_store_n(once, 2, __ATOMIC_RELEASE);
  }
  rmutexUnlock(&g_once_lock);
  return 0;
}

#define MAX_KEYS 256
static __thread void *tl_keys[MAX_KEYS];
static int g_next_key = 1;
static int b_pthread_key_create(int *key, void (*dtor)(void *)) {
  (void)dtor;
  int k = __atomic_fetch_add(&g_next_key, 1, __ATOMIC_SEQ_CST);
  if (k >= MAX_KEYS) return 11; /* EAGAIN */
  *key = k;
  return 0;
}
static int b_pthread_key_delete(int key) { (void)key; return 0; }
static void *b_pthread_getspecific(int key) { return (key > 0 && key < MAX_KEYS) ? tl_keys[key] : NULL; }
static int b_pthread_setspecific(int key, const void *v) {
  if (key <= 0 || key >= MAX_KEYS) return 22;
  tl_keys[key] = (void *)v;
  return 0;
}

typedef struct { uint32_t flags; uint32_t pad; size_t stacksize; int detach; } battr;
typedef struct bthread {
  Thread t;
  void *(*fn)(void *);
  void *arg;
  void *ret;
  int detached;
  int is_native;
} bthread;
static __thread bthread *tl_self;
static int b_gettid(void);

static int b_pthread_attr_init(battr *a) { memset(a, 0, sizeof(*a)); return 0; }
static int b_pthread_attr_destroy(battr *a) { (void)a; return 0; }
static int b_pthread_attr_setstacksize(battr *a, size_t s) { a->stacksize = s; return 0; }
static int b_pthread_attr_setdetachstate(battr *a, int d) { a->detach = d; return 0; }

/* bionic reads per-thread data through tpidr_el0 (slot 5 = stack canary at +0x28).
   Horizon leaves tpidr_el0 free (libnx uses tpidrro_el0), so give every thread
   that runs Android code its own bionic-style TLS block. */
void bionic_tls_setup(void) {
  uint64_t cur;
  __asm__ volatile("mrs %0, tpidr_el0" : "=r"(cur));
  if (cur) return;
  uint64_t *tls = calloc(16, sizeof(uint64_t));
  tls[0] = (uint64_t)(uintptr_t)tls;   /* self */
  tls[1] = (uint64_t)b_gettid();       /* thread id */
  tls[5] = b_stack_chk_guard;          /* TLS_SLOT_STACK_GUARD */
  __asm__ volatile("msr tpidr_el0, %0" ::"r"((uint64_t)(uintptr_t)tls));
}

/* registry of threads created by the Android code (for the watchdog) */
static bthread *g_threads[64];
static int g_nthreads;
static Handle g_save_threads[16];
static int g_nsave;
void threads_foreach(void (*cb)(Handle h, const char *what)) {
  char where[200];
  for (int i = 0; i < g_nthreads; i++) {
    bthread *b = g_threads[i];
    if (!b) continue;
    cb(b->t.handle, so_describe_addr((uintptr_t)b->fn, where, sizeof(where)));
  }
}

static void thread_entry(void *p) {
  bthread *b = p;
  bionic_tls_setup();
  tl_self = b;
  b->ret = b->fn(b->arg);
}
static int b_pthread_create(bthread **out, const battr *attr, void *(*fn)(void *), void *arg) {
  bthread *b = calloc(1, sizeof(*b));
  b->fn = fn;
  b->arg = arg;
  b->detached = attr ? attr->detach : 0;
  size_t stack = attr && attr->stacksize ? attr->stacksize : 0;
  if (stack < 0x100000) stack = 0x100000;
  stack = (stack + 0xfff) & ~0xfffUL;
  /* Horizon does not time-slice threads of equal priority on one core, and GD busy-waits
     on FMOD's loader thread: keep the game on core 0 and spread worker threads over 1 and 2. */
  static int next_core;
  int core = 1 + (__atomic_fetch_add(&next_core, 1, __ATOMIC_SEQ_CST) & 1);
  Result rc = threadCreate(&b->t, thread_entry, b, NULL, stack, 0x2C, core);
  if (R_FAILED(rc)) { core = -2; rc = threadCreate(&b->t, thread_entry, b, NULL, stack, 0x2C, -2); }
  if (R_FAILED(rc)) { log_printf("pthread_create: threadCreate failed 0x%x", rc); free(b); return 11; }
  rc = threadStart(&b->t);
  if (R_FAILED(rc)) { log_printf("pthread_create: threadStart failed 0x%x", rc); threadClose(&b->t); free(b); return 11; }
  *out = b;
  mutexLock(&g_init_lock);
  if (g_nthreads < 64) g_threads[g_nthreads++] = b;
  mutexUnlock(&g_init_lock);
  char where[200];
  const char *what = so_describe_addr((uintptr_t)fn, where, sizeof(where));
  log_printf("pthread_create: %s (stack 0x%zx, core %d)", what, stack, core);
  if (strstr(what, "GManager")) {   /* GD 2.2 writes its save files on these threads */
    mutexLock(&g_init_lock);
    g_save_threads[g_nsave++ & 15] = b->t.handle;
    mutexUnlock(&g_init_lock);
  }
  return 0;
}

/* Before the process exits: let GD's save threads finish writing (killing them lost the save). */
void threads_wait_saves(uint64_t max_ms) {
  uint64_t t0 = now_ms();
  int n = g_nsave < 16 ? g_nsave : 16;
  for (int i = 0; i < n; i++) {
    uint64_t used = now_ms() - t0;
    if (used >= max_ms) { log_printf("save threads: gave up waiting"); break; }
    Result rc = svcWaitSynchronizationSingle(g_save_threads[i], (max_ms - used) * 1000000ULL);
    (void)rc;
  }
  log_printf("save threads: %d waited, %llu ms", n, (unsigned long long)(now_ms() - t0));
}
static int b_pthread_join(bthread *b, void **ret) {
  if (!b || b->is_native) return 3; /* ESRCH */
  threadWaitForExit(&b->t);
  mutexLock(&g_init_lock);
  for (int i = 0; i < g_nthreads; i++) if (g_threads[i] == b) g_threads[i] = NULL;
  mutexUnlock(&g_init_lock);
  threadClose(&b->t);
  if (ret) *ret = b->ret;
  free(b);
  return 0;
}
static int b_pthread_detach(bthread *b) { if (b) b->detached = 1; return 0; }
static bthread *b_pthread_self(void) {
  if (!tl_self) { tl_self = calloc(1, sizeof(bthread)); tl_self->is_native = 1; }
  return tl_self;
}
static int b_pthread_equal(void *a, void *b) { return a == b; }
static int b_gettid(void) { return (int)(thread_tag() & 0x7fffffff); }

typedef struct { Semaphore s; } bsem;
static int b_sem_init(void *obj, int pshared, unsigned v) {
  (void)pshared;
  bsem *s = calloc(1, sizeof(*s));
  semaphoreInit(&s->s, v);
  set_ptr(obj, s);
  return 0;
}
static int b_sem_destroy(void *obj) { bsem *s = get_ptr(obj); if (s) { set_ptr(obj, NULL); free(s); } return 0; }
static int b_sem_post(void *obj) { semaphoreSignal(&((bsem *)get_ptr(obj))->s); return 0; }
static int b_sem_wait(void *obj) { semaphoreWait(&((bsem *)get_ptr(obj))->s); return 0; }

/* ------------------------------------------------------------------ */
/* locale (the C locale everywhere) */
static void *b_newlocale(int mask, const char *name, void *base) { (void)mask; (void)name; (void)base; return (void *)0x1000; }
static void b_freelocale(void *l) { (void)l; }
static void *b_uselocale(void *l) { (void)l; return (void *)-1L; }
static size_t b_ctype_get_mb_cur_max(void) { return MB_CUR_MAX; }
#define L1(name) static int b_##name##_l(int c, void *l) { (void)l; return name(c); }
L1(isdigit) L1(islower) L1(isupper) L1(isxdigit) L1(tolower) L1(toupper)
#define W1(name) static int b_##name##_l(wint_t c, void *l) { (void)l; return name(c); }
W1(iswalpha) W1(iswblank) W1(iswcntrl) W1(iswdigit) W1(iswlower) W1(iswprint) W1(iswpunct) W1(iswspace) W1(iswupper) W1(iswxdigit)
static wint_t b_towlower_l(wint_t c, void *l) { (void)l; return towlower(c); }
static wint_t b_towupper_l(wint_t c, void *l) { (void)l; return towupper(c); }
static int b_strcoll_l(const char *a, const char *b, void *l) { (void)l; return strcoll(a, b); }
static size_t b_strxfrm_l(char *d, const char *s, size_t n, void *l) { (void)l; return strxfrm(d, s, n); }
static int b_wcscoll_l(const wchar_t *a, const wchar_t *b, void *l) { (void)l; return wcscoll(a, b); }
static size_t b_wcsxfrm_l(wchar_t *d, const wchar_t *s, size_t n, void *l) { (void)l; return wcsxfrm(d, s, n); }
static long long b_strtoll_l(const char *s, char **e, int b, void *l) { (void)l; return strtoll(s, e, b); }
static unsigned long long b_strtoull_l(const char *s, char **e, int b, void *l) { (void)l; return strtoull(s, e, b); }
static long double b_strtold_l(const char *s, char **e, void *l) { (void)l; return strtold(s, e); }

/* ------------------------------------------------------------------ */
/* misc libc */
static void *b_memrchr(const void *s, int c, size_t n) {
  const unsigned char *p = (const unsigned char *)s + n;
  while (n--) if (*--p == (unsigned char)c) return (void *)p;
  return NULL;
}
static char *b_basename(const char *p) { const char *s = strrchr(p, '/'); return (char *)(s ? s + 1 : p); }
static int b_strerror_r(int e, char *buf, size_t n) { snprintf(buf, n, "%s", strerror(e)); return 0; }
static int b_isnanf(float f) { return isnan(f); }
static int b_signbit(double d) { return signbit(d) != 0; }
static void b_sincos(double x, double *s, double *c) { *s = sin(x); *c = cos(x); }
static void b_sincosf(float x, float *s, float *c) { *s = sinf(x); *c = cosf(x); }

static void b_abort(void) {
  char where[160];
  fatal_error("abort() called from %s", so_describe_addr((uintptr_t)__builtin_return_address(0), where, sizeof(where)));
}
static void b_exit(int code) { log_printf("exit(%d) called", code); fflush(g_log); exit(code); }
static void b_stack_chk_fail(void) {
  char where[160];
  fatal_error("stack smashing detected in %s", so_describe_addr((uintptr_t)__builtin_return_address(0), where, sizeof(where)));
}
static int b_cxa_atexit(void (*f)(void *), void *a, void *d) { (void)f; (void)a; (void)d; return 0; }
static void b_cxa_finalize(void *d) { (void)d; }
static int b_cxa_thread_atexit_impl(void (*f)(void *), void *a, void *d) { (void)f; (void)a; (void)d; return 0; }
static void b_assert2(const char *file, int line, const char *fn, const char *msg) {
  fatal_error("assert failed: %s:%d %s: %s", file, line, fn, msg);
}
static void b_FD_SET_chk(int fd, void *set, size_t sz) { (void)sz; ((uint64_t *)set)[fd / 64] |= 1ULL << (fd % 64); }

static const char *prio_name(int p) {
  static const char *n[] = {"?", "?", "V", "D", "I", "W", "E", "F", "S"};
  return (p >= 0 && p <= 8) ? n[p] : "?";
}
static int b_android_log_print(int prio, const char *tag, const char *fmt, ...) {
  char buf[1024];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  log_printf("[%s/%s] %s", prio_name(prio), tag ? tag : "", buf);
  return 1;
}
static int b_android_log_write(int prio, const char *tag, const char *msg) {
  log_printf("[%s/%s] %s", prio_name(prio), tag ? tag : "", msg);
  return 1;
}
static void b_android_set_abort_message(const char *m) { log_printf("abort message: %s", m); }

static long b_sysconf(int name) {
  switch (name) {
    case 0x06: return 100;                 /* _SC_CLK_TCK */
    case 0x27: case 0x28: return 0x1000;   /* _SC_PAGESIZE / _SC_PAGE_SIZE */
    case 0x60: case 0x61: return 3;        /* _SC_NPROCESSORS_CONF / ONLN */
    case 0x62: case 0x63: return 0x40000;  /* phys pages: 1 GiB */
    default: log_printf("sysconf(0x%x) unknown", name); return -1;
  }
}
static unsigned long b_getauxval(unsigned long t) { (void)t; return 0; }
static ssize_t b_getrandom(void *buf, size_t n, unsigned flags) { (void)flags; randomGet(buf, n); return (ssize_t)n; }
/* Linux futex on top of Horizon's address arbiter (Rust's std locks use it directly) */
static long do_futex(int *uaddr, int op, int val, const struct timespec *ts) {
  int cmd = op & 0x7f;
  if (cmd == 0 || cmd == 9) {                                  /* FUTEX_WAIT / FUTEX_WAIT_BITSET */
    s64 timeout = -1;
    if (ts) {
      timeout = (s64)ts->tv_sec * 1000000000LL + ts->tv_nsec;
      if (cmd == 9) {                                          /* absolute */
        struct timespec now;
        b_clock_gettime((op & 256) ? 0 : 1, &now);
        timeout -= (s64)now.tv_sec * 1000000000LL + now.tv_nsec;
        if (timeout < 0) timeout = 0;
      }
    }
    Result rc = svcWaitForAddress(uaddr, ArbitrationType_WaitIfEqual, val, timeout);
    if (R_SUCCEEDED(rc)) return 0;
    if (R_VALUE(rc) == KERNELRESULT(TimedOut)) { errno = 110; return -1; }
    errno = 11;                                                /* value changed: EAGAIN */
    return -1;
  }
  if (cmd == 1 || cmd == 10) {                                 /* FUTEX_WAKE / FUTEX_WAKE_BITSET */
    svcSignalToAddress(uaddr, SignalType_Signal, 0, val < 0 ? -1 : val);
    return 0;                                                  /* "woke nobody" is always a safe answer */
  }
  log_printf("futex op %d unsupported", op);
  errno = ENOSYS;
  return -1;
}
static long b_syscall(long n, ...) {
  if (n == 178) return b_gettid(); /* __NR_gettid */
  if (n == 98 || n == 278) {
    va_list ap; va_start(ap, n);
    long a0 = va_arg(ap, long), a1 = va_arg(ap, long), a2 = va_arg(ap, long), a3 = va_arg(ap, long);
    va_end(ap);
    if (n == 278) return b_getrandom((void *)a0, (size_t)a1, (unsigned)a2);
    return do_futex((int *)a0, (int)a1, (int)a2, (const struct timespec *)a3);
  }
  log_printf("syscall(%ld) unsupported", n);
  errno = ENOSYS;
  return -1;
}
static int ret0(void) { return 0; }
static int ret1(void) { return 1; }
static long retm1(void) { errno = ENOSYS; return -1; }
static void *retnull(void) { return NULL; }
static int b_getpwuid_r(unsigned uid, void *pw, char *buf, size_t n, void **res) {
  (void)uid; (void)pw; (void)buf; (void)n; *res = NULL; return 2;
}
static int b_gethostname(char *n, size_t l) { snprintf(n, l, "switch"); return 0; }

/* ---- more bionic libc (needed by Geode and mods) ---- */
static void *b_memcpy_x(void *d, const void *s, size_t n) { return xmem_write(d, s, 0, n) ? d : memcpy(d, s, n); }
static void *b_memmove_x(void *d, const void *s, size_t n) { return xmem_write(d, s, 0, n) ? d : memmove(d, s, n); }
static void *b_memset_x(void *d, int c, size_t n) { return xmem_write(d, NULL, c, n) ? d : memset(d, c, n); }
static void *b_memcpy_chk(void *d, const void *s, size_t n, size_t dl) { (void)dl; return b_memcpy_x(d, s, n); }
static void *b_memmove_chk(void *d, const void *s, size_t n, size_t dl) { (void)dl; return b_memmove_x(d, s, n); }
static void *b_memset_chk(void *d, int c, size_t n, size_t dl) { (void)dl; return b_memset_x(d, c, n); }
static void *b_memchr_chk(const void *s, int c, size_t n, size_t b) { (void)b; return memchr(s, c, n); }
static char *b_strchr_chk(const char *s, int c, size_t b) { (void)b; return strchr(s, c); }
static char *b_strrchr_chk(const char *s, int c, size_t b) { (void)b; return strrchr(s, c); }
static size_t b_strlen_chk(const char *s, size_t b) { (void)b; return strlen(s); }
static char *b_strncat_chk(char *d, const char *s, size_t n, size_t dl) { (void)dl; return strncat(d, s, n); }
static char *b_strncpy_chk(char *d, const char *s, size_t n, size_t dl) { (void)dl; return strncpy(d, s, n); }
static int b_vsnprintf_chk(char *b, size_t n, int fl, size_t sl, const char *f, va_list ap) { (void)fl; (void)sl; return vsnprintf(b, n, f, ap); }
static ssize_t b_read_chk(int fd, void *b, size_t n, size_t bs) { (void)bs; return b_read(fd, b, n); }
static ssize_t b_pread64(int fd, void *b, size_t n, off_t off) {
  off_t cur = lseek(fd, 0, SEEK_CUR);
  if (lseek(fd, off, SEEK_SET) < 0) return -1;
  ssize_t r = read(fd, b, n);
  lseek(fd, cur, SEEK_SET);
  return r;
}
static ssize_t b_pread64_chk(int fd, void *b, size_t n, off_t off, size_t bs) { (void)bs; return b_pread64(fd, b, n, off); }
static ssize_t b_pwrite64(int fd, const void *b, size_t n, off_t off) {
  off_t cur = lseek(fd, 0, SEEK_CUR);
  if (lseek(fd, off, SEEK_SET) < 0) return -1;
  ssize_t r = write(fd, b, n);
  lseek(fd, cur, SEEK_SET);
  return r;
}
static ssize_t b_readlink(const char *p, char *b, size_t n) { (void)p; (void)b; (void)n; errno = EINVAL; return -1; }
static ssize_t b_readlink_chk(const char *p, char *b, size_t n, size_t bs) { (void)bs; return b_readlink(p, b, n); }
static int b_open_2(const char *p, int fl) { return b_open(p, fl); }
static int b_FD_ISSET_chk(int fd, const unsigned long *set, size_t sz) { (void)sz; return (set[fd / 64] >> (fd % 64)) & 1; }
static int b_android_log_vprint(int prio, const char *tag, const char *fmt, va_list ap) {
  char buf[1024];
  vsnprintf(buf, sizeof(buf), fmt, ap);
  log_printf("[%s/%s] %s", prio_name(prio), tag ? tag : "", buf);
  return 1;
}
static int b_android_log_buf_print(int id, int prio, const char *tag, const char *fmt, ...) {
  (void)id;
  va_list ap; va_start(ap, fmt);
  int r = b_android_log_vprint(prio, tag, fmt, ap);
  va_end(ap);
  return r;
}
static int b_system_property_get(const char *n, char *v) { (void)n; v[0] = 0; return 0; }
static void b_arc4random_buf(void *b, size_t n) { randomGet(b, n); }
static int b_getentropy(void *b, size_t n) { randomGet(b, n); return 0; }
static int b_getpagesize(void) { return 0x1000; }
static const char *b_getprogname(void) { return "com.geode.launcher"; }
static char *b_getcwd(char *b, size_t n) {
  if (!b) { b = malloc(n ? n : 512); n = n ? n : 512; }
  snprintf(b, n, "%s", g_base_dir);
  return b;
}
static int b_unlink(const char *p) { char buf[512]; return unlink(remap_path(p, buf, sizeof(buf))); }
static int b_rmdir(const char *p) { char buf[512]; return rmdir(remap_path(p, buf, sizeof(buf))); }
static int b_ftruncate(int fd, off_t l) { return ftruncate(fd, l); }
static int b_fsync(int fd) { (void)fd; return 0; }
static int b_dup(int fd) { return dup(fd); }
static ssize_t b_sendfile(int out, int in, off_t *off, size_t n) {
  char buf[0x4000];
  size_t done = 0;
  if (off) lseek(in, *off, SEEK_SET);
  while (done < n) {
    ssize_t r = read(in, buf, n - done < sizeof(buf) ? n - done : sizeof(buf));
    if (r <= 0) break;
    if (write(out, buf, r) != r) break;
    done += r;
  }
  if (off) *off += done;
  return done;
}
static int b_mkdtemp_n;
static char *b_mkdtemp(char *t) {
  size_t l = strlen(t);
  if (l < 6) { errno = EINVAL; return NULL; }
  snprintf(t + l - 6, 7, "%06x", (unsigned)(armGetSystemTick() + b_mkdtemp_n++) & 0xffffff);
  return b_mkdir(t, 0700) == 0 ? t : NULL;
}
static char *b_realpath(const char *path, char *out) {
  char tmp[512], res[512];
  if (!path) { errno = EINVAL; return NULL; }
  const char *p = remap_path(path, tmp, sizeof(tmp));
  char full[1024];
  if (p[0] == '/') snprintf(full, sizeof(full), "%s", p);
  else snprintf(full, sizeof(full), "%s/%s", g_base_dir, p);
  /* collapse ".", ".." and duplicate slashes */
  size_t n = 0;
  res[0] = 0;
  for (char *tok = strtok(full, "/"); tok; tok = strtok(NULL, "/")) {
    if (!strcmp(tok, ".")) continue;
    if (!strcmp(tok, "..")) { while (n > 0 && res[n - 1] != '/') n--; if (n > 0) n--; res[n] = 0; continue; }
    n += snprintf(res + n, sizeof(res) - n, "/%s", tok);
    if (n >= sizeof(res)) { errno = ENAMETOOLONG; return NULL; }
  }
  if (!n) { res[0] = '/'; res[1] = 0; }
  struct stat st;
  if (stat(res, &st) != 0) { errno = ENOENT; return NULL; }
  if (!out) out = malloc(4096);
  if (out) strcpy(out, res);
  return out;
}
static void tm_from_b(const struct bionic_tm *bt, struct tm *t) {
  memset(t, 0, sizeof(*t));
  t->tm_sec = bt->v[0]; t->tm_min = bt->v[1]; t->tm_hour = bt->v[2]; t->tm_mday = bt->v[3];
  t->tm_mon = bt->v[4]; t->tm_year = bt->v[5]; t->tm_wday = bt->v[6]; t->tm_yday = bt->v[7]; t->tm_isdst = bt->v[8];
}
static struct bionic_tm *b_localtime_r(const time_t *tt, struct bionic_tm *o) { struct tm t; return conv_tm(localtime_r(tt, &t), o); }
static time_t b_mktime(struct bionic_tm *bt) { struct tm t; tm_from_b(bt, &t); time_t r = mktime(&t); conv_tm(&t, bt); return r; }
static time_t b_timegm(struct bionic_tm *bt) { return b_mktime(bt); }   /* no time zones here: UTC */
static char *b_strptime(const char *s, const char *f, struct bionic_tm *bt) {
  struct tm t; tm_from_b(bt, &t);
  char *r = strptime(s, f, &t);
  if (r) conv_tm(&t, bt);
  return r;
}
static int b_setvbuf(FILE *f, char *b, int m, size_t n) {
  FILE *r = F(f);
  if (r == g_log || r == stdin) return 0;
  return setvbuf(r, b, m, n);
}
static int b_posix_memalign(void **out, size_t al, size_t n) { void *p = memalign(al < 16 ? 16 : al, n ? n : 1); if (!p) return 12; *out = p; return 0; }
static int b_isatty(int fd) { (void)fd; return 0; }
static int b_truncate(const char *p, off_t l) { char buf[512]; return truncate(remap_path(p, buf, sizeof(buf)), l); }
static void b_pthread_exit(void *r) { (void)r; threadExit(); }
static void b_Exit(int c) { log_printf("_Exit(%d)", c); exit(c); }
static int b_raise(int sig) { log_printf("raise(%d)", sig); if (sig == 6) b_abort(); return 0; }

typedef struct { const char *fname; void *fbase; const char *sname; void *saddr; } b_dl_info;
static int b_dladdr(const void *addr, b_dl_info *info) {
  so_module *m = so_find_addr((uintptr_t)addr);
  if (!m) return 0;
  uintptr_t sa = 0;
  info->fname = m->name;
  info->fbase = (void *)m->base;
  info->sname = so_nearest_symbol((uintptr_t)addr, &sa);
  info->saddr = (void *)sa;
  return 1;
}

/* dl* */
static const char *g_dlerror = NULL;
static int dl_gl_handle;
static void *b_dlopen(const char *name, int flags) {
  (void)flags;
  if (!name) return &dl_gl_handle;
  for (so_module *m = so_list; m; m = m->next)
    if (strstr(name, m->name) || strstr(m->name, name)) return m;
  if (strstr(name, "GLES") || strstr(name, "EGL")) return &dl_gl_handle;
  if (strstr(name, "libandroid.so")) { log_printf("dlopen(%s) -> builtin (AAsset*)", name); return &dl_gl_handle; }
  if (strchr(name, '/')) {
    char buf[512];
    const char *p = remap_path(name, buf, sizeof(buf));
    struct stat st;
    if (stat(p, &st) == 0) {
      so_module *m = so_open(p, imports_resolve_dynamic);
      log_printf("dlopen(%s) -> %s", p, m ? "loaded" : "FAILED");
      xmem_commit();
      if (m) return m;
      g_dlerror = "failed to load library (see log)";
      return NULL;
    }
  }
  log_printf("dlopen(%s) -> NULL", name);
  g_dlerror = "library not found";
  return NULL;
}
static void *b_dlsym(void *h, const char *sym) {
  void *r = NULL;
  for (so_module *m = so_list; m; m = m->next) {
    if (h == m) { r = so_symbol(m, sym); goto out; }
  }
  for (so_module *m = so_list; m && !r; m = m->next) r = so_symbol(m, sym);
  if (!r) r = imports_lookup(sym);
out:
  if (!r) { log_printf("dlsym(%s) -> NULL", sym); g_dlerror = "symbol not found"; }
  return r;
}
static int b_dlclose(void *h) { (void)h; return 0; }
static const char *b_dlerror(void) { const char *e = g_dlerror; g_dlerror = NULL; return e; }

struct b_dl_phdr_info {
  uint64_t addr;
  const char *name;
  const void *phdr;
  uint16_t phnum;
  uint64_t adds, subs;
  size_t tls_modid;
  void *tls_data;
};
static int b_dl_iterate_phdr(int (*cb)(struct b_dl_phdr_info *, size_t, void *), void *data) {
  for (so_module *m = so_list; m; m = m->next) {
    if (!m->mapped) continue;
    struct b_dl_phdr_info info = {0};
    info.addr = m->base;
    info.name = m->name;
    info.phdr = (const void *)(m->base + m->phoff);
    info.phnum = m->phnum;
    int r = cb(&info, sizeof(info), data);
    if (r) return r;
  }
  return 0;
}

/* C++ runtime pieces libfmod.so imports */
extern int __cxa_guard_acquire(uint64_t *);
extern void __cxa_guard_release(uint64_t *);
extern void __cxa_pure_virtual(void);
extern void _ZdlPv(void *);

/* setjmp family (stubs.s) */
extern void b_setjmp(void), b_sigsetjmp(void), b_longjmp(void), b_siglongjmp(void);

/* ------------------------------------------------------------------ */
typedef struct { const char *name; void *addr; } import_t;
#define E(n) {#n, (void *)n}
#define W(n) {#n, (void *)b_##n}
#define S(n, f) {n, (void *)f}

static import_t g_imports[] = {
  /* data */
  S("stdin", &b_stdin_p), S("stdout", &b_stdout_p), S("stderr", &b_stderr_p),
  S("__memcpy_chk", b_memcpy_chk), S("__memmove_chk", b_memmove_chk), S("__memset_chk", b_memset_chk),
  S("__memchr_chk", b_memchr_chk), S("__strchr_chk", b_strchr_chk), S("__strrchr_chk", b_strrchr_chk),
  S("__strlen_chk", b_strlen_chk), S("__strncat_chk", b_strncat_chk), S("__strncpy_chk", b_strncpy_chk),
  S("__vsnprintf_chk", b_vsnprintf_chk), S("__read_chk", b_read_chk), S("__pread64_chk", b_pread64_chk),
  S("__readlink_chk", b_readlink_chk), S("__open_2", b_open_2), S("__FD_ISSET_chk", b_FD_ISSET_chk),
  S("__android_log_vprint", b_android_log_vprint), S("__android_log_buf_print", b_android_log_buf_print),
  S("__system_property_get", b_system_property_get), S("__register_atfork", ret0), S("__cmsg_nxthdr", retnull),
  S("_Exit", b_Exit), W(arc4random_buf), W(getentropy), W(getpagesize), W(getprogname), W(getcwd),
  W(unlink), W(rmdir), W(ftruncate), S("ftruncate64", b_ftruncate), W(fsync), S("fdatasync", b_fsync), W(dup),
  W(getrandom), W(posix_memalign), W(isatty), W(truncate), S("chdir", ret0), S("link", retm1), S("pathconf", retm1),
  S("fchmodat", ret0), S("statvfs", retm1), S("utimensat", ret0), S("openat", retm1), S("fdopendir", retnull),
  S("unlinkat", retm1), S("getwc", retm1), S("ungetwc", retm1), S("fputwc", retm1), S("AAsset_openFileDescriptor64", retm1),
  E(eglGetCurrentContext),
  W(sendfile), W(mkdtemp), W(realpath), S("lstat", b_stat), W(readlink), W(pread64), W(pwrite64),
  W(localtime_r), W(mktime), W(timegm), W(strptime), W(setvbuf), W(pthread_exit), W(raise), W(dladdr), W(write),
  E(memmem), E(strnlen), E(strncat), E(nextafterf), E(eglGetProcAddress),
  S("fchmod", ret0), S("fchown", ret0), S("flock", ret0), S("msync", ret0), S("futimens", ret0), S("utime", ret0),
  S("symlink", retm1), S("prctl", ret0), S("ptrace", retm1), S("process_vm_readv", retm1),
  S("pthread_setname_np", ret0), S("pthread_sigmask", ret0), S("getservbyname", retnull), S("getservbyport", retnull),
  S("if_indextoname", retnull), S("sendmsg", retm1), S("sendmmsg", retm1), S("recvmmsg", retm1), S("accept4", retm1),
  S("__sF", b_sF), S("__stack_chk_guard", &b_stack_chk_guard),
  /* stdio */
  W(fopen), W(fdopen), W(fclose), W(fread), W(fwrite), W(fseek), W(fseeko), W(ftell), W(ftello), W(feof), W(ferror),
  W(fflush), W(fgets), W(fputs), W(fputc), W(getc), W(ungetc), W(fileno), W(setbuf), W(fprintf), W(vfprintf), W(printf),
  E(sprintf), E(snprintf), E(vsnprintf), E(vasprintf), E(sscanf), E(vsscanf), E(swprintf),
  /* files */
  W(stat), W(fstat), W(access), W(open), W(fcntl), W(mkdir), W(remove), W(rename), W(chmod), W(umask), W(dup2), W(ioctl),
  W(read), W(close), E(lseek), W(opendir), W(readdir), W(closedir),
  /* memory */
  E(malloc), E(calloc), E(realloc), E(free), W(mmap), W(munmap), W(mprotect), W(madvise), W(mlock),
  E(memchr), E(memcmp), E(memcpy), E(memmove), E(memset), W(memrchr),
  /* strings */
  E(strcasecmp), E(strcat), E(strchr), E(strcmp), E(strcpy), E(strcspn), E(strdup), E(strlen), E(strncasecmp), E(strncmp),
  E(strncpy), E(strpbrk), E(strrchr), E(strspn), E(strstr), E(strtok), E(strtok_r), E(strerror), W(strerror_r), W(basename),
  E(strtod), E(strtof), E(strtol), E(strtold), E(strtoll), E(strtoul), E(strtoull), E(atof), E(atoi), E(atoll), E(abs),
  E(qsort), E(bsearch), E(rand), E(srand), E(getenv),
  /* ctype / wide */
  E(isalnum), E(isalpha), E(isascii), E(isgraph), E(islower), E(isprint), E(isspace), E(isupper), E(isxdigit),
  E(tolower), E(toupper), E(btowc), E(wctob), E(mbrlen), E(mbrtowc), E(mbsrtowcs), E(mbsnrtowcs), E(mbtowc), E(wcrtomb),
  E(wcsnrtombs), E(wcslen), E(wcstod), E(wcstof), E(wcstol), E(wcstold), E(wcstoll), E(wcstoul), E(wcstoull),
  E(wmemchr), E(wmemcmp), E(wmemcpy), E(wmemmove), E(wmemset),
  W(isdigit_l), W(islower_l), W(isupper_l), W(isxdigit_l), W(tolower_l), W(toupper_l),
  W(iswalpha_l), W(iswblank_l), W(iswcntrl_l), W(iswdigit_l), W(iswlower_l), W(iswprint_l), W(iswpunct_l),
  W(iswspace_l), W(iswupper_l), W(iswxdigit_l), W(towlower_l), W(towupper_l),
  W(strcoll_l), W(strxfrm_l), W(wcscoll_l), W(wcsxfrm_l), W(strtoll_l), W(strtoull_l), W(strtold_l),
  /* locale */
  E(setlocale), E(localeconv), W(newlocale), W(freelocale), W(uselocale), S("__ctype_get_mb_cur_max", b_ctype_get_mb_cur_max),
  /* math */
  E(acos), E(acosf), E(asinf), E(atan2), E(atan2f), E(atanf), E(cos), E(cosf), E(exp), E(expf), E(exp2f), E(fmax), E(fmin),
  E(fmod), E(fmodf), E(frexp), E(ldexp), E(ldexpf), E(log), E(log10), E(log10f), E(logf), E(lround), E(modf), E(pow),
  E(powf), E(sin), E(sinf), E(sqrt), E(sqrtf), E(tanf), W(sincos), W(sincosf),
  S("__isnanf", b_isnanf), S("__signbit", b_signbit),
  /* time */
  W(clock_gettime), W(nanosleep), W(usleep), W(sched_yield), E(time), E(difftime), W(clock), W(gettimeofday),
  W(localtime), W(gmtime), W(gmtime_r), W(strftime), W(strftime_l),
  /* threads */
  W(pthread_attr_init), W(pthread_attr_destroy), W(pthread_attr_setstacksize), W(pthread_attr_setdetachstate),
  W(pthread_create), W(pthread_join), W(pthread_detach), W(pthread_self), W(pthread_equal),
  W(pthread_mutexattr_init), W(pthread_mutexattr_destroy), W(pthread_mutexattr_settype),
  W(pthread_mutex_init), W(pthread_mutex_destroy), W(pthread_mutex_lock), W(pthread_mutex_trylock), W(pthread_mutex_unlock),
  W(pthread_cond_init), W(pthread_cond_destroy), W(pthread_cond_wait), W(pthread_cond_timedwait),
  W(pthread_cond_signal), W(pthread_cond_broadcast),
  W(pthread_rwlock_init), W(pthread_rwlock_destroy), W(pthread_rwlock_rdlock), W(pthread_rwlock_wrlock), W(pthread_rwlock_unlock),
  W(pthread_once), W(pthread_key_create), W(pthread_key_delete), W(pthread_getspecific), W(pthread_setspecific),
  W(sem_init), W(sem_destroy), W(sem_post), W(sem_wait), W(gettid),
  /* process / misc */
  W(abort), W(exit), S("__stack_chk_fail", b_stack_chk_fail), S("__cxa_atexit", b_cxa_atexit),
  S("__cxa_finalize", b_cxa_finalize), S("__cxa_thread_atexit_impl", b_cxa_thread_atexit_impl),
  W(AAssetManager_fromJava), W(AAssetManager_open), W(AAsset_read), W(AAsset_seek), W(AAsset_seek64),
  W(AAsset_getLength), W(AAsset_getLength64), W(AAsset_getRemainingLength), W(AAsset_getRemainingLength64),
  W(AAsset_getBuffer), W(AAsset_openFileDescriptor), W(AAsset_isAllocated), W(AAsset_close),
  S("__assert2", b_assert2), S("__FD_SET_chk", b_FD_SET_chk), S("__errno", __errno),
  S("__android_log_print", b_android_log_print), S("__android_log_write", b_android_log_write),
  S("android_set_abort_message", b_android_set_abort_message),
  W(sysconf), W(getauxval), W(syscall), W(getpwuid_r), W(gethostname),
  S("getpid", ret1), S("getuid", ret0), S("geteuid", ret0), S("getgid", ret0), S("getegid", ret0),
  S("setuid", ret0), S("setgid", ret0), S("initgroups", ret0), S("setpriority", ret0), S("alarm", ret0),
  S("signal", retnull), S("sigaction", ret0), S("sigaddset", ret0), S("sigdelset", ret0), S("sigemptyset", ret0),
  S("sigfillset", ret0), S("sigprocmask", ret0), S("kill", retm1), S("fork", retm1), S("execl", retm1),
  S("waitpid", retm1), S("pipe", retm1), S("socketpair", retm1), S("tcgetattr", retm1), S("tcsetattr", retm1),
  S("getpwuid", retnull), S("openlog", ret0), S("closelog", ret0), S("syslog", ret0),
  /* dynamic linking */
  W(dlopen), W(dlsym), W(dlclose), W(dlerror), W(dl_iterate_phdr),
  /* setjmp */
  S("setjmp", b_setjmp), S("sigsetjmp", b_sigsetjmp), S("longjmp", b_longjmp), S("siglongjmp", b_siglongjmp),
  /* C++ runtime (libfmod) */
  E(__cxa_guard_acquire), E(__cxa_guard_release), E(__cxa_pure_virtual), E(_ZdlPv),
};

void imports_init(void) {
  clock_init();
  mutexInit(&g_init_lock);
  rmutexInit(&g_once_lock);
}

/* Resolver for libraries loaded after GD (libc++_shared, Geode, mods), mimicking Android's lookup order. */
void *imports_resolve_dynamic(so_module *mod, const char *name) {
  void *p;
  int cxx = name[0] == '_' && (name[1] == 'Z' || !strncmp(name, "__cxa", 5) || !strncmp(name, "__gxx", 5) ||
                               !strncmp(name, "_Unwind", 7) || !strncmp(name, "__dynamic_cast", 14));
  if (cxx && (p = so_global_lookup(name, mod))) return p;
  if (!strcmp(name, "memcpy")) return b_memcpy_x;     /* writes into emulated RWX code pages */
  if (!strcmp(name, "memmove")) return b_memmove_x;
  if (!strcmp(name, "memset")) return b_memset_x;
  if ((p = imports_lookup(name))) return p;
  return so_global_lookup(name, mod);
}

void *imports_lookup(const char *name) {
  void *n = net_lookup(name);
  if (n) return n;
  if (!strcmp(name, "gdloader_game_state")) return (void *)gdloader_game_state;   /* for the Switch Optimizer mod */
  if (!strcmp(name, "gdloader_poll_quit")) return (void *)gdloader_poll_quit;
  if (!strcmp(name, "gdloader_level_input")) return (void *)gdloader_level_input;
  if (!strcmp(name, "gdloader_rumble")) return (void *)gdloader_rumble;
  for (size_t i = 0; i < sizeof(g_imports) / sizeof(g_imports[0]); i++)
    if (!strcmp(g_imports[i].name, name)) return g_imports[i].addr;
  if (name[0] == 'g' && name[1] == 'l') {
    void *p = (void *)eglGetProcAddress(name);
    if (!p) log_printf("eglGetProcAddress(%s) -> NULL", name);
    return p;
  }
  return NULL;
}
