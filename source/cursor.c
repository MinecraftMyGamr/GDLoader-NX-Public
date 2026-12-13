/* On-screen arrow cursor drawn with GLES2 right after GD renders a frame.
   cocos2d-x caches GL state (bound program, blend func, enabled attribs), so everything touched here is
   queried first and restored afterwards: the cache must keep matching the real GL state. */
#include <EGL/egl.h>
#include <stddef.h>
#include "common.h"

#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_CURRENT_PROGRAM 0x8B8D
#define GL_ARRAY_BUFFER 0x8892
#define GL_ARRAY_BUFFER_BINDING 0x8894
#define GL_VERTEX_ARRAY_BINDING_OES 0x85B5
#define GL_FRAMEBUFFER_BINDING 0x8CA6
#define GL_VERTEX_ATTRIB_ARRAY_ENABLED 0x8622
#define GL_BLEND 0x0BE2
#define GL_DEPTH_TEST 0x0B71
#define GL_STENCIL_TEST 0x0B90
#define GL_SCISSOR_TEST 0x0C11
#define GL_CULL_FACE 0x0B44
#define GL_BLEND_SRC_RGB 0x80C9
#define GL_BLEND_DST_RGB 0x80C8
#define GL_BLEND_SRC_ALPHA 0x80CB
#define GL_BLEND_DST_ALPHA 0x80CA
#define GL_VIEWPORT 0x0BA2
#define GL_TRIANGLES 4
#define GL_FLOAT 0x1406
#define GL_LINK_STATUS 0x8B82
#define GL_ONE 1
#define GL_SRC_ALPHA 0x0302
#define GL_ONE_MINUS_SRC_ALPHA 0x0303

static struct {
  unsigned (*CreateShader)(unsigned);
  void (*ShaderSource)(unsigned, int, const char *const *, const int *);
  void (*CompileShader)(unsigned);
  unsigned (*CreateProgram)(void);
  void (*AttachShader)(unsigned, unsigned);
  void (*BindAttribLocation)(unsigned, unsigned, const char *);
  void (*LinkProgram)(unsigned);
  void (*GetProgramiv)(unsigned, unsigned, int *);
  int (*GetUniformLocation)(unsigned, const char *);
  void (*UseProgram)(unsigned);
  void (*Uniform4f)(int, float, float, float, float);
  void (*VertexAttribPointer)(unsigned, int, unsigned, unsigned char, int, const void *);
  void (*EnableVertexAttribArray)(unsigned);
  void (*DisableVertexAttribArray)(unsigned);
  void (*GetVertexAttribiv)(unsigned, unsigned, int *);
  void (*DrawArrays)(unsigned, int, int);
  void (*GetIntegerv)(unsigned, int *);
  unsigned char (*IsEnabled)(unsigned);
  void (*Enable)(unsigned);
  void (*Disable)(unsigned);
  void (*BlendFuncSeparate)(unsigned, unsigned, unsigned, unsigned);
  void (*BindBuffer)(unsigned, unsigned);
  void (*Viewport)(int, int, int, int);
  void (*BindVertexArrayOES)(unsigned);   /* optional */
} gl;

static int g_state;   /* 0 = not set up, 1 = ready, -1 = unavailable */
static unsigned g_prog;
static int g_ucolor;

static int load_gl(void) {
  static const char *names[] = {
    "glCreateShader", "glShaderSource", "glCompileShader", "glCreateProgram", "glAttachShader",
    "glBindAttribLocation", "glLinkProgram", "glGetProgramiv", "glGetUniformLocation", "glUseProgram",
    "glUniform4f", "glVertexAttribPointer", "glEnableVertexAttribArray", "glDisableVertexAttribArray",
    "glGetVertexAttribiv", "glDrawArrays", "glGetIntegerv", "glIsEnabled", "glEnable", "glDisable",
    "glBlendFuncSeparate", "glBindBuffer", "glViewport", "glBindVertexArrayOES",
  };
  void **slot = (void **)&gl;
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    slot[i] = (void *)eglGetProcAddress(names[i]);
    if (!slot[i] && i + 1 < sizeof(names) / sizeof(names[0])) { log_printf("cursor: %s missing", names[i]); return -1; }
  }
  return 0;
}

