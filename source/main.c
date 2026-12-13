/* GDLoader-NX: runs the Android build of Geometry Dash (libcocos2dcpp.so) on Switch. */
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <stdarg.h>
#include <locale.h>
#include <dirent.h>
#include <sys/stat.h>
#include <EGL/egl.h>
#include "common.h"
#include "so_util.h"

char g_base_dir[256] = "/switch/gdash";
char g_save_dir[300];
char g_profile_dir[300];
volatile int g_terminate_req;
FILE *g_log;
static Mutex g_log_lock;
static uint64_t g_start_ns;
static Thread g_game_thread;
static PadState g_pad, g_pad2;

/* ---- what the game is doing, reported by the Switch Optimizer mod (gdloader_game_state) ---- */
static volatile int g_ms_level, g_ms_overlay, g_ms_two, g_ms_plat;
void gdloader_game_state(int in_level, int overlay, int two_player, int platformer) {
  if (in_level != g_ms_level || two_player != g_ms_two || platformer != g_ms_plat)
    log_printf("game state: level=%d overlay=%d 2p=%d platformer=%d", in_level, overlay, two_player, platformer);
  g_ms_level = in_level; g_ms_overlay = overlay; g_ms_two = two_player; g_ms_plat = platformer;
}

/* ---- 2-player levels: one sideways Joy-Con per player ---- */
static int g_two_active, g_two_tried, g_solo;
static volatile int g_in_applet;

volatile int g_ime_req;
static volatile int g_quit_level_req;
int gdloader_poll_quit(void) { int r = g_quit_level_req; g_quit_level_req = 0; return r; }

/* both players have exactly one connected Joy-Con (left or right half) */
static int two_player_ready(void) {
  const u32 single = HidNpadStyleTag_NpadJoyLeft | HidNpadStyleTag_NpadJoyRight;
  u32 a = hidGetNpadStyleSet(HidNpadIdType_No1), b = hidGetNpadStyleSet(HidNpadIdType_No2);
  return (a & single) && !(a & ~single) && (b & single) && !(b & ~single);
}

static void two_player_restore(void);

static void two_player_setup(void) {
  if (appletGetOperationMode() != AppletOperationMode_Console && !padIsConnected(&g_pad)) {
    log_printf("2-player level in handheld mode with no controller on: touch screen only");
    return;
  }
  log_printf("2-player level: asking for one Joy-Con per player");
  if (g_solo) { g_solo = 0; padInitializeDefault(&g_pad); }
  hidSetSupportedNpadStyleSet(HidNpadStyleTag_NpadJoyLeft | HidNpadStyleTag_NpadJoyRight);
  hidSetNpadJoyHoldType(HidNpadJoyHoldType_Horizontal);
  hidSetNpadJoyAssignmentModeSingleByDefault(HidNpadIdType_No1);
  hidSetNpadJoyAssignmentModeSingleByDefault(HidNpadIdType_No2);
  HidLaControllerSupportArg arg;
  hidLaCreateControllerSupportArg(&arg);
  arg.hdr.player_count_min = 2;
  arg.hdr.player_count_max = 2;
  arg.hdr.enable_permit_joy_dual = 0;   /* half a pair each: no full pair, no Pro Controller */
  arg.hdr.enable_single_mode = 0;
  arg.hdr.enable_take_over_connection = 1;
  arg.hdr.enable_left_justify = 1;
  /* closing the menu without two Joy-Cons is not accepted: ask again, and on a second refusal leave the level */
  for (int attempt = 1; attempt <= 2; attempt++) {
    HidLaControllerSupportResultInfo res = {0};
    g_in_applet = 1;
    Result rc = hidLaShowControllerSupport(&res, &arg);
    g_in_applet = 0;
    log_printf("controller applet #%d -> 0x%x, players %u, ready %d", attempt, rc, (unsigned)res.player_count,
               two_player_ready());
    if (two_player_ready()) {
      padInitialize(&g_pad2, HidNpadIdType_No2);
      g_two_active = 1;
      return;
    }
  }
  log_printf("2-player level: no two Joy-Cons, leaving the level");
  g_two_active = 1;
  two_player_restore();
  g_quit_level_req = 1;
}

static void two_player_restore(void) {
  hidSetNpadJoyHoldType(HidNpadJoyHoldType_Vertical);
  hidSetSupportedNpadStyleSet(HidNpadStyleSet_NpadStandard);
  u32 a = hidGetNpadStyleSet(HidNpadIdType_No1), b = hidGetNpadStyleSet(HidNpadIdType_No2);
  Result rc;
  if (((a & HidNpadStyleTag_NpadJoyLeft) && (b & HidNpadStyleTag_NpadJoyRight)) ||
      ((a & HidNpadStyleTag_NpadJoyRight) && (b & HidNpadStyleTag_NpadJoyLeft)))
    rc = hidMergeSingleJoyAsDualJoy(HidNpadIdType_No1, HidNpadIdType_No2);   /* back to one pair = player 1 */
  else {
    rc = hidSetNpadJoyAssignmentModeDual(HidNpadIdType_No1);
    hidSetNpadJoyAssignmentModeDual(HidNpadIdType_No2);
  }
  log_printf("2-player level left: controllers restored (0x%x)", rc);
  g_two_active = 0;
}

/* ---- one Joy-Con mode: a pair with only one half detached and on -> that half, sideways, is player 1 ---- */
static void solo_update(void) {
  const u32 single = HidNpadStyleTag_NpadJoyLeft | HidNpadStyleTag_NpadJoyRight;
  u32 s1 = hidGetNpadStyleSet(HidNpadIdType_No1);
  if (!g_solo) {
    if (!(s1 & HidNpadStyleTag_NpadJoyDual)) return;
    HidNpadJoyDualState st = {0};
    if (!hidGetNpadStatesJoyDual(HidNpadIdType_No1, &st, 1)) return;
    int l = !!(st.attributes & HidNpadAttribute_IsLeftConnected), r = !!(st.attributes & HidNpadAttribute_IsRightConnected);
    if (l == r) return;
    hidSetNpadJoyHoldType(HidNpadJoyHoldType_Horizontal);
    hidSetNpadJoyAssignmentModeSingleByDefault(HidNpadIdType_No1);
    padInitialize(&g_pad, HidNpadIdType_No1);
    g_solo = 1;
    log_printf("one Joy-Con mode: %s Joy-Con, sideways, is player 1", l ? "left" : "right");
    return;
  }
  u32 s2 = hidGetNpadStyleSet(HidNpadIdType_No2);
  u32 other = (s1 & HidNpadStyleTag_NpadJoyLeft) ? HidNpadStyleTag_NpadJoyRight : HidNpadStyleTag_NpadJoyLeft;
  int partner = 0;
  if (s2 & other) partner = 1;
  else if (s2 & HidNpadStyleTag_NpadJoyDual) {
    HidNpadJoyDualState st = {0};
    if (hidGetNpadStatesJoyDual(HidNpadIdType_No2, &st, 1))
      partner = !!(st.attributes & ((other & HidNpadStyleTag_NpadJoyRight) ? HidNpadAttribute_IsRightConnected
                                                                         : HidNpadAttribute_IsLeftConnected));
  }
  if ((s1 & single) && !partner) return;   /* still alone */
  hidSetNpadJoyHoldType(HidNpadJoyHoldType_Vertical);
  Result rc = 0;
  if (partner) {   /* the other half came back on: one pair again */
    hidSetNpadJoyAssignmentModeSingleByDefault(HidNpadIdType_No2);
    rc = hidMergeSingleJoyAsDualJoy(HidNpadIdType_No1, HidNpadIdType_No2);
  } else hidSetNpadJoyAssignmentModeDual(HidNpadIdType_No1);
  padInitializeDefault(&g_pad);
  g_solo = 0;
  log_printf("one Joy-Con mode off (%s, 0x%x)", partner ? "pair reconnected" : "Joy-Con gone", rc);
}

