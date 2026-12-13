/* Android (bionic/Linux ABI) sockets on top of libnx BSD sockets.
   Differences handled: sockaddr layout (Linux has no sin_len), SOL_SOCKET/SO_* numbers,
   MSG_* flags, O_NONBLOCK / SOCK_NONBLOCK, errno numbers, addrinfo, fd_set. IPv4 only. */
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include "common.h"

int g_net_ok;

/* ---- errno: newlib -> Linux ---- */
static int lerr(int e) {
  switch (e) {
  case EINPROGRESS: return 115;  case EALREADY: return 114;     case EISCONN: return 106;
  case ENOTCONN: return 107;     case ETIMEDOUT: return 110;    case ECONNREFUSED: return 111;
  case ECONNRESET: return 104;   case ECONNABORTED: return 103; case EHOSTUNREACH: return 113;
  case ENETUNREACH: return 101;  case ENETDOWN: return 100;     case EADDRINUSE: return 98;
  case EADDRNOTAVAIL: return 99; case ENOTSOCK: return 88;      case EAFNOSUPPORT: return 97;
  case EMSGSIZE: return 90;      case EPROTONOSUPPORT: return 93; case ENOBUFS: return 105;
  case EOPNOTSUPP: return 95;    case ENOPROTOOPT: return 92;   case EDESTADDRREQ: return 89;
  case EPROTOTYPE: return 91;    case EHOSTDOWN: return 112;
  default: return e;             /* EAGAIN 11, EPIPE 32, EINTR 4, EBADF 9... are equal */
  }
}
#define RET(x) do { long _r = (long)(x); if (_r < 0) errno = lerr(errno); return _r; } while (0)

/* ---- sockaddr ---- */
typedef struct { uint16_t family, port; uint32_t addr; uint8_t zero[8]; } l_sockaddr_in;

static int to_native(const void *la, socklen_t len, struct sockaddr_in *out) {
  const l_sockaddr_in *l = la;
  if (!l || len < 8) { errno = 22; return -1; }
  if (l->family != 2) { errno = 97; return -1; }
  memset(out, 0, sizeof(*out));
  out->sin_len = sizeof(*out);
  out->sin_family = AF_INET;
  out->sin_port = l->port;
  out->sin_addr.s_addr = l->addr;
  return 0;
}
static void from_native(const struct sockaddr_in *n, void *la, socklen_t *len) {
  if (!la || !len) return;
  l_sockaddr_in l = {2, n->sin_port, n->sin_addr.s_addr, {0}};
  socklen_t c = *len < sizeof(l) ? *len : sizeof(l);
  memcpy(la, &l, c);
  *len = sizeof(l);
}

static int lflags(int f) {
  int o = 0;
  if (f & 0x1) o |= MSG_OOB;
  if (f & 0x2) o |= MSG_PEEK;
  if (f & 0x40) o |= MSG_DONTWAIT;
  if (f & 0x100) o |= MSG_WAITALL;
  return o;                       /* MSG_NOSIGNAL (0x4000): no signals here */
}