static void cursor_gl_init(void) {
  g_state = -1;
  if (load_gl()) return;
  static const char *vs = "attribute vec2 p; void main() { gl_Position = vec4(p, 0.0, 1.0); }";
  static const char *fs = "precision mediump float; uniform vec4 c; void main() { gl_FragColor = c; }";
  unsigned v = gl.CreateShader(GL_VERTEX_SHADER), f = gl.CreateShader(GL_FRAGMENT_SHADER);
  gl.ShaderSource(v, 1, &vs, NULL); gl.CompileShader(v);
  gl.ShaderSource(f, 1, &fs, NULL); gl.CompileShader(f);
  int prev = 0;
  gl.GetIntegerv(GL_CURRENT_PROGRAM, &prev);
  g_prog = gl.CreateProgram();
  gl.AttachShader(g_prog, v);
  gl.AttachShader(g_prog, f);
  gl.BindAttribLocation(g_prog, 0, "p");
  gl.LinkProgram(g_prog);
  int ok = 0;
  gl.GetProgramiv(g_prog, GL_LINK_STATUS, &ok);
  if (!ok) { log_printf("cursor: shader link failed"); return; }
  g_ucolor = gl.GetUniformLocation(g_prog, "c");
  gl.UseProgram((unsigned)prev);
  g_state = 1;
  log_printf("cursor: ready");
}

/* arrow outline in pixels, tip at (0,0), as 5 triangles */
static const float k_arrow[15][2] = {
  {0, 0}, {0, 22}, {6, 17},
  {0, 0}, {6, 17}, {10, 16},
  {0, 0}, {10, 16}, {16, 16},
  {6, 17}, {10, 26}, {14, 24},
  {6, 17}, {14, 24}, {10, 16},
};

static void draw_arrow(float x, float y, float scale, float grow, float r, float g, float b) {
  float v[15][2];
  const float cx = 7, cy = 15;   /* roughly the arrow's centre: the outline grows around it */
  for (int i = 0; i < 15; i++) {
    float px = x + (cx + (k_arrow[i][0] - cx) * grow) * scale;
    float py = y + (cy + (k_arrow[i][1] - cy) * grow) * scale;
    v[i][0] = px / 640.0f - 1.0f;
    v[i][1] = 1.0f - py / 360.0f;
  }
  gl.Uniform4f(g_ucolor, r, g, b, 1.0f);
  gl.VertexAttribPointer(0, 2, GL_FLOAT, 0, 0, v);
  gl.DrawArrays(GL_TRIANGLES, 0, 15);
}

void cursor_draw(float x, float y) {
  if (!g_state) cursor_gl_init();
  if (g_state < 0) return;
  int fb = 0;
  gl.GetIntegerv(GL_FRAMEBUFFER_BINDING, &fb);
  if (fb) return;

  static const unsigned caps[5] = {GL_BLEND, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_SCISSOR_TEST, GL_CULL_FACE};
  unsigned char was[5];
  int prog = 0, abuf = 0, vao = 0, en0 = 0, vp[4] = {0}, bs = 0, bd = 0, bsa = 0, bda = 0;
  for (int i = 0; i < 5; i++) was[i] = gl.IsEnabled(caps[i]);
  gl.GetIntegerv(GL_CURRENT_PROGRAM, &prog);
  gl.GetIntegerv(GL_ARRAY_BUFFER_BINDING, &abuf);
  gl.GetIntegerv(GL_VIEWPORT, vp);
  gl.GetIntegerv(GL_BLEND_SRC_RGB, &bs);
  gl.GetIntegerv(GL_BLEND_DST_RGB, &bd);
  gl.GetIntegerv(GL_BLEND_SRC_ALPHA, &bsa);
  gl.GetIntegerv(GL_BLEND_DST_ALPHA, &bda);
  if (gl.BindVertexArrayOES) {
    gl.GetIntegerv(GL_VERTEX_ARRAY_BINDING_OES, &vao);
    if (vao) gl.BindVertexArrayOES(0);
  }
  gl.GetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &en0);

  for (int i = 1; i < 5; i++) if (was[i]) gl.Disable(caps[i]);
  gl.Enable(GL_BLEND);
  gl.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  gl.BindBuffer(GL_ARRAY_BUFFER, 0);
  gl.Viewport(0, 0, 1280, 720);
  gl.UseProgram(g_prog);
  gl.EnableVertexAttribArray(0);

  draw_arrow(x, y, 1.5f, 1.3f, 0, 0, 0);
  draw_arrow(x, y, 1.5f, 1.0f, 1, 1, 1);

  if (!en0) gl.DisableVertexAttribArray(0);
  gl.UseProgram((unsigned)prog);
  gl.Viewport(vp[0], vp[1], vp[2], vp[3]);
  gl.BindBuffer(GL_ARRAY_BUFFER, (unsigned)abuf);
  if (vao) gl.BindVertexArrayOES((unsigned)vao);
  gl.BlendFuncSeparate((unsigned)bs, (unsigned)bd, (unsigned)bsa, (unsigned)bda);
  if (!was[0]) gl.Disable(GL_BLEND);
  for (int i = 1; i < 5; i++) if (was[i]) gl.Enable(caps[i]);
}
