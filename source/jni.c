/* A tiny fake Java world: enough of JNI for cocos2d-x / GD to talk to "Java". */
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "common.h"

typedef int32_t jint;
typedef int64_t jlong;
typedef uint8_t jboolean;
typedef uint16_t jchar;
typedef union { jboolean z; int8_t b; jchar c; int16_t s; jint i; jlong j; float f; double d; jobject l; } jvalue;

#define JMAGIC 0x4A4F424AU
enum { K_CLASS = 1, K_OBJ, K_STR, K_ARR };
typedef struct jobj {
  uint32_t magic;
  int kind;
  char *cls;     /* class name (for K_CLASS/K_OBJ) or element sig (K_ARR) */
  char *str;     /* K_STR: UTF-8 */
  int elsize, len;
  void *data;    /* K_ARR */
} jobj;

typedef struct jmeth {
  char *cls, *name, *sig;
  int is_static, calls;
} jmeth;

static jobj *new_obj(int kind, const char *cls) {
  jobj *o = calloc(1, sizeof(*o));
  o->magic = JMAGIC;
  o->kind = kind;
  o->cls = strdup(cls ? cls : "java/lang/Object");
  return o;
}
static int valid(jobject o) { return o && ((jobj *)o)->magic == JMAGIC; }
static const char *cls_of(jobject o) { return valid(o) ? ((jobj *)o)->cls : "?"; }

jobject jni_new_string(const char *s) {
  jobj *o = new_obj(K_STR, "java/lang/String");
  o->str = strdup(s ? s : "");
  return o;
}
static const char *str_of(jobject o) { return (valid(o) && ((jobj *)o)->kind == K_STR) ? ((jobj *)o)->str : ""; }
const char *jni_str(jobject o) { return str_of(o); }

static jobj *new_array(const char *elsig, int elsize, int n) {
  jobj *o = new_obj(K_ARR, elsig);
  o->elsize = elsize;
  o->len = n;
  o->data = calloc(n ? n : 1, elsize);
  return o;
}
jobject jni_new_int_array(int n, const int32_t *d) { jobj *o = new_array("I", 4, n); memcpy(o->data, d, n * 4); return o; }
jobject jni_new_float_array(int n, const float *d) { jobj *o = new_array("F", 4, n); memcpy(o->data, d, n * 4); return o; }
void jni_free(jobject p) {
  jobj *o = p;
  if (!valid(o)) return;
  o->magic = 0;
  free(o->cls); free(o->str); free(o->data); free(o);
}

/* class objects are interned by name */
static jobj *g_classes[256];
static int g_nclasses;
static jobj *find_class(const char *name) {
  char buf[256];
  snprintf(buf, sizeof(buf), "%s", name ? name : "?");
  for (char *p = buf; *p; p++) if (*p == '.') *p = '/';
  for (int i = 0; i < g_nclasses; i++) if (!strcmp(g_classes[i]->cls, buf)) return g_classes[i];
  jobj *c = new_obj(K_CLASS, buf);
  if (g_nclasses < 256) g_classes[g_nclasses++] = c;
  return c;
}

/* method/field ids are interned by (class, name, sig) */
static jmeth **g_meths;
static int g_nmeths, g_capmeths;
static Mutex g_meth_lock;
static jmeth *get_meth(jobject clazz, const char *name, const char *sig, int is_static) {
  const char *cls = cls_of(clazz);
  mutexLock(&g_meth_lock);
  for (int i = 0; i < g_nmeths; i++) {
    jmeth *m = g_meths[i];
    if (!strcmp(m->name, name) && !strcmp(m->sig, sig) && !strcmp(m->cls, cls)) { mutexUnlock(&g_meth_lock); return m; }
  }
  if (g_nmeths == g_capmeths) {
    g_capmeths = g_capmeths ? g_capmeths * 2 : 128;
    g_meths = realloc(g_meths, g_capmeths * sizeof(*g_meths));
  }
  jmeth *m = calloc(1, sizeof(*m));
  m->cls = strdup(cls); m->name = strdup(name); m->sig = strdup(sig); m->is_static = is_static;
  g_meths[g_nmeths++] = m;
  mutexUnlock(&g_meth_lock);
  return m;
}

/* ------------------------------------------------------------------ */
/* SharedPreferences replacement: prefs.txt with lines "type\tkey\tvalue" */
typedef struct { char type; char *key; char *val; } pref_t;
static pref_t *g_prefs;
static int g_nprefs;
static Mutex g_pref_lock;