/* ---- sockets ---- */
static int b_socket(int dom, int type, int proto) {
  if (dom != 2) { errno = 97; return -1; }   /* IPv6 / unix: not supported */
  if (!g_net_ok) { errno = 100; return -1; }
  int nb = type & 04000;
  int s = socket(AF_INET, type & 0xf, proto);
  if (s < 0) RET(s);
  if (nb) fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
  return s;
}
static int b_connect(int s, const void *a, socklen_t l) {
  struct sockaddr_in n;
  if (to_native(a, l, &n)) return -1;
  int r = connect(s, (struct sockaddr *)&n, sizeof(n));
  int e = r < 0 ? lerr(errno) : 0;
  static int lg;
  if (lg++ < 30) {
    char ip[32];
    inet_ntop(AF_INET, &n.sin_addr, ip, sizeof(ip));
    log_printf("net: connect(%d, %s:%u) = %d errno %d", s, ip, ntohs(n.sin_port), r, e);
  }
  if (r < 0) errno = e;
  return r;
}
static int b_bind(int s, const void *a, socklen_t l) {
  struct sockaddr_in n;
  if (to_native(a, l, &n)) return -1;
  RET(bind(s, (struct sockaddr *)&n, sizeof(n)));
}
static int b_listen(int s, int b) { RET(listen(s, b)); }
static int b_shutdown(int s, int h) { RET(shutdown(s, h)); }
static int b_accept(int s, void *a, socklen_t *l) {
  struct sockaddr_in n; socklen_t nl = sizeof(n);
  int r = accept(s, (struct sockaddr *)&n, &nl);
  if (r < 0) RET(r);
  from_native(&n, a, l);
  return r;
}
static int b_getsockname(int s, void *a, socklen_t *l) {
  struct sockaddr_in n; socklen_t nl = sizeof(n);
  int r = getsockname(s, (struct sockaddr *)&n, &nl);
  if (r < 0) RET(r);
  from_native(&n, a, l);
  return 0;
}
static int b_getpeername(int s, void *a, socklen_t *l) {
  struct sockaddr_in n; socklen_t nl = sizeof(n);
  int r = getpeername(s, (struct sockaddr *)&n, &nl);
  if (r < 0) RET(r);
  from_native(&n, a, l);
  return 0;
}
static ssize_t b_send(int s, const void *b, size_t n, int f) { RET(send(s, b, n, lflags(f))); }
static ssize_t b_recv(int s, void *b, size_t n, int f) { RET(recv(s, b, n, lflags(f))); }
static ssize_t b_sendto(int s, const void *b, size_t n, int f, const void *a, socklen_t l) {
  if (!a) RET(send(s, b, n, lflags(f)));
  struct sockaddr_in na;
  if (to_native(a, l, &na)) return -1;
  RET(sendto(s, b, n, lflags(f), (struct sockaddr *)&na, sizeof(na)));
}
static ssize_t b_recvfrom(int s, void *b, size_t n, int f, void *a, socklen_t *l) {
  struct sockaddr_in na; socklen_t nl = sizeof(na);
  ssize_t r = recvfrom(s, b, n, lflags(f), (struct sockaddr *)&na, &nl);
  if (r < 0) RET(r);
  if (a && l) from_native(&na, a, l);
  return r;
}

static int map_sol(int opt) {
  switch (opt) {
  case 2: return SO_REUSEADDR;  case 3: return SO_TYPE;     case 4: return SO_ERROR;
  case 6: return SO_BROADCAST;  case 7: return SO_SNDBUF;   case 8: return SO_RCVBUF;
  case 9: return SO_KEEPALIVE;  case 13: return SO_LINGER;  case 20: return SO_RCVTIMEO;
  case 21: return SO_SNDTIMEO;  default: return -1;
  }
}
static int b_setsockopt(int s, int lvl, int opt, const void *v, socklen_t l) {
  if (lvl == 1) {
    int o = map_sol(opt);
    if (o < 0) return 0;                          /* unknown: pretend it worked */
    int r = setsockopt(s, SOL_SOCKET, o, v, l);
    return r < 0 ? 0 : 0;                         /* best effort */
  }
  if (lvl == 6 && opt == 1) { setsockopt(s, IPPROTO_TCP, TCP_NODELAY, v, l); return 0; }
  return 0;                                       /* keepalive tuning, IP options... */
}
static int b_getsockopt(int s, int lvl, int opt, void *v, socklen_t *l) {
  if (lvl == 1) {
    int o = map_sol(opt);
    if (o < 0) { errno = 92; return -1; }
    int r = getsockopt(s, SOL_SOCKET, o, v, l);
    if (r < 0) RET(r);
    if (o == SO_ERROR && v) {
      *(int *)v = lerr(*(int *)v);
      static int lg;
      if (*(int *)v && lg++ < 20) log_printf("net: socket %d SO_ERROR %d", s, *(int *)v);
    }
    if (o == SO_TYPE && v) *(int *)v &= 0xf;
    return 0;
  }
  if (lvl == 6 && opt == 1) RET(getsockopt(s, IPPROTO_TCP, TCP_NODELAY, v, l));
  errno = 92;
  return -1;
}

#define URANDOM_FD 0x7ff0   /* fake fd from imports.c: always readable */

