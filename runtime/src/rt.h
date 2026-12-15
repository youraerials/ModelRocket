// rocketjs - the ModelRocket app host.
//
// One process is one app and one surface. The app is a plain JavaScript file
// run by QuickJS; it draws into a canvas through Rocket.display.* (the same
// immediate-mode calls the Oriel firmware exposes as Oriel.display.*) and
// receives input as events. A backend puts the canvas on screen: Wayland on
// the real system, a PNG writer for tests.
#ifndef ROCKET_RT_H
#define ROCKET_RT_H

#include <stdbool.h>
#include <stdint.h>
#include <cairo.h>
#include "quickjs.h"

enum win_kind { WIN_WINDOW, WIN_PANEL, WIN_OVERLAY, WIN_BACKGROUND };
enum win_edge { EDGE_TOP, EDGE_BOTTOM, EDGE_LEFT, EDGE_RIGHT };

struct win_config {
    enum win_kind kind;
    enum win_edge edge;      // panel: which screen edge
    int size;                // panel: thickness in px
    int width, height;       // window: initial size. overlay: 0 = fill the output
    bool exclusive;          // panel: reserve the space so windows avoid it
    bool keyboard;           // layer surfaces: take keyboard focus
    char title[128];
    char app_id[128];
};

struct backend {
    const char *name;
    int (*init)(void);                 // create the surface; called after the app script has run
    int (*fd)(void);                   // fd to poll, or -1
    void (*prepare)(void);             // before poll (flush)
    void (*dispatch)(short revents);   // after poll
    int (*next_timeout)(void);         // ms until the backend wants waking, -1 = none
    void (*tick)(void);                // once per loop turn: present, emit frames, key repeat
    void (*set_title)(const char *t);
    void (*toplevel_action)(uint32_t id, const char *action);
    JSValue (*toplevels)(JSContext *ctx);
    void (*shutdown)(void);
};

struct rt {
    JSRuntime *jrt;
    JSContext *ctx;
    const struct backend *be;
    struct win_config cfg;

    cairo_surface_t *canvas;   // what the app draws into (ARGB32, device pixels)
    cairo_t *cr;
    int width, height;         // logical size
    int scale;                 // integer output scale

    bool dirty;                // canvas changed since the last present
    bool want_frame;           // app asked for a "frame" event
    bool running;
    int exit_code;
};

extern struct rt RT;
extern const struct backend backend_headless;
#ifdef HAVE_WAYLAND
extern const struct backend backend_wayland;
#endif

// main.c
int64_t rt_now_ms(void);
void rt_resize_canvas(int w, int h, int scale);
void rt_emit(const char *type, int argc, JSValue *argv);   // takes ownership of argv values
void rt_emit_nums(const char *type, int n, double a, double b, double c, double d);
void rt_report_exception(void);
void rt_run_jobs(void);

// js_display.c
void js_display_init(JSContext *ctx, JSValue rocket);

// js_sys.c
void js_sys_init(JSContext *ctx, JSValue rocket);
int sys_poll_fds(void *pollfds, int max);     // struct pollfd *
void sys_dispatch_fds(void *pollfds, int n);
int sys_next_timeout(void);
void sys_fire_timers(void);
void sys_reap(void);
bool sys_has_work(void);

// headless options, set from argv
struct headless_opts {
    int width, height;
    int duration_ms;
    const char *out;
    const char *events;
};
extern struct headless_opts HEADLESS;

#endif