static void prefs_save(void) {
  char path[320];
  snprintf(path, sizeof(path), "%s/prefs.txt", g_profile_dir);
  FILE *f = fopen(path, "w");
  if (!f) return;
  for (int i = 0; i < g_nprefs; i++) fprintf(f, "%c\t%s\t%s\n", g_prefs[i].type, g_prefs[i].key, g_prefs[i].val);
  fclose(f);
}
static const char *pref_get(const char *key) {
  for (int i = 0; i < g_nprefs; i++) if (!strcmp(g_prefs[i].key, key)) return g_prefs[i].val;
  return NULL;
}
static void pref_set(char type, const char *key, const char *val, int save) {
  mutexLock(&g_pref_lock);
  int i;
  for (i = 0; i < g_nprefs; i++) if (!strcmp(g_prefs[i].key, key)) break;
  if (i == g_nprefs) {
    g_prefs = realloc(g_prefs, (g_nprefs + 1) * sizeof(pref_t));
    g_prefs[i].key = strdup(key);
    g_prefs[i].val = NULL;
    g_nprefs++;
  }
  free(g_prefs[i].val);
  g_prefs[i].val = strdup(val);
  g_prefs[i].type = type;
  if (save) prefs_save();
  mutexUnlock(&g_pref_lock);
}
void prefs_load(void) {
  char path[320], line[4096];
  snprintf(path, sizeof(path), "%s/prefs.txt", g_profile_dir);
  FILE *f = fopen(path, "r");
  if (!f) return;
  while (fgets(line, sizeof(line), f)) {
    line[strcspn(line, "\r\n")] = 0;
    char *k = strchr(line, '\t');
    if (!k) continue;
    char *v = strchr(k + 1, '\t');
    if (!v) continue;
    *v = 0;
    pref_set(line[0], k + 1, v + 1, 0);
  }
  fclose(f);
  log_printf("prefs: loaded %d keys", g_nprefs);
}

/* ------------------------------------------------------------------ */
/* method dispatch */
static char ret_type(const jmeth *m) { const char *p = strchr(m->sig, ')'); return p ? p[1] : 'V'; }

static void set_num(jvalue *r, char t, double v) {
  switch (t) {
    case 'Z': r->z = v != 0; break;
    case 'B': case 'C': case 'S': case 'I': r->i = (jint)v; break;
    case 'J': r->j = (jlong)v; break;
    case 'F': r->f = (float)v; break;
    case 'D': r->d = v; break;
    default: break;
  }
}
static jvalue default_ret(const jmeth *m) {
  jvalue r; r.j = 0;
  const char *p = strchr(m->sig, ')');
  if (!p) return r;
  p++;
  if (!strcmp(p, "Ljava/lang/String;")) r.l = jni_new_string("");
  else if (*p == '[') r.l = new_array(p + 1, 8, 0);
  else if (*p == 'L') { char buf[200]; snprintf(buf, sizeof(buf), "%s", p + 1); buf[strcspn(buf, ";")] = 0; r.l = new_obj(K_OBJ, buf); }
  return r;
}
/* numeric value of argument i as text, typed by its signature char */
static void arg_text(const jmeth *m, int idx, const jvalue *a, char *buf, size_t len) {
  const char *p = m->sig + 1;
  for (int i = 0; *p && *p != ')'; i++) {
    char t = *p;
    if (t == '[') { while (*p == '[') p++; t = '['; }
    if (*p == 'L') { p = strchr(p, ';'); t = 'L'; }
    if (i == idx) {
      switch (t) {
        case 'Z': snprintf(buf, len, "%s", a[i].z ? "true" : "false"); return;
        case 'B': case 'C': case 'S': case 'I': snprintf(buf, len, "%d", a[i].i); return;
        case 'J': snprintf(buf, len, "%lld", (long long)a[i].j); return;
        case 'F': snprintf(buf, len, "%g", a[i].f); return;
        case 'D': snprintf(buf, len, "%.17g", a[i].d); return;
        case 'L': snprintf(buf, len, "%s", str_of(a[i].l)); return;
        default: snprintf(buf, len, "?"); return;
      }
    }
    p++;
  }
  snprintf(buf, len, "?");
}

static char g_udid[40];