/* ---- fake fds: eventfd and epoll (Geode's async networking), emulated on top of poll() ---- */
#define FAKE_BASE 0x7e00
#define FAKE_MAX 64
enum { FK_FREE, FK_EVENT, FK_EPOLL, FK_PIPE_R, FK_PIPE_W };
#define PIPE_CAP 0x10000
typedef struct { uint8_t d[PIPE_CAP]; size_t head, len; int ends; volatile int wclosed, rclosed; } pipebuf;
typedef struct { int fd; uint32_t events; uint64_t data; uint32_t reported; int disabled; } ep_item;
typedef struct {
  int kind, nonblock, semaphore;
  volatile uint64_t counter;
  ep_item *items;
  pipebuf *pipe;
  int nitems, cap;
} fake_t;
static fake_t g_fake[FAKE_MAX];
static Mutex g_fake_lock;

int net_fake_fd(int fd) { return fd >= FAKE_BASE && fd < FAKE_BASE + FAKE_MAX && g_fake[fd - FAKE_BASE].kind != FK_FREE; }
static fake_t *fk(int fd) { return net_fake_fd(fd) ? &g_fake[fd - FAKE_BASE] : NULL; }
static int fake_alloc(int kind) {
  mutexLock(&g_fake_lock);
  for (int i = 0; i < FAKE_MAX; i++)
    if (g_fake[i].kind == FK_FREE) {
      memset(&g_fake[i], 0, sizeof(g_fake[i]));
      g_fake[i].kind = kind;
      mutexUnlock(&g_fake_lock);
      return FAKE_BASE + i;
    }
  mutexUnlock(&g_fake_lock);
  errno = 24; /* EMFILE */
  return -1;
}
static int b_eventfd(unsigned init, int flags) {
  int fd = fake_alloc(FK_EVENT);
  if (fd < 0) return -1;
  fake_t *f = fk(fd);
  f->counter = init;
  f->nonblock = !!(flags & 04000);
  f->semaphore = !!(flags & 1);
  return fd;
}
static int b_pipe2(int *fds, int flags) {
  pipebuf *pb = calloc(1, sizeof(pipebuf));
  if (!pb) { errno = 12; return -1; }
  int r = fake_alloc(FK_PIPE_R), w = r < 0 ? -1 : fake_alloc(FK_PIPE_W);
  if (w < 0) { if (r >= 0) net_fake_close(r); free(pb); return -1; }
  pb->ends = 2;
  fk(r)->pipe = fk(w)->pipe = pb;
  fk(r)->nonblock = fk(w)->nonblock = !!(flags & 04000);
  fds[0] = r; fds[1] = w;
  return 0;
}
static int b_pipe(int *fds) { return b_pipe2(fds, 0); }
static ssize_t pipe_read(fake_t *f, uint8_t *buf, size_t n) {
  pipebuf *p = f->pipe;
  for (;;) {
    mutexLock(&g_fake_lock);
    if (p->len) {
      size_t k = n < p->len ? n : p->len;
      for (size_t i = 0; i < k; i++) buf[i] = p->d[(p->head + i) % PIPE_CAP];
      p->head = (p->head + k) % PIPE_CAP; p->len -= k;
      mutexUnlock(&g_fake_lock);
      return (ssize_t)k;
    }
    int eof = p->wclosed;
    mutexUnlock(&g_fake_lock);
    if (eof) return 0;
    if (f->nonblock) { errno = 11; return -1; }
    svcSleepThread(1000000);
  }
}
static ssize_t pipe_write(fake_t *f, const uint8_t *buf, size_t n) {
  pipebuf *p = f->pipe;
  size_t done = 0;
  while (done < n) {
    if (p->rclosed) { errno = 32; return done ? (ssize_t)done : -1; }   /* EPIPE */
    mutexLock(&g_fake_lock);
    size_t room = PIPE_CAP - p->len, k = n - done < room ? n - done : room;
    for (size_t i = 0; i < k; i++) p->d[(p->head + p->len + i) % PIPE_CAP] = buf[done + i];
    p->len += k; done += k;
    mutexUnlock(&g_fake_lock);
    if (done < n) { if (f->nonblock) { if (done) break; errno = 11; return -1; } svcSleepThread(1000000); }
  }
  return (ssize_t)done;
}
ssize_t net_fake_read(int fd, void *buf, size_t n) {
  fake_t *f = fk(fd);
  if (f && f->kind == FK_PIPE_R) return pipe_read(f, buf, n);
  if (!f || f->kind != FK_EVENT || n < 8) { errno = 22; return -1; }
  for (;;) {
    mutexLock(&g_fake_lock);
    uint64_t v = f->counter;
    if (v) {
      uint64_t out = f->semaphore ? 1 : v;
      f->counter = v - out;
      mutexUnlock(&g_fake_lock);
      memcpy(buf, &out, 8);
      return 8;
    }
    mutexUnlock(&g_fake_lock);
    if (f->nonblock) { errno = 11; return -1; }
    svcSleepThread(1000000);
  }
}
ssize_t net_fake_write(int fd, const void *buf, size_t n) {
  fake_t *f = fk(fd);
  if (f && f->kind == FK_PIPE_W) return pipe_write(f, buf, n);
  if (!f || f->kind != FK_EVENT || n < 8) { errno = 22; return -1; }
  uint64_t v; memcpy(&v, buf, 8);
  mutexLock(&g_fake_lock);
  f->counter += v;
  mutexUnlock(&g_fake_lock);
  return 8;
}
int net_fake_close(int fd) {
  fake_t *f = fk(fd);
  if (!f) { errno = 9; return -1; }
  mutexLock(&g_fake_lock);
  free(f->items);
  if (f->pipe) {
    if (f->kind == FK_PIPE_W) f->pipe->wclosed = 1; else f->pipe->rclosed = 1;
    if (--f->pipe->ends == 0) free(f->pipe);
  }
  memset(f, 0, sizeof(*f));
  mutexUnlock(&g_fake_lock);
  return 0;
}