/* a single Joy-Con's stick can be either one; full controllers use the left stick only */
static HidAnalogStickState pad_stick(PadState *p) {
  HidAnalogStickState a = padGetStickPos(p, 0);
  if (!(padGetStyleSet(p) & (HidNpadStyleTag_NpadJoyLeft | HidNpadStyleTag_NpadJoyRight))) return a;
  HidAnalogStickState b = padGetStickPos(p, 1);
  HidAnalogStickState s = (abs(b.x) + abs(b.y) > abs(a.x) + abs(a.y)) ? b : a, r = s;
  if (padGetStyleSet(p) & HidNpadStyleTag_NpadJoyLeft) { r.x = -s.y; r.y = s.x; }   /* held sideways: rotate */
  else { r.x = s.y; r.y = -s.x; }
  return r;
}
/* sideways Joy-Con (HID does not remap the buttons):
   L -> A spot = Down arrow, B spot = Left arrow;  R -> A spot = X button, B spot = A button */
static u64 single_jump_mask(PadState *p) {
  return (padGetStyleSet(p) & HidNpadStyleTag_NpadJoyLeft) ? HidNpadButton_Down : HidNpadButton_X;
}
static u64 single_back_mask(PadState *p) {
  return (padGetStyleSet(p) & HidNpadStyleTag_NpadJoyLeft) ? HidNpadButton_Left : HidNpadButton_A;
}
static void read_single(PadState *p, int out[4]) {   /* jump, down, left, right */
  u64 h = padGetButtons(p);
  HidAnalogStickState st = pad_stick(p);
  out[0] = !!(h & single_jump_mask(p));
  out[1] = st.y < -16000;
  out[2] = st.x < -16000;
  out[3] = st.x > 16000;
}

/* ---- stick cursor (docked or Joy-Cons detached) ---- */
#define CURSOR_FINGER 31
static float g_cx = 640, g_cy = 360;
static int g_cur_hidden = 1, g_cur_down, g_cur_block;
static EGLDisplay s_display;
static EGLSurface s_surface;
static EGLContext s_context;

uint64_t now_ns(void) { return armTicksToNs(armGetSystemTick()); }
uint64_t now_ms(void) { return now_ns() / 1000000ULL; }

void log_vprintf(const char *fmt, va_list ap) {
  if (!g_log) return;
  mutexLock(&g_log_lock);
  fprintf(g_log, "[%8.3f] ", (now_ns() - g_start_ns) / 1e9);
  vfprintf(g_log, fmt, ap);
  fputc('\n', g_log);
  mutexUnlock(&g_log_lock);   /* flushed every second by the watchdog and on errors */
}
static void log_flush(void) {
  if (!g_log) return;
  mutexLock(&g_log_lock);
  fflush(g_log);
  mutexUnlock(&g_log_lock);
}
void log_printf(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  log_vprintf(fmt, ap);
  va_end(ap);
}