static jvalue call_method(jmeth *m, jobject thiz, const jvalue *a) {
  (void)thiz;
  jvalue r; r.j = 0;
  if (!m) { log_printf("JNI call with NULL method id"); return r; }
  char t = ret_type(m);
  const char *n = m->name;
  char tmp[512];
  m->calls++;
#define IS(x) (!strcmp(n, x))
  if (m->calls <= 3 || strstr(n, "File") || strstr(n, "save") || strstr(n, "load")) {
    char a0[160] = "", a1[160] = "";
    if (m->sig[1] != ')') arg_text(m, 0, a, a0, sizeof(a0));
    if (strchr(m->sig, ')') - m->sig > 2) arg_text(m, 1, a, a1, sizeof(a1));
    log_printf("JNI %s.%s%s (%s, %s)", m->cls, n, m->sig, a0, a1);
  }

  if (IS("getCocos2dxPackageName") || IS("getPackageName")) r.l = jni_new_string(GD_PACKAGE);
  else if (IS("getCocos2dxWritablePath")) r.l = jni_new_string(g_save_dir);
  else if (IS("getCurrentLanguage")) r.l = jni_new_string("en");
  else if (IS("getDPI")) set_num(&r, t, 160);
  else if (IS("getDeviceRefreshRate")) set_num(&r, t, 60);
  else if (IS("uptimeMillis")) set_num(&r, t, (double)now_ms());
  else if (IS("isNetworkAvailable")) r.z = g_net_ok;
  else if (IS("getUserID")) r.l = jni_new_string(g_udid);
  else if (IS("getStringWithEllipsis")) r.l = jni_new_string(str_of(a[0].l));
  else if (IS("loadClass")) r.l = find_class(str_of(a[0].l));
  else if (IS("checkInit")) r.z = 1;                     /* org/fmod/FMOD: Java side "initialised" */
  else if (IS("getAssetManager")) r.l = new_obj(K_OBJ, "android/content/res/AssetManager");
  else if (IS("getClassLoader")) r.l = new_obj(K_OBJ, "java/lang/ClassLoader");
  /* com/geode/launcher/utils/GeodeUtils (Geode's Android launcher) */
  else if (IS("getBaseDirectory")) r.l = jni_new_string(g_base_dir);
  else if (IS("getInternalDirectory")) { snprintf(tmp, sizeof(tmp), "%s/geode-internal", g_base_dir); r.l = jni_new_string(tmp); }
  else if (IS("getLauncherVersion")) set_num(&r, t, 100);
  else if (IS("getLaunchArguments")) r.l = jni_new_string(g_geode_safe ? "--geode:safe-mode" : "");
  else if (IS("readClipboard")) r.l = jni_new_string("");
  else if (IS("reportPlatformCapability") || IS("openFolder") || IS("selectFiles") || IS("selectFile")) r.z = 0;
  else if (IS("getPermissionStatus")) r.z = 1;
  else if (IS("terminateProcess")) { log_printf("GD asked to quit"); g_terminate_req = 1; }
  else if (IS("restartGame")) { log_printf("Geode asked to restart the game"); g_restart_req = 1; }
  /* a text box got focus: the main loop opens the Switch keyboard */
  else if (IS("openIMEKeyboard") || (IS("setKeyboardState") && a[0].z)) { log_printf("GD wants the keyboard"); g_ime_req = 1; }
  else if (IS("closeIMEKeyboard") || IS("setKeyboardState") || IS("setKeyboardInputFlags")) {}
  else if (IS("getScreenInsets")) { static const int32_t z[4] = {0, 0, 0, 0}; r.l = jni_new_int_array(4, z); }
  else if (IS("openWebview")) log_printf("Geode wants to open %s (no browser on this port)", str_of(a[0].l));
  else if (strstr(n, "ForKey") && !strncmp(n, "get", 3)) {
    const char *key = str_of(a[0].l);
    const char *v = pref_get(key);
    if (t == 'L') r.l = jni_new_string(v ? v : str_of(a[1].l));
    else if (v) set_num(&r, t, t == 'Z' ? (double)(strcmp(v, "true") == 0 || atoi(v) != 0) : strtod(v, NULL));
    else r = a[1];
  } else if (strstr(n, "ForKey") && !strncmp(n, "set", 3)) {
    arg_text(m, 1, a, tmp, sizeof(tmp));
    pref_set(m->sig[strlen("(Ljava/lang/String;")] == 'L' ? 'S' : m->sig[strlen("(Ljava/lang/String;")], str_of(a[0].l), tmp, 1);
  } else {
    if (m->calls == 1) log_printf("JNI   -> not implemented, default return");
    r = default_ret(m);
  }
#undef IS
  return r;
}