/* poll over real sockets and fake fds; fake ones are checked between short real polls */
static int fake_revents(int fd, short events) {
  if (fd == URANDOM_FD) return events & POLLIN;
  fake_t *f = fk(fd);
  if (!f) return POLLNVAL;
  if (f->kind == FK_EVENT) return (f->counter ? (events & POLLIN) : 0) | (events & POLLOUT);
  if (f->kind == FK_PIPE_R) return (f->pipe->len || f->pipe->wclosed) ? (events & POLLIN) | (f->pipe->wclosed ? POLLHUP : 0) : 0;
  if (f->kind == FK_PIPE_W) return f->pipe->rclosed ? POLLERR : (f->pipe->len < PIPE_CAP ? (events & POLLOUT) : 0);
  return 0;
}
static int b_poll(struct pollfd *f, unsigned long n, int ms) {
  unsigned long fake = 0;
  for (unsigned long i = 0; i < n; i++) if (f[i].fd == URANDOM_FD || net_fake_fd(f[i].fd)) fake++;
  if (!fake) {
    int r = poll(f, (nfds_t)n, ms);
    if (r < 0) { static int lg; if (lg++ < 10) log_printf("net: poll failed errno %d", errno); }
    RET(r);
  }
  struct pollfd real[64];
  int map[64], nr = 0;
  for (unsigned long i = 0; i < n && nr < 64; i++)
    if (f[i].fd >= 0 && f[i].fd != URANDOM_FD && !net_fake_fd(f[i].fd)) { real[nr] = f[i]; real[nr].revents = 0; map[nr++] = (int)i; }
  uint64_t deadline = ms < 0 ? UINT64_MAX : armTicksToNs(armGetSystemTick()) + (uint64_t)ms * 1000000ULL;
  for (;;) {
    int cnt = 0;
    for (unsigned long i = 0; i < n; i++) {
      f[i].revents = 0;
      if (f[i].fd == URANDOM_FD || net_fake_fd(f[i].fd)) { f[i].revents = fake_revents(f[i].fd, f[i].events); if (f[i].revents) cnt++; }
    }
    if (nr) {
      int r = poll(real, nr, cnt ? 0 : 2);
      if (r < 0) RET(r);
      for (int k = 0; k < nr; k++) if ((f[map[k]].revents = real[k].revents)) cnt++;
    } else if (!cnt) {
      svcSleepThread(2000000);
    }
    if (cnt || armTicksToNs(armGetSystemTick()) >= deadline) return cnt;
  }
}

