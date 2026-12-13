/* FMOD output plugin that plays FMOD's mix through the Switch's audout service.
   FMOD 2.x plugin ABI (fmod_output.h); method MIX_DIRECT: our thread pulls the mix. */
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include "common.h"

typedef struct {
  void *plugindata;
  int (*readfrommixer)(void *state, void *buffer, unsigned int length);
  void *alloc, *free, *log, *copyport, *requestreset;
} fmod_output_state;

typedef struct {
  unsigned int apiversion;
  const char *name;
  unsigned int version;
  unsigned int method;
  void *getnumdrivers, *getdriverinfo, *init, *start, *stop, *close, *update, *gethandle, *mixer;
  void *object3dgetinfo, *object3dalloc, *object3dfree, *object3dupdate, *openport, *closeport, *devicelistchanged;
} fmod_output_desc;

#define RATE 48000
#define NBUF 4
static int g_frames = 1024;                 /* frames per buffer = FMOD DSP buffer length */
static AudioOutBuffer g_buf[NBUF];
static void *g_mem[NBUF];
static Thread g_thread;
static volatile int g_run;
static fmod_output_state *g_state;
static int g_audout_up;

static int cb_getnumdrivers(void *st, int *n) { (void)st; *n = 1; return 0; }
static int cb_getdriverinfo(void *st, int id, char *name, int namelen, void *guid, int *rate, int *spkmode, int *chans) {
  (void)st; (void)id;
  if (name && namelen > 0) { strncpy(name, "Nintendo Switch", namelen - 1); name[namelen - 1] = 0; }
  if (guid) memset(guid, 0, 16);
  if (rate) *rate = RATE;
  if (spkmode) *spkmode = 3;                /* FMOD_SPEAKERMODE_STEREO */
  if (chans) *chans = 2;
  return 0;
}
static int cb_init(void *st, int drv, unsigned flags, int *rate, int *spkmode, int *chans, int *fmt, int dsplen,
                   int *a, int *b, void *c) {
  (void)drv; (void)flags; (void)a; (void)b; (void)c;
  g_state = st;
  *rate = RATE;
  *spkmode = 3;
  *chans = 2;
  *fmt = 2;                                 /* FMOD_SOUND_FORMAT_PCM16 */
  if (dsplen >= 256 && dsplen <= 8192) g_frames = dsplen;
  Result rc = audoutInitialize();
  if (R_FAILED(rc)) { log_printf("audio: audoutInitialize failed 0x%x", rc); return 1; }
  rc = audoutStartAudioOut();
  if (R_FAILED(rc)) { log_printf("audio: audoutStartAudioOut failed 0x%x", rc); audoutExit(); return 1; }
  g_audout_up = 1;
  size_t bytes = (size_t)g_frames * 4, alloc = (bytes + 0xfff) & ~0xfffUL;
  for (int i = 0; i < NBUF; i++) {
    g_mem[i] = memalign(0x1000, alloc);
    if (!g_mem[i]) return 1;
    memset(g_mem[i], 0, alloc);
    g_buf[i].next = NULL;
    g_buf[i].buffer = g_mem[i];
    g_buf[i].buffer_size = alloc;
    g_buf[i].data_size = bytes;
    g_buf[i].data_offset = 0;
  }
  log_printf("audio: audout %u Hz, %u ch, %d frames x %d buffers", audoutGetSampleRate(), audoutGetChannelCount(), g_frames, NBUF);
  return 0;
}

static void fill(AudioOutBuffer *b) {
  int r = g_state->readfrommixer(g_state, b->buffer, g_frames);
  if (r) memset(b->buffer, 0, b->data_size);
  armDCacheFlush(b->buffer, b->buffer_size);
}

static void audio_thread(void *arg) {
  (void)arg;
  for (int i = 0; i < NBUF; i++) { fill(&g_buf[i]); audoutAppendAudioOutBuffer(&g_buf[i]); }
  while (g_run) {
    AudioOutBuffer *rel = NULL;
    u32 cnt = 0;
    if (R_FAILED(audoutWaitPlayFinish(&rel, &cnt, 100000000ULL))) continue;
    /* libnx hands back one released buffer per call: drain them all */
    while (rel && cnt) {
      rel->next = NULL;
      fill(rel);
      audoutAppendAudioOutBuffer(rel);
      rel = NULL; cnt = 0;
      if (R_FAILED(audoutGetReleasedAudioOutBuffer(&rel, &cnt))) break;
    }
  }
}

static int cb_start(void *st) {
  (void)st;
  g_run = 1;
  Result rc = threadCreate(&g_thread, audio_thread, NULL, NULL, 0x10000, 0x2B, 2);
  if (R_FAILED(rc)) rc = threadCreate(&g_thread, audio_thread, NULL, NULL, 0x10000, 0x2B, -2);
  if (R_FAILED(rc)) { log_printf("audio: thread create failed 0x%x", rc); return 1; }
  threadStart(&g_thread);
  log_printf("audio: started");
  return 0;
}
static int cb_stop(void *st) {
  (void)st;
  if (g_run) { g_run = 0; threadWaitForExit(&g_thread); threadClose(&g_thread); }
  return 0;
}
static int cb_close(void *st) {
  cb_stop(st);
  if (g_audout_up) { audoutStopAudioOut(); audoutExit(); g_audout_up = 0; }
  for (int i = 0; i < NBUF; i++) { free(g_mem[i]); g_mem[i] = NULL; }
  return 0;
}

/* Called from the FMOD System::init interposer. Returns 0 if FMOD now outputs to audout. */
int audio_setup_fmod(void *sys, void *reg_output, void *set_by_plugin) {
  int (*reg)(void *, const fmod_output_desc *, unsigned *) = reg_output;
  int (*setp)(void *, unsigned) = set_by_plugin;
  if (!reg || !setp) return -1;
  static fmod_output_desc d;
  memset(&d, 0, sizeof(d));
  d.name = "switch-audout";
  d.version = 1;
  d.method = 0;                             /* FMOD_OUTPUT_METHOD_MIX_DIRECT */
  d.getnumdrivers = cb_getnumdrivers;
  d.getdriverinfo = cb_getdriverinfo;
  d.init = cb_init;
  d.start = cb_start;
  d.stop = cb_stop;
  d.close = cb_close;
  static const unsigned versions[] = {5, 4, 6};
  for (int i = 0; i < 3; i++) {
    unsigned h = 0;
    d.apiversion = versions[i];
    int r = reg(sys, &d, &h);
    log_printf("audio: registerOutput(api %u) = %d", versions[i], r);
    if (r) continue;
    r = setp(sys, h);
    log_printf("audio: setOutputByPlugin = %d", r);
    return r;
  }
  return -1;
}