static int va_to_jv(const char *sig, va_list ap, jvalue *out, int max) {
  const char *p = sig + 1;
  int i = 0;
  while (*p && *p != ')' && i < max) {
    out[i].j = 0;
    switch (*p) {
      case 'Z': out[i].z = (jboolean)va_arg(ap, int); break;
      case 'B': case 'C': case 'S': case 'I': out[i].i = va_arg(ap, int); break;
      case 'J': out[i].j = va_arg(ap, long long); break;
      case 'F': out[i].f = (float)va_arg(ap, double); break;
      case 'D': out[i].d = va_arg(ap, double); break;
      case 'L': out[i].l = va_arg(ap, void *); p = strchr(p, ';'); break;
      case '[':
        while (*p == '[') p++;
        if (*p == 'L') p = strchr(p, ';');
        out[i].l = va_arg(ap, void *);
        break;
      default: break;
    }
    if (!p) break;
    p++;
    i++;
  }
  return i;
}

/* ------------------------------------------------------------------ */
/* JNIEnv functions */
#define ENV void *env
static jint GetVersion(ENV) { (void)env; return 0x00010006; }
static jobject FindClass(ENV, const char *name) { (void)env; return find_class(name); }
static jobject GetSuperclass(ENV, jobject c) { (void)env; (void)c; return find_class("java/lang/Object"); }
static jboolean RetTrue(ENV) { (void)env; return 1; }
static jint Ret0(ENV) { (void)env; return 0; }
static jobject RetNull(ENV) { (void)env; return NULL; }
static void Nop(ENV) { (void)env; }
static jint ThrowNew(ENV, jobject c, const char *msg) { (void)env; log_printf("JNI ThrowNew %s: %s", cls_of(c), msg); return 0; }
static void FatalError(ENV, const char *msg) { (void)env; fatal_error("JNI FatalError: %s", msg); }
static jobject PopLocalFrame(ENV, jobject r) { (void)env; return r; }
static jobject RetArg1(ENV, jobject o) { (void)env; return o; }
static jboolean IsSameObject(ENV, jobject a, jobject b) { (void)env; return a == b; }
static jobject AllocObject(ENV, jobject c) { (void)env; return new_obj(K_OBJ, cls_of(c)); }
static jobject new_object(jobject c, jmeth *m) {
  log_printf("JNI new %s%s", cls_of(c), m ? m->sig : "");
  return new_obj(K_OBJ, cls_of(c));
}
static jobject NewObjectV(ENV, jobject c, jmeth *m, va_list ap) { (void)env; (void)ap; return new_object(c, m); }
static jobject NewObject(ENV, jobject c, jmeth *m, ...) { (void)env; return new_object(c, m); }
static jobject NewObjectA(ENV, jobject c, jmeth *m, const jvalue *a) { (void)env; (void)a; return new_object(c, m); }
static jobject GetObjectClass(ENV, jobject o) {
  (void)env;
  if (!valid(o)) return find_class("java/lang/Object");
  jobj *j = o;
  return j->kind == K_CLASS ? find_class("java/lang/Class") : find_class(j->cls);
}
static jmeth *GetMethodID(ENV, jobject c, const char *n, const char *s) { (void)env; return get_meth(c, n, s, 0); }
static jmeth *GetStaticMethodID(ENV, jobject c, const char *n, const char *s) { (void)env; return get_meth(c, n, s, 1); }

#define DEFCALL(T, ctype, field)                                                                   \
  static ctype Call##T##MethodV(ENV, jobject o, jmeth *m, va_list ap) {                            \
    (void)env; jvalue a[24]; if (m) va_to_jv(m->sig, ap, a, 24); return (ctype)call_method(m, o, a).field; \
  }                                                                                                \
  static ctype Call##T##Method(ENV, jobject o, jmeth *m, ...) {                                    \
    va_list ap; va_start(ap, m); ctype r = Call##T##MethodV(env, o, m, ap); va_end(ap); return r;  \
  }                                                                                                \
  static ctype Call##T##MethodA(ENV, jobject o, jmeth *m, const jvalue *a) {                       \
    (void)env; return (ctype)call_method(m, o, a).field;                                           \
  }                                                                                                \
  static ctype CallNV##T##MethodV(ENV, jobject o, jobject c, jmeth *m, va_list ap) {               \
    (void)c; return Call##T##MethodV(env, o, m, ap);                                               \
  }                                                                                                \
  static ctype CallNV##T##Method(ENV, jobject o, jobject c, jmeth *m, ...) {                       \
    (void)c; va_list ap; va_start(ap, m); ctype r = Call##T##MethodV(env, o, m, ap); va_end(ap); return r; \
  }                                                                                                \
  static ctype CallNV##T##MethodA(ENV, jobject o, jobject c, jmeth *m, const jvalue *a) {          \
    (void)c; return Call##T##MethodA(env, o, m, a);                                                \
  }