/* epoll: level-triggered via poll; EPOLLET reports only new readiness, EPOLLONESHOT disables after one report */
typedef struct { uint32_t events; uint32_t pad; uint64_t data; } l_epoll_event;
static int b_epoll_create1(int flags) { (void)flags; return fake_alloc(FK_EPOLL); }
static int b_epoll_create(int size) { (void)size; return fake_alloc(FK_EPOLL); }
static int b_epoll_ctl(int epfd, int op, int fd, l_epoll_event *ev) {
  fake_t *e = fk(epfd);
  if (!e || e->kind != FK_EPOLL) { errno = 9; return -1; }
  mutexLock(&g_fake_lock);
  int idx = -1;
  for (int i = 0; i < e->nitems; i++) if (e->items[i].fd == fd) { idx = i; break; }
  int r = 0;
  if (op == 1) {                       /* ADD */
    if (idx >= 0) { errno = 17; r = -1; }
    else {
      if (e->nitems == e->cap) {
        int nc = e->cap ? e->cap * 2 : 16;
        ep_item *ni = realloc(e->items, nc * sizeof(ep_item));
        if (!ni) { mutexUnlock(&g_fake_lock); errno = 12; return -1; }
        e->items = ni; e->cap = nc;
      }
      e->items[e->nitems++] = (ep_item){fd, ev->events, ev->data, 0, 0};
    }
  } else if (op == 2) {                /* DEL */
    if (idx < 0) { errno = 2; r = -1; } else e->items[idx] = e->items[--e->nitems];
  } else if (op == 3) {                /* MOD */
    if (idx < 0) { errno = 2; r = -1; } else e->items[idx] = (ep_item){fd, ev->events, ev->data, 0, 0};
  } else { errno = 22; r = -1; }
  mutexUnlock(&g_fake_lock);
  return r;
}
static int b_epoll_wait(int epfd, l_epoll_event *out, int max, int ms) {
  fake_t *e = fk(epfd);
  if (!e || e->kind != FK_EPOLL || max <= 0) { errno = 22; return -1; }
  uint64_t deadline = ms < 0 ? UINT64_MAX : armTicksToNs(armGetSystemTick()) + (uint64_t)ms * 1000000ULL;
  for (;;) {
    struct pollfd pf[64];
    int idx[64], n = 0;
    mutexLock(&g_fake_lock);
    for (int i = 0; i < e->nitems && n < 64; i++) {
      if (e->items[i].disabled) continue;
      pf[n].fd = e->items[i].fd;
      pf[n].events = (short)(e->items[i].events & 0xffff);
      pf[n].revents = 0;
      idx[n++] = i;
    }
    mutexUnlock(&g_fake_lock);
    int r = n ? b_poll(pf, n, 0) : 0;
    if (r < 0) return -1;
    int cnt = 0;
    mutexLock(&g_fake_lock);
    for (int k = 0; k < n && cnt < max; k++) {
      if (idx[k] >= e->nitems || e->items[idx[k]].fd != pf[k].fd) continue;
      ep_item *it = &e->items[idx[k]];
      uint32_t rev = (uint16_t)pf[k].revents & ~POLLNVAL;
      uint32_t rep = rev;
      if (it->events & (1u << 31)) {   /* EPOLLET */
        rep = rev & ~it->reported;
        it->reported = rev;
      }
      if (!rep) continue;
      out[cnt].events = rep;
      out[cnt].data = it->data;
      cnt++;
      if (it->events & (1u << 30)) it->disabled = 1;   /* EPOLLONESHOT */
    }
    mutexUnlock(&g_fake_lock);
    if (cnt) return cnt;
    if (armTicksToNs(armGetSystemTick()) >= deadline) return 0;
    svcSleepThread(2000000);
  }
}
static int b_epoll_pwait(int epfd, l_epoll_event *out, int max, int ms, const void *sig) { (void)sig; return b_epoll_wait(epfd, out, max, ms); }
static int b_poll_chk(struct pollfd *f, unsigned long n, int ms, size_t sz) { (void)sz; return b_poll(f, n, ms); }

