#pragma once
#include <switch.h>
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

#define LOADER_VERSION "0.6.9"
#define GD_PACKAGE "com.robtopx.geometryjump"

extern char g_base_dir[256];   /* e.g. "/switch/gdash" (no "sdmc:" prefix) */
extern char g_save_dir[300];   /* GD's writable dir: g_base_dir + "/save", or the profile's own save dir */
extern char g_profile_dir[300]; /* where this Switch profile's prefs.txt lives */
extern volatile int g_terminate_req; /* GD's own Quit button (Cocos2dxHelper.terminateProcess) */
extern FILE *g_log;

void log_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void log_vprintf(const char *fmt, va_list ap);
void fatal_error(const char *fmt, ...) __attribute__((format(printf, 1, 2), noreturn));
uint64_t now_ms(void);
uint64_t now_ns(void);

/* imports.c */
void *imports_lookup(const char *name);
void imports_init(void);
void bionic_tls_setup(void);
void threads_foreach(void (*cb)(Handle h, const char *what));
void threads_wait_saves(uint64_t max_ms);

/* audio.c */
int audio_setup_fmod(void *sys, void *reg_output, void *set_by_plugin);

/* net.c */
extern int g_net_ok;
extern volatile int g_restart_req;
extern volatile int g_geode_safe;    /* start Geode with --geode:safe-mode (no mods) */
void geode_guard_crash(void);        /* a crash/abort: next boot with Geode uses safe mode */   /* Geode's restartGame: relaunch the loader */
void net_init(void);
void *net_lookup(const char *name);
int net_fake_fd(int fd);
ssize_t net_fake_read(int fd, void *buf, size_t n);
ssize_t net_fake_write(int fd, const void *buf, size_t n);
int net_fake_close(int fd);
int net_fcntl(int fd, int cmd, long arg);
int net_ioctl(int fd, unsigned long req, void *arg);

/* jni.c */
typedef void *jobject;
void *jni_init(void);          /* returns JavaVM* */
void *jni_env(void);           /* returns JNIEnv* */
jobject jni_new_string(const char *s);
jobject jni_new_int_array(int n, const int32_t *data);
jobject jni_new_float_array(int n, const float *data);
void jni_free(jobject o);
const char *jni_str(jobject o);
extern volatile int g_ime_req;
int gdloader_poll_quit(void);
int gdloader_level_input(void);
void gdloader_rumble(int player, float amp, int ms);
void prefs_load(void);

/* cursor.c / main.c */
void cursor_draw(float x, float y);
void gdloader_game_state(int in_level, int overlay, int two_player, int platformer);