DEFCALL(Object, jobject, l)
DEFCALL(Boolean, jboolean, z)
DEFCALL(Byte, int8_t, b)
DEFCALL(Char, jchar, c)
DEFCALL(Short, int16_t, s)
DEFCALL(Int, jint, i)
DEFCALL(Long, jlong, j)
DEFCALL(Float, float, f)
DEFCALL(Double, double, d)

static void CallVoidMethodV(ENV, jobject o, jmeth *m, va_list ap) { (void)env; jvalue a[24]; if (m) va_to_jv(m->sig, ap, a, 24); call_method(m, o, a); }
static void CallVoidMethod(ENV, jobject o, jmeth *m, ...) { va_list ap; va_start(ap, m); CallVoidMethodV(env, o, m, ap); va_end(ap); }
static void CallVoidMethodA(ENV, jobject o, jmeth *m, const jvalue *a) { (void)env; call_method(m, o, a); }
static void CallNVVoidMethodV(ENV, jobject o, jobject c, jmeth *m, va_list ap) { (void)c; CallVoidMethodV(env, o, m, ap); }
static void CallNVVoidMethod(ENV, jobject o, jobject c, jmeth *m, ...) { (void)c; va_list ap; va_start(ap, m); CallVoidMethodV(env, o, m, ap); va_end(ap); }
static void CallNVVoidMethodA(ENV, jobject o, jobject c, jmeth *m, const jvalue *a) { (void)c; CallVoidMethodA(env, o, m, a); }

/* fields */
static jmeth *GetFieldID(ENV, jobject c, const char *n, const char *s) { (void)env; return get_meth(c, n, s, 0); }
static jmeth *GetStaticFieldID(ENV, jobject c, const char *n, const char *s) { (void)env; return get_meth(c, n, s, 1); }
static jobject GetObjectField(ENV, jobject o, jmeth *f) {
  (void)env; (void)o;
  log_printf("JNI field %s.%s %s", f->cls, f->name, f->sig);
  if (!strcmp(f->sig, "Ljava/lang/String;")) return jni_new_string(f->name);
  return new_obj(K_OBJ, "java/lang/Object");
}
static jlong GetIntField(ENV, jobject o, jmeth *f) { (void)env; (void)o; log_printf("JNI field %s.%s %s", f->cls, f->name, f->sig); return 0; }
static float GetFloatField(ENV, jobject o, jmeth *f) { (void)env; (void)o; (void)f; return 0; }
static double GetDoubleField(ENV, jobject o, jmeth *f) { (void)env; (void)o; (void)f; return 0; }