/* bionic fd_set: 1024 bits in unsigned longs */
typedef struct { unsigned long b[16]; } l_fdset;
#define LISSET(s, i) ((s) && ((s)->b[(i) / 64] >> ((i) % 64) & 1))
static int b_select(int nfds, l_fdset *rd, l_fdset *wr, l_fdset *ex, struct timeval *tv) {
  struct pollfd pf[64];
  int map[64], n = 0;
  if (nfds > 1024) nfds = 1024;
  for (int i = 0; i < nfds && n < 64; i++) {
    short ev = (LISSET(rd, i) ? POLLIN : 0) | (LISSET(wr, i) ? POLLOUT : 0) | (LISSET(ex, i) ? POLLPRI : 0);
    if (ev) { pf[n].fd = i; pf[n].events = ev; pf[n].revents = 0; map[n++] = i; }
  }
  int ms = tv ? (int)(tv->tv_sec * 1000 + tv->tv_usec / 1000) : -1;
  int r = n ? poll(pf, n, ms) : (ms > 0 ? (svcSleepThread((u64)ms * 1000000ULL), 0) : 0);
  if (r < 0) RET(r);
  if (rd) memset(rd, 0, sizeof(*rd));
  if (wr) memset(wr, 0, sizeof(*wr));
  if (ex) memset(ex, 0, sizeof(*ex));
  int cnt = 0;
  for (int k = 0; k < n; k++) {
    int i = map[k], re = pf[k].revents;
    if (rd && (re & (POLLIN | POLLHUP | POLLERR)) && (pf[k].events & POLLIN)) { rd->b[i / 64] |= 1UL << (i % 64); cnt++; }
    if (wr && (re & (POLLOUT | POLLERR | POLLHUP)) && (pf[k].events & POLLOUT)) { wr->b[i / 64] |= 1UL << (i % 64); cnt++; }
    if (ex && (re & POLLPRI)) { ex->b[i / 64] |= 1UL << (i % 64); cnt++; }
  }
  return cnt;
}

/* ---- name resolution ---- */
typedef struct baddrinfo {
  int flags, family, socktype, protocol;
  uint32_t addrlen;
  char *canonname;
  void *addr;
  struct baddrinfo *next;
} baddrinfo;

static int b_getaddrinfo(const char *node, const char *serv, const baddrinfo *h, baddrinfo **res) {
  *res = NULL;
  if (h && h->family != 0 && h->family != 2) return 5;   /* EAI_FAMILY: IPv6 only */
  if (!g_net_ok) return 2;                               /* EAI_AGAIN */
  struct addrinfo nh, *nr = NULL;
  memset(&nh, 0, sizeof(nh));
  nh.ai_family = AF_INET;
  if (h) { nh.ai_socktype = h->socktype; nh.ai_protocol = h->protocol; nh.ai_flags = h->flags & (AI_PASSIVE | AI_NUMERICHOST); }
  int r = getaddrinfo(node, serv, &nh, &nr);
  if (r != 0 || !nr) {
    log_printf("getaddrinfo(%s, %s) failed (%d)", node ? node : "-", serv ? serv : "-", r);
    return r == EAI_AGAIN ? 2 : 8;                       /* EAI_AGAIN / EAI_NONAME */
  }
  baddrinfo **tail = res;
  for (struct addrinfo *p = nr; p; p = p->ai_next) {
    if (p->ai_family != AF_INET || !p->ai_addr) continue;
    baddrinfo *b = calloc(1, sizeof(baddrinfo) + sizeof(l_sockaddr_in));
    if (!b) break;
    l_sockaddr_in *la = (l_sockaddr_in *)(b + 1);
    const struct sockaddr_in *na = (const struct sockaddr_in *)p->ai_addr;
    la->family = 2; la->port = na->sin_port; la->addr = na->sin_addr.s_addr;
    b->family = 2;
    b->socktype = p->ai_socktype ? p->ai_socktype : (h && h->socktype ? h->socktype : 1);
    b->protocol = p->ai_protocol;
    b->addrlen = sizeof(l_sockaddr_in);
    b->addr = la;
    *tail = b; tail = &b->next;
  }
  if (*res) {
    char ip[32];
    inet_ntop(AF_INET, &((l_sockaddr_in *)(*res)->addr)->addr, ip, sizeof(ip));
    static int logged;
    if (logged++ < 20) log_printf("getaddrinfo(%s) -> %s", node ? node : "-", ip);
  }
  freeaddrinfo(nr);
  return *res ? 0 : 8;
}
static void b_freeaddrinfo(baddrinfo *a) {
  while (a) { baddrinfo *n = a->next; free(a->canonname); free(a); a = n; }
}
static const char *b_gai_strerror(int e) { (void)e; return "name resolution failed"; }
static int b_getnameinfo(void) { return 4; }
static void *b_gethostbyname(const char *n) { (void)n; return NULL; }
static int b_inet_pton(int af, const char *src, void *dst) {
  if (af == 2) return inet_pton(AF_INET, src, dst);
  if (af == 10) return 0;
  errno = 97; return -1;
}
static const char *b_inet_ntop(int af, const void *src, char *dst, socklen_t n) {
  if (af == 2) return inet_ntop(AF_INET, src, dst, n);
  errno = 97; return NULL;
}
static int b_if_nametoindex(const char *n) { (void)n; return 0; }