static void egl_deinit(void) {
  if (!s_display) return;
  eglMakeCurrent(s_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  if (s_context) eglDestroyContext(s_display, s_context);
  if (s_surface) eglDestroySurface(s_display, s_surface);
  eglTerminate(s_display);
  s_display = NULL; s_surface = NULL; s_context = NULL;
}

void fatal_error(const char *fmt, ...) {
  geode_guard_crash();
  char msg[1024];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  log_printf("FATAL: %s", msg);
  log_flush();
  egl_deinit();
  consoleInit(NULL);
  printf("GDLoader-NX " LOADER_VERSION "\n\nError:\n%s\n\nLog: sdmc:%s/log.txt\n\nPulsa + para salir.\n", msg, g_base_dir);
  consoleUpdate(NULL);
  while (appletMainLoop()) {
    padUpdate(&g_pad);
    if (padGetButtonsDown(&g_pad) & HidNpadButton_Plus) break;
    consoleUpdate(NULL);
    svcSleepThread(16000000);
  }
  consoleExit(NULL);
  if (g_game_thread.handle && threadGetCurHandle() == g_game_thread.handle) threadExit();
  exit(1);
}

/* ------------------------------------------------------------------ */
/* crash handler: write registers and a backtrace with module offsets to the log */
__attribute__((aligned(16))) u8 __nx_exception_stack[0x8000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

static int readable(uint64_t addr) {
  MemoryInfo mi;
  u32 pi;
  if (R_FAILED(svcQueryMemory(&mi, &pi, addr))) return 0;
  return mi.type != MemType_Unmapped && (mi.perm & Perm_R);
}

_Static_assert(offsetof(ThreadExceptionDump, cpu_gprs) == 16, "dump x0");
_Static_assert(offsetof(ThreadExceptionDump, fp) == 248, "dump fp");
_Static_assert(offsetof(ThreadExceptionDump, sp) == 264, "dump sp");
_Static_assert(offsetof(ThreadExceptionDump, pc) == 272, "dump pc");
_Static_assert(offsetof(ThreadExceptionDump, fpu_gprs) == 288, "dump q0");
_Static_assert(offsetof(ThreadExceptionDump, pstate) == 800, "dump pstate");

void __libnx_exception_handler(ThreadExceptionDump *ctx) {
  /* emulated RWX memory: flip the page and continue where the thread was */
  uintptr_t slot = xmem_fault(ctx);
  if (slot) xmem_resume(ctx, slot);
  geode_guard_crash();
  char a[200];
  if (g_log) {
    fprintf(g_log, "\n*** CRASH (error_desc 0x%x) ***\n", ctx->error_desc);
    fprintf(g_log, "PC  %s\n", so_describe_addr(ctx->pc.x, a, sizeof(a)));
    fprintf(g_log, "LR  %s\n", so_describe_addr(ctx->lr.x, a, sizeof(a)));
    fprintf(g_log, "FAR 0x%016lx  SP 0x%016lx  FP 0x%016lx\n", (unsigned long)ctx->far.x, (unsigned long)ctx->sp.x, (unsigned long)ctx->fp.x);
    for (int i = 0; i < 29; i++)
      fprintf(g_log, "x%-2d 0x%016lx%s", i, (unsigned long)ctx->cpu_gprs[i].x, (i % 4 == 3) ? "\n" : "  ");
    fprintf(g_log, "\nBacktrace:\n");
    uint64_t fp = ctx->fp.x;
    for (int i = 0; i < 24 && fp && !(fp & 7) && readable(fp); i++) {
      uint64_t *frame = (uint64_t *)fp;
      fprintf(g_log, "  #%d %s\n", i, so_describe_addr(frame[1], a, sizeof(a)));
      if (frame[0] <= fp) break;
      fp = frame[0];
    }
    fflush(g_log);
  }
  svcExitProcess();
}

/* ------------------------------------------------------------------ */
/* watchdog: if no frame completes for a while, pause each thread and log where it is */
static volatile uint64_t g_frame;

/* In-level buttons for the Switch Optimizer mod, which presses them with GJBaseGameLayer::handleButton.
   GD's Android build has no keyboard platformer controls (every key just jumps), so inside a level the
   controller goes through the mod. bits: 1 P1 jump, 2 P1 left, 4 P1 right, 16 P2 jump, 32 P2 left, 64 P2 right */
static volatile int g_lvl_input;
static volatile uint64_t g_lvl_poll_frame = (uint64_t)-1000;
int gdloader_level_input(void) { g_lvl_poll_frame = g_frame; return g_lvl_input; }

/* HD rumble for the Switch Optimizer mod (its vibration settings decide when and how strong).
   player 1 -> handheld + controller 1; player 2 -> controller 2 in a 2-player level, else player 1's. */
typedef struct { u32 style; int n; HidVibrationDeviceHandle h[2]; } RumbleDev;
static RumbleDev g_rdev[3];                    /* handheld, No1, No2 */
static const HidNpadIdType g_rid[3] = { HidNpadIdType_Handheld, HidNpadIdType_No1, HidNpadIdType_No2 };
static u64 g_rstop[3];                         /* stop time (ms) per device, 0 = idle */
static float g_ramp[3];
static Mutex g_rmutex;

/* (re)initialize the vibration handles of a device when its controller style changes; returns 1 if usable.
   Done ahead of time from the main loop: the first value sent right after hidInitializeVibrationDevices is lost. */
static int rumble_ensure(int d) {
  u32 set = hidGetNpadStyleSet(g_rid[d]), style = 0;
  static const u32 order[] = { HidNpadStyleTag_NpadHandheld, HidNpadStyleTag_NpadFullKey, HidNpadStyleTag_NpadJoyDual,
                               HidNpadStyleTag_NpadJoyLeft, HidNpadStyleTag_NpadJoyRight };
  for (int i = 0; i < 5 && !style; i++) if (set & order[i]) style = order[i];
  RumbleDev *r = &g_rdev[d];
  if (!style) { r->style = 0; return 0; }
  if (r->style == style) return 1;
  r->n = (style & (HidNpadStyleTag_NpadJoyLeft | HidNpadStyleTag_NpadJoyRight)) ? 1 : 2;
  if (R_FAILED(hidInitializeVibrationDevices(r->h, r->n, g_rid[d], (HidNpadStyleTag)style))) { r->style = 0; return 0; }
  r->style = style;
  HidVibrationValue z[2];
  for (int i = 0; i < 2; i++) { z[i].amp_low = 0; z[i].freq_low = 160.0f; z[i].amp_high = 0; z[i].freq_high = 320.0f; }
  hidSendVibrationValues(r->h, z, r->n);   /* wake the motors up with a silent value */
  return 1;
}

static void rumble_send(int d, float amp) {
  if (!rumble_ensure(d)) return;
  RumbleDev *r = &g_rdev[d];
  HidVibrationValue v[2];
  for (int i = 0; i < 2; i++) { v[i].amp_low = amp; v[i].freq_low = 160.0f; v[i].amp_high = amp; v[i].freq_high = 320.0f; }
  hidSendVibrationValues(r->h, v, r->n);
}

void gdloader_rumble(int player, float amp, int ms) {
  if (amp <= 0.0f || ms <= 0) return;
  if (amp > 1.0f) amp = 1.0f;
  if (ms > 2000) ms = 2000;
  int devs[2], n = 0;
  if (player == 2 && g_two_active) devs[n++] = 2;
  else { devs[n++] = 0; devs[n++] = 1; }
  u64 end = now_ms() + ms;
  mutexLock(&g_rmutex);
  for (int i = 0; i < n; i++) {
    int d = devs[i];
    if (g_rstop[d] && amp < g_ramp[d]) amp = g_ramp[d];   /* a stronger buzz still running wins */
    rumble_send(d, amp);
    g_ramp[d] = amp;
    if (end > g_rstop[d]) g_rstop[d] = end;
  }
  mutexUnlock(&g_rmutex);
}

static void rumble_tick(int stop_all) {
  u64 t = now_ms();
  mutexLock(&g_rmutex);
  static int prep;
  if (!stop_all && ++prep >= 30) { prep = 0; for (int d = 0; d < 3; d++) if (!g_rstop[d]) rumble_ensure(d); }
  for (int d = 0; d < 3; d++)
    if (g_rstop[d] && (stop_all || t >= g_rstop[d])) { rumble_send(d, 0.0f); g_rstop[d] = 0; g_ramp[d] = 0; }
  mutexUnlock(&g_rmutex);
}
static volatile int g_quit;
static Thread g_watchdog;

static void dump_thread(Handle h, const char *what) {
  char a[200];
  Result rc = svcSetThreadActivity(h, ThreadActivity_Paused);
  if (R_FAILED(rc)) { log_printf("  [%s] pause failed 0x%x", what, rc); return; }
  svcSleepThread(1000000);
  ThreadContext ctx;
  rc = svcGetThreadContext3(&ctx, h);
  if (R_SUCCEEDED(rc)) {
    log_printf("  thread [%s]", what);
    log_printf("    PC %s", so_describe_addr(ctx.pc.x, a, sizeof(a)));
    log_printf("    LR %s", so_describe_addr(ctx.lr, a, sizeof(a)));
    uint64_t fp = ctx.fp;
    for (int i = 0; i < 16 && fp && !(fp & 7) && readable(fp); i++) {
      uint64_t *frame = (uint64_t *)fp;
      log_printf("    #%d %s", i, so_describe_addr(frame[1], a, sizeof(a)));
      if (frame[0] <= fp) break;
      fp = frame[0];
    }
  } else {
    log_printf("  [%s] get context failed 0x%x", what, rc);
  }
  svcSetThreadActivity(h, ThreadActivity_Runnable);
}

/* CPU at 1785 MHz (the console's official boost/loading clock) instead of the default 1020 MHz:
   GD decodes textures and builds levels on one thread, so this shortens every loading stall. */
#define CPU_BOOST_HZ 1785000000u
static u32 g_cpu_old_hz;
static int cpu_get(u32 *hz) {
  if (hosversionAtLeast(8, 0, 0)) {
    ClkrstSession s;
    if (R_FAILED(clkrstOpenSession(&s, PcvModuleId_CpuBus, 3))) return -1;
    Result rc = clkrstGetClockRate(&s, hz);
    clkrstCloseSession(&s);
    return R_FAILED(rc) ? -1 : 0;
  }
  return R_FAILED(pcvGetClockRate(PcvModule_CpuBus, hz)) ? -1 : 0;
}
static int cpu_set(u32 hz) {
  if (hosversionAtLeast(8, 0, 0)) {
    ClkrstSession s;
    if (R_FAILED(clkrstOpenSession(&s, PcvModuleId_CpuBus, 3))) return -1;
    Result rc = clkrstSetClockRate(&s, hz);
    clkrstCloseSession(&s);
    return R_FAILED(rc) ? -1 : 0;
  }
  return R_FAILED(pcvSetClockRate(PcvModule_CpuBus, hz)) ? -1 : 0;
}
static int g_cpu_ok;
static void cpu_boost_init(void) {
  Result rc = hosversionAtLeast(8, 0, 0) ? clkrstInitialize() : pcvInitialize();
  if (R_FAILED(rc)) { log_printf("cpu: clock service unavailable 0x%x", rc); return; }
  if (cpu_get(&g_cpu_old_hz)) g_cpu_old_hz = 1020000000u;
  g_cpu_ok = cpu_set(CPU_BOOST_HZ) == 0;
  u32 now = 0; cpu_get(&now);
  log_printf("cpu: %u MHz -> %u MHz (%s)", g_cpu_old_hz / 1000000, now / 1000000, g_cpu_ok ? "boost on" : "boost failed");
}
static void cpu_boost_keep(void) {   /* the system may reset clocks (dock change, sleep) */
  u32 now = 0;
  if (g_cpu_ok && cpu_get(&now) == 0 && now < CPU_BOOST_HZ) cpu_set(CPU_BOOST_HZ);
}
static void cpu_boost_exit(void) {
  if (!g_cpu_ok) return;
  cpu_set(g_cpu_old_hz < 612000000u ? 1020000000u : g_cpu_old_hz);
  if (hosversionAtLeast(8, 0, 0)) clkrstExit(); else pcvExit();
}

static void watchdog_main(void *arg) {
  (void)arg;
  uint64_t last = g_frame;
  int stuck = 0, dumps = 0, quick = 0;
  for (unsigned t = 1; !g_quit; t++) {       /* 0.5 s steps */
    svcSleepThread(500000000ULL);
    if (t % 2 == 0) log_flush();
    if (t % 20 == 0) cpu_boost_keep();
    if (g_frame != last) {
      if (stuck >= 3) log_printf("stall ended after ~%.1f s", stuck * 0.5);
      last = g_frame; stuck = 0; dumps = 0;
      continue;
    }
    stuck++;
    if ((stuck == 3 || stuck == 6) && quick < 40) {   /* 1.5 s / 3 s: where is the game thread? */
      quick++;
      log_printf("STALL %.1f s (frame %llu):", stuck * 0.5, (unsigned long long)g_frame);
      dump_thread(g_game_thread.handle, "game/render");
      log_flush();
    }
    if ((stuck == 10 || stuck % 40 == 0) && dumps < 4) {
      dumps++;
      log_printf("WATCHDOG: no frame for %d s (frame %llu). Thread states:", stuck, (unsigned long long)g_frame);
      dump_thread(g_game_thread.handle, "game/render");
      threads_foreach(dump_thread);
      log_flush();
    }
  }
}

static int egl_init(void) {
  s_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (!s_display) { log_printf("eglGetDisplay failed"); return -1; }
  if (!eglInitialize(s_display, NULL, NULL)) { log_printf("eglInitialize failed 0x%x", eglGetError()); return -1; }
  eglBindAPI(EGL_OPENGL_ES_API);
  EGLConfig config;
  EGLint num = 0;
  static const EGLint attrs[] = {
    EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
    EGL_ALPHA_SIZE, 8, EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8, EGL_NONE};
  if (!eglChooseConfig(s_display, attrs, &config, 1, &num) || num == 0) { log_printf("eglChooseConfig failed"); return -1; }
  s_surface = eglCreateWindowSurface(s_display, config, (EGLNativeWindowType)nwindowGetDefault(), NULL);
  if (!s_surface) { log_printf("eglCreateWindowSurface failed 0x%x", eglGetError()); return -1; }
  static const EGLint ctx[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
  s_context = eglCreateContext(s_display, config, EGL_NO_CONTEXT, ctx);
  if (!s_context) { log_printf("eglCreateContext failed 0x%x", eglGetError()); return -1; }
  eglMakeCurrent(s_display, s_surface, s_surface, s_context);
  eglSwapInterval(s_display, 1);
  log_printf("EGL ready: %s", eglQueryString(s_display, EGL_VERSION));
  return 0;
}

/* ------------------------------------------------------------------ */
static so_module g_fmod, g_gd;
static int (*real_fmod_init)(void *, int, unsigned, void *);
static int (*real_fmod_setoutput)(void *, int);

/* FMOD: route its mixer to audout through our output plugin (audio.c); silent output if that fails. */
static void *g_fmod_regout, *g_fmod_setplugin;
static int fmod_init_wrap(void *sys, int maxch, unsigned flags, void *extra) {
  int r = -1;
  if (audio_setup_fmod(sys, g_fmod_regout, g_fmod_setplugin) == 0) {
    r = real_fmod_init(sys, maxch, flags, extra);
    log_printf("FMOD System::init(%d, 0x%x) with Switch audio = %d", maxch, flags, r);
    if (r == 0) return 0;
  }
  int r0 = real_fmod_setoutput ? real_fmod_setoutput(sys, 2 /* FMOD_OUTPUTTYPE_NOSOUND */) : -1;
  r = real_fmod_init(sys, maxch, flags, extra);
  log_printf("FMOD System::init(%d, 0x%x): setOutput(NOSOUND)=%d init=%d", maxch, flags, r0, r);
  return r;
}

/* OpenSSL: curl 7.52 never loads a CA bundle on its own, so load ours into every SSL_CTX,
   and log OpenSSL errors so TLS failures are visible. */
static void *(*real_ssl_ctx_new)(const void *);
static int (*real_err_put_error)(int, int, int, const char *, int);
static int (*x509_store_load)(void *, const char *, const char *);
static void *(*ssl_ctx_get_cert_store)(void *);
/* Track whether a level or the editor is on screen, so B only means "back" in menus. */
static volatile int g_in_play, g_in_editor;
static uint8_t (*real_play_init)(void *, void *, uint8_t);
static void (*real_play_quit)(void *);
static void *(*real_play_dtor)(void *);
static uint8_t (*real_editor_init)(void *, void *, uint8_t);
static void (*real_editor_dtor0)(void *);
static uint8_t play_init_hook(void *self, void *lvl, uint8_t b) {
  uint8_t r = real_play_init(self, lvl, b);
  if (r) g_in_play = 1;
  return r;
}
static void play_quit_hook(void *self) { g_in_play = 0; real_play_quit(self); }
static void *play_dtor_hook(void *self) { g_in_play = 0; return real_play_dtor(self); }
static uint8_t editor_init_hook(void *self, void *lvl, uint8_t b) {
  uint8_t r = real_editor_init(self, lvl, b);
  if (r) g_in_editor = 1;
  return r;
}
static void editor_dtor0_hook(void *self) { g_in_editor = 0; real_editor_dtor0(self); }

static void *ssl_ctx_new_hook(const void *meth) {
  void *ctx = real_ssl_ctx_new(meth);
  if (ctx && x509_store_load && ssl_ctx_get_cert_store) {
    char ca[320];
    snprintf(ca, sizeof(ca), "%s/cacert.pem", g_base_dir);
    int r = x509_store_load(ssl_ctx_get_cert_store(ctx), ca, NULL);
    static int lg;
    if (lg++ < 3) log_printf("SSL_CTX_new: loaded %s -> %d", ca, r);
  }
  return ctx;
}
static int err_put_error_hook(int lib, int func, int reason, const char *file, int line) {
  static int lg;
  if (lg++ < 60) log_printf("OpenSSL error: lib %d func %d reason %d (%s:%d)", lib, func, reason, file ? file : "?", line);
  return real_err_put_error(lib, func, reason, file, line);
}

/* OpenSSL probes CPU features by executing instructions and catching SIGILL.
   There are no signals here (and CNTVCT_EL0 traps), so report fixed features instead:
   Cortex-A57 has NEON; crypto extensions are left off to stay conservative. */
static uint32_t *g_openssl_armcap;
static void openssl_cpuid_stub(void) {
  if (g_openssl_armcap) *g_openssl_armcap = 1; /* ARMV7_NEON */
  log_printf("OPENSSL_cpuid_setup replaced (armcap=NEON)");
}
static uint64_t armv7_tick_stub(void) { return armGetSystemTick(); }

/* Geode (geode-sdk.org) as its Android launcher loads it: libc++_shared, then Geode, whose JNI_OnLoad
   installs its hooks before nativeInit. Only for the GD version Geode targets, and skippable with L. */
#define GEODE_GD_VERSION_CODE 43   /* 2.2091 */
/* Crash guard: a marker file exists while a Geode session has not yet proven stable (30 s of frames or a
   clean exit). If the previous one crashed or hung, start Geode in its safe mode (mods off) so the user can
   disable the broken mod from Geode's menu; the boot after that is normal again. */
volatile int g_geode_safe;
static int g_geode_on;
static void guard_path(char *p, size_t n) { snprintf(p, n, "%s/geode-internal/crash-guard", g_base_dir); }
void geode_guard_crash(void) {
  if (!g_geode_on) return;
  char p[320]; guard_path(p, sizeof(p));
  FILE *f = fopen(p, "w");
  if (f) { fputs("crash\n", f); fclose(f); }
}
static void geode_guard_clear(void) {
  if (!g_geode_on) return;
  char p[320]; guard_path(p, sizeof(p));
  remove(p);
  log_printf("geode: session stable, crash guard cleared");
}
static void load_geode(void *vm) {
  char path[320], ver[32] = "";
  snprintf(path, sizeof(path), "%s/Geode.android64.so", g_base_dir);
  FILE *f = fopen(path, "rb");
  if (!f) { log_printf("geode: %s not found, running vanilla GD", path); return; }
  fclose(f);
  padUpdate(&g_pad);
  if (padGetButtons(&g_pad) & HidNpadButton_L) { log_printf("geode: L held, skipping Geode"); return; }
  snprintf(path, sizeof(path), "%s/geode-internal/game_version.txt", g_base_dir);
  f = fopen(path, "r");
  if (f) { if (!fgets(ver, sizeof(ver), f)) ver[0] = 0; fclose(f); }
  if (atoi(ver) != GEODE_GD_VERSION_CODE) {
    log_printf("geode: GD version code '%s' (from %s) is not %d (2.2091): Geode NOT loaded", ver, path, GEODE_GD_VERSION_CODE);
    return;
  }
  /* Geode's safe mode (all mods off) only on request: hold - right after choosing the profile.
     (R is held to launch homebrew over a game, so it must not mean anything here.) */
  for (uint64_t t0 = now_ms(); now_ms() - t0 < 400; svcSleepThread(20000000)) {
    padUpdate(&g_pad);
    if (padGetButtons(&g_pad) & HidNpadButton_Minus) { g_geode_safe = 1; break; }
  }
  if (g_geode_safe) log_printf("geode: - held -> SAFE MODE (mods off)");
  { char gp[320]; guard_path(gp, sizeof(gp)); remove(gp); }   /* leftover from the old automatic safe mode */
  g_gd.hide_cxx_eh = 1;
  xmem_register_module(&g_gd);     /* Geode patches GD's code */
  xmem_register_module(&g_fmod);
  snprintf(path, sizeof(path), "%s/libc++_shared.so", g_base_dir);
  if (!so_open(path, imports_resolve_dynamic)) { log_printf("geode: libc++_shared.so failed to load"); return; }
  snprintf(path, sizeof(path), "%s/Geode.android64.so", g_base_dir);
  uint64_t t0 = now_ms();
  so_module *geode = so_open(path, imports_resolve_dynamic);
  if (!geode) { log_printf("geode: Geode.android64.so failed to load"); return; }
  xmem_commit();
  int (*onload)(void *, void *) = so_symbol(geode, "JNI_OnLoad");
  if (onload) {
    log_printf("geode: calling JNI_OnLoad");
    log_flush();
    log_printf("geode: JNI_OnLoad -> 0x%x (%llu ms total)", onload(vm, NULL), (unsigned long long)(now_ms() - t0));
  }
  xmem_commit();
}

static void *resolve_basic(so_module *mod, const char *name) { (void)mod; return imports_lookup(name); }
static void *resolve_gd(so_module *mod, const char *name) {
  (void)mod;
  if (!strcmp(name, "_ZN4FMOD6System4initEijPv")) return fmod_init_wrap;
  void *p = so_symbol(&g_fmod, name);
  return p ? p : imports_lookup(name);
}

static int file_exists(const char *p) { struct stat st; return stat(p, &st) == 0; }

static char g_apk[320];
static int find_apk(void) {
  DIR *d = opendir(g_base_dir);
  if (!d) return -1;
  struct dirent *e;
  while ((e = readdir(d))) {
    size_t l = strlen(e->d_name);
    if (l > 4 && !strcasecmp(e->d_name + l - 4, ".apk")) {
      snprintf(g_apk, sizeof(g_apk), "%s/%s", g_base_dir, e->d_name);
      closedir(d);
      return 0;
    }
  }
  closedir(d);
  return -1;
}

typedef int (*jni_onload_t)(void *vm, void *reserved);
typedef void (*nat_void_t)(void *env, void *thiz);
typedef void (*nat_str_t)(void *env, void *thiz, jobject s);
typedef jobject (*nat_getstr_t)(void *env, void *thiz);

/* Switch keyboard for GD / Geode text boxes: starts with the box's text, then replaces it with what was typed */
static void show_keyboard(void *env, nat_getstr_t get, nat_str_t ins, nat_void_t del) {
  char cur[512] = "", out[512] = "";
  if (get) snprintf(cur, sizeof(cur), "%s", jni_str(get(env, NULL)));
  SwkbdConfig kb;
  if (R_FAILED(swkbdCreate(&kb, 0))) { log_printf("swkbdCreate failed"); return; }
  swkbdConfigMakePresetDefault(&kb);
  swkbdConfigSetInitialText(&kb, cur);
  swkbdConfigSetInitialCursorPos(&kb, 1);   /* cursor at the end */
  g_in_applet = 1;
  Result rc = swkbdShow(&kb, out, sizeof(out));
  g_in_applet = 0;
  swkbdClose(&kb);
  log_printf("keyboard -> 0x%x (%u -> %u bytes)", rc, (unsigned)strlen(cur), (unsigned)strlen(out));
  if (R_FAILED(rc) || !strcmp(cur, out)) return;   /* cancelled or unchanged */
  if (del)
    for (const unsigned char *c = (const unsigned char *)cur; *c; c++)
      if ((*c & 0xC0) != 0x80) del(env, NULL);   /* one delete per character (UTF-8) */
  if (ins && out[0]) {
    jobject s = jni_new_string(out);
    ins(env, NULL, s);
    jni_free(s);
  }
}
typedef void (*nat_ii_t)(void *env, void *thiz, int32_t a, int32_t b);
typedef void (*nat_touch_t)(void *env, void *thiz, int32_t id, float x, float y);
typedef void (*nat_touches_t)(void *env, void *thiz, jobject ids, jobject xs, jobject ys);
typedef uint8_t (*nat_key_t)(void *env, void *thiz, int32_t key);
typedef void (*nat_kbd_t)(void *env, void *thiz, int32_t key, uint8_t down, uint8_t repeat,
                          uint8_t shift, uint8_t ctrl, uint8_t alt, double time);

volatile int g_restart_req;
static char g_argv0[512];

/* Android-style lifecycle: leaving the game (HOME button) is onPause, so GD saves; coming back is onResume */
static void *g_env_for_hook;
static void (*g_on_pause)(void *, void *), (*g_on_resume)(void *, void *);
static int g_paused, g_frames_drawn;
static AppletHookCookie g_focus_cookie;
static void do_pause(const char *why) {
  if (g_paused || !g_on_pause || !g_frames_drawn) return;
  uint64_t t0 = now_ms();
  log_printf("nativeOnPause (%s): saving", why);
  log_flush();
  g_on_pause(g_env_for_hook, NULL);
  g_paused = 1;
  log_printf("nativeOnPause took %llu ms", (unsigned long long)(now_ms() - t0));
  log_flush();
}
static void focus_hook(AppletHookType hook, void *param) {
  (void)param;
  if (hook != AppletHookType_OnFocusState) return;
  if (g_in_applet) return;   /* our own controller applet: not a reason to pause and save */
  if (appletGetFocusState() != AppletFocusState_InFocus) do_pause("lost focus");
  else if (g_paused && g_on_resume) { g_on_resume(g_env_for_hook, NULL); g_paused = 0; log_printf("nativeOnResume"); }
}

static void *native(const char *name) {
  char full[160];
  snprintf(full, sizeof(full), "Java_org_cocos2dx_lib_%s", name);
  void *p = so_symbol(&g_gd, full);
  if (!p) log_printf("native %s not found", full);
  return p;
}

static void game_main(void *arg) {
  (void)arg;
  char path[320];
  bionic_tls_setup();

  if (egl_init()) fatal_error("No se pudo iniciar EGL/OpenGL ES.");
  void *vm = jni_init();
  void *env = jni_env();

  snprintf(path, sizeof(path), "%s/libfmod.so", g_base_dir);
  if (so_load(&g_fmod, path, "libfmod.so") || so_relocate(&g_fmod, resolve_basic) || so_map(&g_fmod))
    fatal_error("No se pudo cargar libfmod.so (mira el log).");
  real_fmod_init = so_symbol(&g_fmod, "_ZN4FMOD6System4initEijPv");
  real_fmod_setoutput = so_symbol(&g_fmod, "_ZN4FMOD6System9setOutputE15FMOD_OUTPUTTYPE");
  g_fmod_regout = so_symbol(&g_fmod, "_ZN4FMOD6System14registerOutputEPK23FMOD_OUTPUT_DESCRIPTIONPj");
  g_fmod_setplugin = so_symbol(&g_fmod, "_ZN4FMOD6System17setOutputByPluginEj");

  snprintf(path, sizeof(path), "%s/libcocos2dcpp.so", g_base_dir);
  if (so_load(&g_gd, path, "libcocos2dcpp.so")) fatal_error("No se pudo cargar libcocos2dcpp.so (mira el log).");
  g_openssl_armcap = so_symbol(&g_gd, "OPENSSL_armcap_P");
  so_hook(&g_gd, "OPENSSL_cpuid_setup", openssl_cpuid_stub);
  so_hook(&g_gd, "_armv7_tick", armv7_tick_stub);
  real_ssl_ctx_new = so_hook_tramp(&g_gd, "SSL_CTX_new", ssl_ctx_new_hook);
  real_err_put_error = so_hook_tramp(&g_gd, "ERR_put_error", err_put_error_hook);
  x509_store_load = so_symbol(&g_gd, "X509_STORE_load_locations");
  real_play_init = so_hook_tramp(&g_gd, "_ZN9PlayLayer4initEP11GJGameLevelb", play_init_hook);
  real_play_quit = so_hook_tramp(&g_gd, "_ZN9PlayLayer6onQuitEv", play_quit_hook);
  real_play_dtor = so_hook_tramp(&g_gd, "_ZN9PlayLayerD2Ev", play_dtor_hook);
  real_editor_init = so_hook_tramp(&g_gd, "_ZN16LevelEditorLayer4initEP11GJGameLevelb", editor_init_hook);
  real_editor_dtor0 = so_hook_tramp(&g_gd, "_ZN16LevelEditorLayerD0Ev", editor_dtor0_hook);
  ssl_ctx_get_cert_store = so_symbol(&g_gd, "SSL_CTX_get_cert_store");
  if (so_relocate(&g_gd, resolve_gd) || so_map(&g_gd))
    fatal_error("No se pudo cargar libcocos2dcpp.so (mira el log).");

  so_run_init(&g_fmod);
  so_run_init(&g_gd);

  jni_onload_t onload = so_symbol(&g_fmod, "JNI_OnLoad");
  if (onload) log_printf("libfmod JNI_OnLoad -> 0x%x", onload(vm, NULL));
  onload = so_symbol(&g_gd, "JNI_OnLoad");
  if (onload) log_printf("libcocos2dcpp JNI_OnLoad -> 0x%x", onload(vm, NULL));

  nat_str_t set_apk = native("Cocos2dxHelper_nativeSetApkPath");
  nat_ii_t init = native("Cocos2dxRenderer_nativeInit");
  nat_ii_t surface_changed = native("Cocos2dxRenderer_nativeOnSurfaceChanged");
  nat_void_t render = native("Cocos2dxRenderer_nativeRender");
  nat_touch_t touch_begin = native("Cocos2dxRenderer_nativeTouchesBegin");
  nat_touch_t touch_end = native("Cocos2dxRenderer_nativeTouchesEnd");
  nat_touches_t touch_move = native("Cocos2dxRenderer_nativeTouchesMove");
  nat_key_t key_down = native("Cocos2dxRenderer_nativeKeyDown");
  nat_kbd_t kbd = native("Cocos2dxRenderer_nativeKeyboardEvent");
  /* GD's Android build understands a keyboard, not gamepad buttons: the controller is translated to keys. */
  nat_getstr_t get_text = native("Cocos2dxRenderer_nativeGetContentText");
  nat_str_t insert_text = native("Cocos2dxRenderer_nativeInsertText");
  nat_void_t delete_back = native("Cocos2dxRenderer_nativeDeleteBackward");
  void *(*director)(void) = so_symbol(&g_gd, "_ZN7cocos2d10CCDirector14sharedDirectorEv");
  void *(*mouse_disp)(void *) = so_symbol(&g_gd, "_ZN7cocos2d10CCDirector18getMouseDispatcherEv");
  void (*scroll_msg)(void *, float, float) = so_symbol(&g_gd, "_ZN7cocos2d17CCMouseDispatcher17dispatchScrollMSGEff");
  if (!director || !mouse_disp || !scroll_msg) log_printf("right-stick scrolling unavailable");
  int kstate[9] = {0};
  uint64_t t_last = now_ms();
  uint64_t combo_t = 0;
  if (!set_apk || !init || !render) fatal_error("Faltan funciones nativas de cocos2d-x en el .so.");

  log_printf("nativeSetApkPath(%s)", g_apk);
  set_apk(env, NULL, jni_new_string(g_apk));
  load_geode(vm);
  log_printf("nativeInit(1280, 720)");
  uint64_t t_init = now_ms();
  init(env, NULL, 1280, 720);
  log_printf("nativeInit returned after %llu ms", (unsigned long long)(now_ms() - t_init));
  if (surface_changed) surface_changed(env, NULL, 1280, 720);
  log_printf("entering main loop");

  int32_t prev_ids[16];
  float prev_x[16], prev_y[16];
  int prev_n = 0;
  uint64_t frame = 0;

  g_env_for_hook = env;
  g_on_pause = native("Cocos2dxRenderer_nativeOnPause");
  g_on_resume = native("Cocos2dxRenderer_nativeOnResume");
  appletHook(&g_focus_cookie, focus_hook, NULL);   /* runs inside appletMainLoop, on this (GL) thread */

  while (appletMainLoop()) {
    if (g_terminate_req) { log_printf("quitting (GD's Quit button; GD already saved)"); g_paused = 1; break; }
    if (g_ime_req) { g_ime_req = 0; show_keyboard(env, get_text, insert_text, delete_back); }
    int want_two = g_in_play && g_ms_level && g_ms_two;
    if (want_two && !g_two_active && !g_two_tried) { g_two_tried = 1; two_player_setup(); }
    if (!want_two) { g_two_tried = 0; g_quit_level_req = 0; if (g_two_active) two_player_restore(); }
    if (!g_two_active && (frame % 15) == 0) solo_update();
    rumble_tick(0);
    padUpdate(&g_pad);
    if (g_two_active) padUpdate(&g_pad2);
    int single_mode = g_two_active || g_solo;
    u64 down = padGetButtonsDown(&g_pad), held = padGetButtons(&g_pad);
    u64 down2 = g_two_active ? padGetButtonsDown(&g_pad2) : 0;
    if ((held & HidNpadButton_Plus) && (held & HidNpadButton_Minus)) {      /* hold + and - to quit */
      if (!combo_t) combo_t = now_ms();
      else if (now_ms() - combo_t > 800) { log_printf("+ and - held, exiting"); break; }
    } else combo_t = 0;
    if (g_restart_req) { log_printf("restarting for Geode"); break; }
    u64 pause_mask = HidNpadButton_Plus | (single_mode ? HidNpadButton_Minus : 0);
    if (((down | down2) & pause_mask) && key_down) key_down(env, NULL, 4 /* KEYCODE_BACK: pause / back */);
    /* 2-player, over the pause / end menu: each Joy-Con's B spot goes back */
    if (single_mode && g_ms_overlay && key_down &&
        ((down & single_back_mask(&g_pad)) || (g_two_active && (down2 & single_back_mask(&g_pad2)))))
      key_down(env, NULL, 4);
    /* B = back, but only in menus: inside a level or the editor it would open the pause menu */
    if ((down & (single_mode ? single_back_mask(&g_pad) : HidNpadButton_B)) && key_down && !g_in_play && !g_in_editor && real_play_init && real_editor_init)
      key_down(env, NULL, 4);
    /* Cursor when docked or with the Joy-Cons off the console, unless the controller is off (then touch only).
       Inside a level it only shows over the pause / end menus: there the stick and A play the game. */
    uint64_t t_now = now_ms();
    float dt = (t_now - t_last) / 1000.0f;
    if (dt > 0.1f) dt = 0.1f;
    t_last = t_now;
    int docked = appletGetOperationMode() == AppletOperationMode_Console;
    int cursor_mode = padIsConnected(&g_pad) && (docked || !padIsHandheld(&g_pad));
    int cur_ctx = cursor_mode && (!g_in_play || g_ms_overlay);
    HidAnalogStickState st = pad_stick(&g_pad);
    u64 click_mask = single_mode ? single_jump_mask(&g_pad) : HidNpadButton_A;
    if (cur_ctx) {
      float ax = st.x / 32767.0f, ay = st.y / 32767.0f;
      if (ax > -0.12f && ax < 0.12f) ax = 0;
      if (ay > -0.12f && ay < 0.12f) ay = 0;
      if (ax || ay) g_cur_hidden = 0;
      g_cx += ax * (350.0f + 1050.0f * (ax < 0 ? -ax : ax)) * dt;
      g_cy -= ay * (350.0f + 1050.0f * (ay < 0 ? -ay : ay)) * dt;
      if (g_cx < 0) g_cx = 0;
      if (g_cx > 1279) g_cx = 1279;
      if (g_cy < 0) g_cy = 0;
      if (g_cy > 719) g_cy = 719;
      if ((down & click_mask) && g_cur_hidden) { g_cur_hidden = 0; g_cur_block = 1; }   /* first press only shows it */
      if (!(held & click_mask)) g_cur_block = 0;
      int click = !g_cur_hidden && !g_cur_block && (held & click_mask);
      if (click && !g_cur_down) { if (touch_begin) touch_begin(env, NULL, CURSOR_FINGER, g_cx, g_cy); g_cur_down = 1; }
      else if (click && (ax || ay) && touch_move) {
        int32_t id = CURSOR_FINGER;
        jobject a = jni_new_int_array(1, &id), b = jni_new_float_array(1, &g_cx), c = jni_new_float_array(1, &g_cy);
        touch_move(env, NULL, a, b, c);
        jni_free(a); jni_free(b); jni_free(c);
      } else if (!click && g_cur_down) { if (touch_end) touch_end(env, NULL, CURSOR_FINGER, g_cx, g_cy); g_cur_down = 0; }
    } else if (g_cur_down) { if (touch_end) touch_end(env, NULL, CURSOR_FINGER, g_cx, g_cy); g_cur_down = 0; }

    if (!single_mode && (!g_in_play || g_ms_overlay) && scroll_msg && mouse_disp && director) {
      HidAnalogStickState rs = padGetStickPos(&g_pad, 1);
      float ry = rs.y / 32767.0f;
      if (ry > 0.2f || ry < -0.2f) {   /* vertical only */
        void *md = mouse_disp(director());
        if (md) scroll_msg(md, -ry * 480.0f * dt, 0.0f);
      }
    }

    {
      int lvl = 0;
      if (g_in_play && !cur_ctx) {
        int p1[4], p2[4];
        if (g_two_active) {
          read_single(&g_pad, p1);
          read_single(&g_pad2, p2);
          lvl = p1[0] | p1[2] << 1 | p1[3] << 2 | p2[0] << 4 | p2[2] << 5 | p2[3] << 6;
        } else if (g_solo) {
          read_single(&g_pad, p1);
          lvl = p1[0] | p1[2] << 1 | p1[3] << 2;
        } else {
          lvl = !!(held & (HidNpadButton_A | HidNpadButton_ZR | HidNpadButton_R | HidNpadButton_Up))
              | (!!(held & HidNpadButton_Left) || st.x < -16000) << 1
              | (!!(held & HidNpadButton_Right) || st.x > 16000) << 2;
        }
      }
      g_lvl_input = lvl;
    }
    /* the mod is reading the buttons (it polls every frame while a level runs): no keyboard keys in the level */
    int mod_drives = g_in_play && g_frame - g_lvl_poll_frame < 30;

    if (kbd) {
      /* Android keycodes: SPACE 62, DPAD_UP 19, DPAD_DOWN 20, DPAD_LEFT 21, DPAD_RIGHT 22, W 51, S 47, A 29, D 32.
         The stick only moves sideways (and down): pushing it up never jumps. */
      static const int kc[9] = {62, 19, 20, 21, 22, 51, 47, 29, 32};
      int want[9] = {0};
      if (mod_drives) {
        /* all keys released */
      } else if (g_two_active) {
        if (!cur_ctx) {   /* 2-player: player 1 = W/S/A/D, player 2 = arrows */
          int p1[4], p2[4];
          read_single(&g_pad, p1);
          read_single(&g_pad2, p2);
          for (int k = 0; k < 4; k++) { want[5 + k] = p1[k]; want[1 + k] = p2[k]; }
        }
      } else if (g_solo) {   /* one sideways Joy-Con: its A-spot button jumps, the stick moves */
        if (!cur_ctx) {
          int p1[4];
          read_single(&g_pad, p1);
          want[0] = p1[0]; want[2] = p1[1]; want[3] = p1[2]; want[4] = p1[3];
        }
      } else {
        want[0] = !!(held & (HidNpadButton_ZR | HidNpadButton_R | (cur_ctx ? 0 : HidNpadButton_A)));
        if (!cur_ctx) {
          want[1] = !!(held & HidNpadButton_Up);
          want[2] = !!(held & HidNpadButton_Down) || st.y < -16000;
          want[3] = !!(held & HidNpadButton_Left) || st.x < -16000;
          want[4] = !!(held & HidNpadButton_Right) || st.x > 16000;
        }
      }
      for (int k = 0; k < 9; k++)
        if (want[k] != kstate[k]) { kstate[k] = want[k]; kbd(env, NULL, kc[k], want[k], 0, 0, 0, 0, t_now / 1000.0); }
    }

    HidTouchScreenState ts = {0};
    hidGetTouchScreenStates(&ts, 1);
    int n = ts.count > 16 ? 16 : ts.count;
    int32_t ids[16];
    float xs[16], ys[16];
    int32_t mv_ids[16];
    float mv_x[16], mv_y[16];
    int mv_n = 0;
    for (int i = 0; i < n; i++) {
      ids[i] = ts.touches[i].finger_id;
      xs[i] = ts.touches[i].x;
      ys[i] = ts.touches[i].y;
      int seen = 0;
      for (int j = 0; j < prev_n; j++) if (prev_ids[j] == ids[i]) seen = 1;
      if (!seen) { if (touch_begin) touch_begin(env, NULL, ids[i], xs[i], ys[i]); }
      else { mv_ids[mv_n] = ids[i]; mv_x[mv_n] = xs[i]; mv_y[mv_n] = ys[i]; mv_n++; }
    }
    if (mv_n && touch_move) {
      jobject a = jni_new_int_array(mv_n, mv_ids), b = jni_new_float_array(mv_n, mv_x), c = jni_new_float_array(mv_n, mv_y);
      touch_move(env, NULL, a, b, c);
      jni_free(a); jni_free(b); jni_free(c);
    }
    for (int j = 0; j < prev_n; j++) {
      int still = 0;
      for (int i = 0; i < n; i++) if (ids[i] == prev_ids[j]) still = 1;
      if (!still && touch_end) touch_end(env, NULL, prev_ids[j], prev_x[j], prev_y[j]);
    }
    memcpy(prev_ids, ids, sizeof(ids));
    memcpy(prev_x, xs, sizeof(xs));
    memcpy(prev_y, ys, sizeof(ys));
    prev_n = n;
    if (n) {   /* the touch screen wins: hide the cursor until the stick moves again */
      g_cur_hidden = 1;
      if (g_cur_down) { if (touch_end) touch_end(env, NULL, CURSOR_FINGER, g_cx, g_cy); g_cur_down = 0; }
    }

    xmem_commit();
    render(env, NULL);
    if (cur_ctx && !g_cur_hidden) cursor_draw(g_cx, g_cy);
    eglSwapBuffers(s_display, s_surface);
    frame++;
    g_frame = frame;
    if (frame == 1 || frame == 60 || frame % 1800 == 0) log_printf("frame %llu", (unsigned long long)frame);
    if (frame == 1800) geode_guard_clear();
    g_frames_drawn = 1;
  }
  /* like Android going to background: GD saves its data in applicationDidEnterBackground */
  g_frames_drawn = frame > 0;
  do_pause("exit");
  rumble_tick(1);
  threads_wait_saves(20000);
  appletUnhook(&g_focus_cookie);
  if (frame < 1800) geode_guard_clear();     /* clean exit counts as stable */
  log_flush();
}

/* One save per Switch profile. The original save (<base>/save) belongs to one profile: the one recorded in
   <base>/save/owner.txt, claimed by the first profile that opens the game. Every other profile gets its
   own <base>/profiles/<uid>/ with a fresh save and its own prefs.txt. */
static void select_profile(void) {
  Result rc = accountInitialize(AccountServiceType_Application);
  if (R_FAILED(rc)) { log_printf("profile: account service unavailable (0x%x), using the shared save", rc); return; }
  AccountUid uid = {0};
  rc = accountGetPreselectedUser(&uid);
  if (R_FAILED(rc) || !accountUidIsValid(&uid)) {
    PselUserSelectionSettings set;
    memset(&set, 0, sizeof(set));
    rc = pselShowUserSelector(&uid, &set);
  }
  if (R_FAILED(rc) || !accountUidIsValid(&uid)) {
    log_printf("profile: none selected (0x%x), using the shared save", rc);
    accountExit();
    return;
  }
  char nick[0x21] = "";
  AccountProfile prof;
  if (R_SUCCEEDED(accountGetProfile(&prof, uid))) {
    AccountProfileBase pb;
    if (R_SUCCEEDED(accountProfileGet(&prof, NULL, &pb))) { memcpy(nick, pb.nickname, 0x20); nick[0x20] = 0; }
    accountProfileClose(&prof);
  }
  accountExit();
  char id[40], owner[64] = "", ownf[320];
  snprintf(id, sizeof(id), "%016lx%016lx", (unsigned long)uid.uid[0], (unsigned long)uid.uid[1]);
  snprintf(ownf, sizeof(ownf), "%s/save/owner.txt", g_base_dir);
  FILE *f = fopen(ownf, "r");
  if (f) { if (!fgets(owner, sizeof(owner), f)) owner[0] = 0; fclose(f); owner[strcspn(owner, "\r\n")] = 0; }
  if (!owner[0]) {   /* first profile ever: it keeps the save that was already there */
    f = fopen(ownf, "w");
    if (f) { fprintf(f, "%s\n", id); fclose(f); snprintf(owner, sizeof(owner), "%s", id); }
    log_printf("profile: original save assigned to '%s'", nick);
  }
  if (!strcmp(owner, id)) {
    log_printf("profile: '%s' -> original save %s", nick, g_save_dir);
    return;
  }
  char dir[300];
  snprintf(dir, sizeof(dir), "%s/profiles", g_base_dir);
  mkdir(dir, 0777);
  snprintf(g_profile_dir, sizeof(g_profile_dir), "%s/profiles/%s", g_base_dir, id);
  mkdir(g_profile_dir, 0777);
  snprintf(g_save_dir, sizeof(g_save_dir), "%s/save", g_profile_dir);
  mkdir(g_save_dir, 0777);
  log_printf("profile: '%s' -> own save %s", nick, g_save_dir);
}

static void pause_thread(Handle h, const char *name) {
  (void)name;
  svcSetThreadActivity(h, ThreadActivity_Paused);
}

int main(int argc, char **argv) {
  g_start_ns = now_ns();
  mutexInit(&g_log_lock);

  if (argc > 0 && argv[0]) {
    const char *p = argv[0];
    if (!strncmp(p, "sdmc:", 5)) p += 5;
    snprintf(g_base_dir, sizeof(g_base_dir), "%s", p);
    char *slash = strrchr(g_base_dir, '/');
    if (slash && slash != g_base_dir) *slash = 0;
    else snprintf(g_base_dir, sizeof(g_base_dir), "/switch/gdash");
  }
  snprintf(g_save_dir, sizeof(g_save_dir), "%s/save", g_base_dir);
  snprintf(g_profile_dir, sizeof(g_profile_dir), "%s", g_base_dir);
  mkdir(g_save_dir, 0777);

  char path[320];
  snprintf(path, sizeof(path), "%s/log.txt", g_base_dir);
  g_log = fopen(path, "w");
  if (g_log) setvbuf(g_log, NULL, _IOFBF, 0x10000);
  log_printf("GDLoader-NX %s  base=%s  argv0=%s", LOADER_VERSION, g_base_dir, argc > 0 ? argv[0] : "(none)");
  if (argc > 0 && argv[0]) snprintf(g_argv0, sizeof(g_argv0), "%s", argv[0]);

  padConfigureInput(2, HidNpadStyleSet_NpadStandard);
  padInitializeDefault(&g_pad);
  hidInitializeTouchScreen();

  AppletType at = appletGetAppletType();
  log_printf("applet type %d", (int)at);
  if (at != AppletType_Application && at != AppletType_SystemApplication)
    fatal_error("Estás en modo applet (poca memoria).\nAbre hbmenu manteniendo R al iniciar un juego\ny lanza GDLoader desde ahí.");

  snprintf(path, sizeof(path), "%s/libcocos2dcpp.so", g_base_dir);
  if (!file_exists(path)) fatal_error("Falta %s\n(sácalo de lib/arm64-v8a/ del APK).", path);
  snprintf(path, sizeof(path), "%s/libfmod.so", g_base_dir);
  if (!file_exists(path)) fatal_error("Falta %s\n(sácalo de lib/arm64-v8a/ del APK).", path);
  if (find_apk()) fatal_error("No hay ningún .apk en %s.\nCopia ahí el APK de Geometry Dash (se leen los recursos de él).", g_base_dir);

  setlocale(LC_CTYPE, "C.UTF-8");
  imports_init();
  net_init();
  cpu_boost_init();
  select_profile();
  /* closing the software from HOME sends an exit request instead of killing us, so we can save first */
  appletLockExit();

  Result rc = threadCreate(&g_game_thread, game_main, NULL, NULL, 16 * 1024 * 1024, 0x2C, 0);
  if (R_FAILED(rc)) rc = threadCreate(&g_game_thread, game_main, NULL, NULL, 16 * 1024 * 1024, 0x2C, -2);
  if (R_FAILED(rc)) fatal_error("threadCreate falló: 0x%x", rc);
  threadStart(&g_game_thread);
  if (R_SUCCEEDED(threadCreate(&g_watchdog, watchdog_main, NULL, NULL, 0x10000, 0x2B, -2))) threadStart(&g_watchdog);
  threadWaitForExit(&g_game_thread);
  g_quit = 1;
  if (g_restart_req && g_argv0[0] && envHasNextLoad()) {
    Result nr = envSetNextLoad(g_argv0, g_argv0);
    log_printf("relaunch %s -> 0x%x", g_argv0, nr);
  }
  threadClose(&g_game_thread);
  cpu_boost_exit();
  /* GD, FMOD, Geode and mods keep worker threads running that know nothing about shutting down; tearing
     libnx down under them hung for a while and ended in an error screen. Everything is saved by now. */
  threads_foreach(pause_thread);
  appletUnlockExit();
  if (!g_restart_req) {
    log_printf("bye (process exit)");
    if (g_log) fclose(g_log);
    svcExitProcess();
  }
  log_printf("bye (relaunching)");
  if (g_log) fclose(g_log);
  return 0;
}