/* strings */
static jobject NewStringUTF(ENV, const char *s) { (void)env; return jni_new_string(s); }
static const char *GetStringUTFChars(ENV, jobject s, jboolean *copy) { (void)env; if (copy) *copy = 0; return str_of(s); }
static jint GetStringUTFLength(ENV, jobject s) { (void)env; return strlen(str_of(s)); }
static jint GetStringLength(ENV, jobject s) {
  (void)env;
  const unsigned char *p = (const unsigned char *)str_of(s);
  jint n = 0;
  for (; *p; p++) if ((*p & 0xC0) != 0x80) n += (*p >= 0xF0) ? 2 : 1;
  return n;
}
static jchar *u8_to_u16(const char *s, int *outlen) {
  size_t l = strlen(s);
  jchar *o = malloc((l + 1) * 2 * sizeof(jchar));
  int n = 0;
  const unsigned char *p = (const unsigned char *)s;
  while (*p) {
    uint32_t c;
    if (*p < 0x80) c = *p++;
    else if ((*p & 0xE0) == 0xC0) { c = (*p++ & 0x1F) << 6; if (*p) c |= (*p++ & 0x3F); }
    else if ((*p & 0xF0) == 0xE0) { c = (*p++ & 0x0F) << 12; if (*p) c |= (*p++ & 0x3F) << 6; if (*p) c |= (*p++ & 0x3F); }
    else { c = (*p++ & 0x07) << 18; if (*p) c |= (*p++ & 0x3F) << 12; if (*p) c |= (*p++ & 0x3F) << 6; if (*p) c |= (*p++ & 0x3F); }
    if (c >= 0x10000) { c -= 0x10000; o[n++] = 0xD800 + (c >> 10); o[n++] = 0xDC00 + (c & 0x3FF); }
    else o[n++] = c;
  }
  o[n] = 0;
  if (outlen) *outlen = n;
  return o;
}
static const jchar *GetStringChars(ENV, jobject s, jboolean *copy) { (void)env; if (copy) *copy = 1; return u8_to_u16(str_of(s), NULL); }
static void ReleaseStringChars(ENV, jobject s, const jchar *c) { (void)env; (void)s; free((void *)c); }
static jobject NewString(ENV, const jchar *u, jint len) {
  (void)env;
  char *o = malloc(len * 4 + 1);
  int n = 0;
  for (int i = 0; i < len; i++) {
    uint32_t c = u[i];
    if (c >= 0xD800 && c < 0xDC00 && i + 1 < len) { c = 0x10000 + ((c - 0xD800) << 10) + (u[i + 1] - 0xDC00); i++; }
    if (c < 0x80) o[n++] = c;
    else if (c < 0x800) { o[n++] = 0xC0 | (c >> 6); o[n++] = 0x80 | (c & 0x3F); }
    else if (c < 0x10000) { o[n++] = 0xE0 | (c >> 12); o[n++] = 0x80 | ((c >> 6) & 0x3F); o[n++] = 0x80 | (c & 0x3F); }
    else { o[n++] = 0xF0 | (c >> 18); o[n++] = 0x80 | ((c >> 12) & 0x3F); o[n++] = 0x80 | ((c >> 6) & 0x3F); o[n++] = 0x80 | (c & 0x3F); }
  }
  o[n] = 0;
  jobject r = jni_new_string(o);
  free(o);
  return r;
}
static void GetStringRegion(ENV, jobject s, jint start, jint len, jchar *buf) {
  (void)env;
  int n;
  jchar *u = u8_to_u16(str_of(s), &n);
  for (int i = 0; i < len && start + i < n; i++) buf[i] = u[start + i];
  free(u);
}
static void GetStringUTFRegion(ENV, jobject s, jint start, jint len, char *buf) {
  (void)env;
  const char *p = str_of(s);
  int l = strlen(p);
  if (start > l) start = l;
  if (start + len > l) len = l - start;
  memcpy(buf, p + start, len);
  buf[len] = 0;
}

/* arrays */
static jint GetArrayLength(ENV, jobject a) { (void)env; return valid(a) ? ((jobj *)a)->len : 0; }
static jobject NewObjectArray(ENV, jint n, jobject cls, jobject init) {
  (void)env; (void)cls;
  jobj *o = new_array("L", sizeof(void *), n);
  for (int i = 0; i < n; i++) ((void **)o->data)[i] = init;
  return o;
}
static jobject GetObjectArrayElement(ENV, jobject a, jint i) {
  (void)env;
  jobj *o = a;
  return (valid(o) && i >= 0 && i < o->len) ? ((void **)o->data)[i] : NULL;
}
static void SetObjectArrayElement(ENV, jobject a, jint i, jobject v) {
  (void)env;
  jobj *o = a;
  if (valid(o) && i >= 0 && i < o->len) ((void **)o->data)[i] = v;
}
#define NEWARR(T, sig, size) static jobject New##T##Array(ENV, jint n) { (void)env; return new_array(sig, size, n); }
NEWARR(Boolean, "Z", 1) NEWARR(Byte, "B", 1) NEWARR(Char, "C", 2) NEWARR(Short, "S", 2)
NEWARR(Int, "I", 4) NEWARR(Long, "J", 8) NEWARR(Float, "F", 4) NEWARR(Double, "D", 8)
static void *GetArrayElements(ENV, jobject a, jboolean *copy) { (void)env; if (copy) *copy = 0; return valid(a) ? ((jobj *)a)->data : NULL; }
static void ReleaseArrayElements(ENV, jobject a, void *e, jint mode) { (void)env; (void)a; (void)e; (void)mode; }
static void GetArrayRegion(ENV, jobject a, jint start, jint len, void *buf) {
  (void)env;
  jobj *o = a;
  if (!valid(o) || start < 0 || start + len > o->len) return;
  memcpy(buf, (char *)o->data + start * o->elsize, len * o->elsize);
}
static void SetArrayRegion(ENV, jobject a, jint start, jint len, const void *buf) {
  (void)env;
  jobj *o = a;
  if (!valid(o) || start < 0 || start + len > o->len) return;
  memcpy((char *)o->data + start * o->elsize, buf, len * o->elsize);
}
static void *GetPrimitiveArrayCritical(ENV, jobject a, jboolean *copy) { return GetArrayElements(env, a, copy); }