/* ---- fcntl / ioctl (shared with files) ---- */
int net_fcntl(int fd, int cmd, long arg) {
  fake_t *f = fk(fd);
  if (f) {
    if (cmd == 3) return 2 | (f->nonblock ? 04000 : 0);
    if (cmd == 4) f->nonblock = !!(arg & 04000);
    return 0;
  }
  if (cmd == 3) {                       /* F_GETFL */
    int r = fcntl(fd, F_GETFL, 0);
    if (r < 0) return 2;                /* O_RDWR */
    return (r & O_ACCMODE) | ((r & O_NONBLOCK) ? 04000 : 0);
  }
  if (cmd == 4) {                       /* F_SETFL */
    int r = fcntl(fd, F_GETFL, 0);
    if (r >= 0) fcntl(fd, F_SETFL, (arg & 04000) ? (r | O_NONBLOCK) : (r & ~O_NONBLOCK));
    return 0;
  }
  return 0;                             /* F_GETFD/F_SETFD (cloexec) etc. */
}
int net_ioctl(int fd, unsigned long req, void *arg) {
  if (req == 0x5421 && arg) { net_fcntl(fd, 4, *(int *)arg ? 04000 : 0); return 0; }  /* FIONBIO */
  errno = 22;
  return -1;
}

#define N(n) {#n, (void *)b_##n}
static const struct { const char *name; void *fn; } net_table[] = {
  N(socket), N(connect), N(bind), N(listen), N(shutdown), N(accept), N(getsockname), N(getpeername),
  N(send), N(recv), N(sendto), N(recvfrom), N(setsockopt), N(getsockopt), N(poll), N(select),
  N(getaddrinfo), N(freeaddrinfo), N(gai_strerror), N(getnameinfo), N(gethostbyname),
  N(inet_pton), N(inet_ntop), N(if_nametoindex),
  N(eventfd), N(pipe2), N(pipe), N(epoll_create1), N(epoll_create), N(epoll_ctl), N(epoll_wait), N(epoll_pwait),
  {"__poll_chk", (void *)b_poll_chk},
};
void *net_lookup(const char *name) {
  for (size_t i = 0; i < sizeof(net_table) / sizeof(net_table[0]); i++)
    if (!strcmp(net_table[i].name, name)) return net_table[i].fn;
  return NULL;
}

void net_init(void) {
  SocketInitConfig cfg = *socketGetDefaultInitConfig();
  cfg.num_bsd_sessions = 8;             /* GD runs 4 HTTP threads at once */
  Result rc = socketInitialize(&cfg);
  if (R_FAILED(rc)) { log_printf("net: socketInitialize failed 0x%x", rc); return; }
  g_net_ok = 1;
  NifmInternetConnectionType t; u32 strength; NifmInternetConnectionStatus st;
  if (R_SUCCEEDED(nifmInitialize(NifmServiceType_User))) {
    rc = nifmGetInternetConnectionStatus(&t, &strength, &st);
    log_printf("net: sockets ready, internet %s", R_SUCCEEDED(rc) && st == NifmInternetConnectionStatus_Connected ? "connected" : "NOT connected");
    nifmExit();
  }
}