static jint RegisterNatives(ENV, jobject c, const void *methods, jint n) {
  (void)env; (void)methods;
  log_printf("JNI RegisterNatives %s (%d methods)", cls_of(c), n);
  return 0;
}
static void *g_vm;
static jint GetJavaVM(ENV, void **vm) { (void)env; *vm = g_vm; return 0; }

/* ------------------------------------------------------------------ */
/* one logging stub per table slot, so unknown calls say which slot */
#define NFUNCS 233
static void jni_unimpl(int i) { log_printf("JNI function #%d not implemented", i); }
#define ST(n) static intptr_t st_##n(void) { jni_unimpl(n); return 0; }
#define ST10(t) ST(t##0) ST(t##1) ST(t##2) ST(t##3) ST(t##4) ST(t##5) ST(t##6) ST(t##7) ST(t##8) ST(t##9)
ST10() ST10(1) ST10(2) ST10(3) ST10(4) ST10(5) ST10(6) ST10(7) ST10(8) ST10(9) ST10(10) ST10(11) ST10(12)
ST10(13) ST10(14) ST10(15) ST10(16) ST10(17) ST10(18) ST10(19) ST10(20) ST10(21) ST10(22) ST(230) ST(231) ST(232)
#define SP(n) (void *)st_##n,
#define SP10(t) SP(t##0) SP(t##1) SP(t##2) SP(t##3) SP(t##4) SP(t##5) SP(t##6) SP(t##7) SP(t##8) SP(t##9)
static void *g_stubs[NFUNCS] = {
  SP10() SP10(1) SP10(2) SP10(3) SP10(4) SP10(5) SP10(6) SP10(7) SP10(8) SP10(9) SP10(10) SP10(11) SP10(12)
  SP10(13) SP10(14) SP10(15) SP10(16) SP10(17) SP10(18) SP10(19) SP10(20) SP10(21) SP10(22) SP(230) SP(231) SP(232)
};

static void *g_env_table[NFUNCS];
static void *g_env_ptr = g_env_table;   /* JNIEnv* points here */

/* JavaVM */
static jint vm_ok(void *vm) { (void)vm; return 0; }
static jint vm_getenv(void *vm, void **env, jint ver) { (void)vm; (void)ver; *env = &g_env_ptr; return 0; }
static jint vm_attach(void *vm, void **env, void *args) { (void)vm; (void)args; *env = &g_env_ptr; return 0; }
static void *g_vm_table[8];
static void *g_vm_ptr = g_vm_table;

void *jni_env(void) { return &g_env_ptr; }

void *jni_init(void) {
  mutexInit(&g_meth_lock);
  mutexInit(&g_pref_lock);
  void **t = g_env_table;
  for (int i = 0; i < NFUNCS; i++) t[i] = g_stubs[i];

  t[4] = GetVersion; t[6] = FindClass; t[10] = GetSuperclass; t[11] = RetTrue;
  t[13] = Ret0; t[14] = ThrowNew; t[15] = RetNull; t[16] = Nop; t[17] = Nop; t[18] = FatalError;
  t[19] = Ret0; t[20] = PopLocalFrame; t[21] = RetArg1; t[22] = Nop; t[23] = Nop; t[24] = IsSameObject;
  t[25] = RetArg1; t[26] = Ret0; t[27] = AllocObject; t[28] = NewObject; t[29] = NewObjectV; t[30] = NewObjectA;
  t[31] = GetObjectClass; t[32] = RetTrue; t[33] = GetMethodID;

  void *calls[10][3] = {
    {CallObjectMethod, CallObjectMethodV, CallObjectMethodA}, {CallBooleanMethod, CallBooleanMethodV, CallBooleanMethodA},
    {CallByteMethod, CallByteMethodV, CallByteMethodA}, {CallCharMethod, CallCharMethodV, CallCharMethodA},
    {CallShortMethod, CallShortMethodV, CallShortMethodA}, {CallIntMethod, CallIntMethodV, CallIntMethodA},
    {CallLongMethod, CallLongMethodV, CallLongMethodA}, {CallFloatMethod, CallFloatMethodV, CallFloatMethodA},
    {CallDoubleMethod, CallDoubleMethodV, CallDoubleMethodA}, {CallVoidMethod, CallVoidMethodV, CallVoidMethodA},
  };
  void *nvcalls[10][3] = {
    {CallNVObjectMethod, CallNVObjectMethodV, CallNVObjectMethodA}, {CallNVBooleanMethod, CallNVBooleanMethodV, CallNVBooleanMethodA},
    {CallNVByteMethod, CallNVByteMethodV, CallNVByteMethodA}, {CallNVCharMethod, CallNVCharMethodV, CallNVCharMethodA},
    {CallNVShortMethod, CallNVShortMethodV, CallNVShortMethodA}, {CallNVIntMethod, CallNVIntMethodV, CallNVIntMethodA},
    {CallNVLongMethod, CallNVLongMethodV, CallNVLongMethodA}, {CallNVFloatMethod, CallNVFloatMethodV, CallNVFloatMethodA},
    {CallNVDoubleMethod, CallNVDoubleMethodV, CallNVDoubleMethodA}, {CallNVVoidMethod, CallNVVoidMethodV, CallNVVoidMethodA},
  };
  for (int k = 0; k < 10; k++)
    for (int j = 0; j < 3; j++) {
      t[34 + 3 * k + j] = calls[k][j];      /* Call<T>Method        */
      t[64 + 3 * k + j] = nvcalls[k][j];    /* CallNonvirtual<T>    */
      t[114 + 3 * k + j] = calls[k][j];     /* CallStatic<T>Method  */
    }

  t[94] = GetFieldID; t[144] = GetStaticFieldID;
  /* Get<T>Field: Object, Boolean, Byte, Char, Short, Int, Long, Float, Double */
  void *getf[9] = {GetObjectField, GetIntField, GetIntField, GetIntField, GetIntField, GetIntField, GetIntField, GetFloatField, GetDoubleField};
  for (int k = 0; k < 9; k++) { t[95 + k] = getf[k]; t[145 + k] = getf[k]; t[104 + k] = Nop; t[154 + k] = Nop; }
  t[113] = GetStaticMethodID;

  t[163] = NewString; t[164] = GetStringLength; t[165] = GetStringChars; t[166] = ReleaseStringChars;
  t[167] = NewStringUTF; t[168] = GetStringUTFLength; t[169] = GetStringUTFChars; t[170] = Nop;
  t[171] = GetArrayLength; t[172] = NewObjectArray; t[173] = GetObjectArrayElement; t[174] = SetObjectArrayElement;
  void *newarr[8] = {NewBooleanArray, NewByteArray, NewCharArray, NewShortArray, NewIntArray, NewLongArray, NewFloatArray, NewDoubleArray};
  for (int k = 0; k < 8; k++) {
    t[175 + k] = newarr[k];
    t[183 + k] = GetArrayElements;
    t[191 + k] = ReleaseArrayElements;
    t[199 + k] = GetArrayRegion;
    t[207 + k] = SetArrayRegion;
  }
  t[215] = RegisterNatives; t[216] = Ret0; t[217] = Ret0; t[218] = Ret0; t[219] = GetJavaVM;
  t[220] = GetStringRegion; t[221] = GetStringUTFRegion; t[222] = GetPrimitiveArrayCritical; t[223] = ReleaseArrayElements;
  t[224] = GetStringChars; t[225] = ReleaseStringChars; t[226] = RetArg1; t[227] = Nop; t[228] = Ret0;
  t[229] = AllocObject; t[230] = RetNull; t[231] = Ret0; t[232] = Ret0;

  g_vm_table[3] = vm_ok;       /* DestroyJavaVM */
  g_vm_table[4] = vm_attach;   /* AttachCurrentThread */
  g_vm_table[5] = vm_ok;       /* DetachCurrentThread */
  g_vm_table[6] = vm_getenv;   /* GetEnv */
  g_vm_table[7] = vm_attach;   /* AttachCurrentThreadAsDaemon */
  g_vm = &g_vm_ptr;

  /* persistent device id */
  prefs_load();
  const char *id = pref_get("__gdloader_udid");
  if (id) snprintf(g_udid, sizeof(g_udid), "%s", id);
  else {
    u64 r[2];
    randomGet(r, sizeof(r));
    snprintf(g_udid, sizeof(g_udid), "%016llx%016llx", (unsigned long long)r[0], (unsigned long long)r[1]);
    pref_set('S', "__gdloader_udid", g_udid, 1);
  }
  return g_vm;
}
