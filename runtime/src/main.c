// rocketjs main: JS setup, the Rocket.window API, and the event loop.
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "rt.h"

struct rt RT;
struct headless_opts HEADLESS = { 1280, 800, 500, NULL, NULL };

void js_display_reset(void);

int64_t rt_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void rt_report_exception(void) {
    JSValue exc = JS_GetException(RT.ctx);
    const char *msg = JS_ToCString(RT.ctx, exc);
    fprintf(stderr, "[error] %s\n", msg ? msg : "(exception)");
    if (msg) JS_FreeCString(RT.ctx, msg);
    JSValue stack = JS_GetPropertyStr(RT.ctx, exc, "stack");
    if (JS_IsString(stack)) {
        const char *s = JS_ToCString(RT.ctx, stack);
        if (s) { fprintf(stderr, "%s\n", s); JS_FreeCString(RT.ctx, s); }
    }
    JS_FreeValue(RT.ctx, stack);
    JS_FreeValue(RT.ctx, exc);
    fflush(stderr);
}

void rt_run_jobs(void) {
    JSContext *c;
    for (;;) {
        int r = JS_ExecutePendingJob(RT.jrt, &c);
        if (r == 0) break;
        if (r < 0) rt_report_exception();
    }
}

// Replace the canvas. The old contents are not kept: a "resize" event follows
// and the app redraws.
void rt_resize_canvas(int w, int h, int scale) {
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (scale < 1) scale = 1;
    if (RT.canvas && w == RT.width && h == RT.height && scale == RT.scale) return;
    if (RT.cr) cairo_destroy(RT.cr);
    if (RT.canvas) cairo_surface_destroy(RT.canvas);
    RT.width = w;
    RT.height = h;
    RT.scale = scale;
    RT.canvas = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w * scale, h * scale);
    RT.cr = cairo_create(RT.canvas);
    cairo_scale(RT.cr, scale, scale);
    js_display_reset();
}

// Deliver an event to the app: globalThis.__rocketEvent(type, ...args)
void rt_emit(const char *type, int argc, JSValue *argv) {
    JSValue global = JS_GetGlobalObject(RT.ctx);
    JSValue fn = JS_GetPropertyStr(RT.ctx, global, "__rocketEvent");
    JSValue args[8];
    int n = 0;
    args[n++] = JS_NewString(RT.ctx, type);
    for (int i = 0; i < argc && n < 8; i++) args[n++] = argv[i];
    if (JS_IsFunction(RT.ctx, fn)) {
        JSValue r = JS_Call(RT.ctx, fn, JS_UNDEFINED, n, args);
        if (JS_IsException(r)) rt_report_exception();
        JS_FreeValue(RT.ctx, r);
    }
    for (int i = 0; i < n; i++) JS_FreeValue(RT.ctx, args[i]);
    JS_FreeValue(RT.ctx, fn);
    JS_FreeValue(RT.ctx, global);
    rt_run_jobs();
}

void rt_emit_nums(const char *type, int n, double a, double b, double c, double d) {
    JSValue v[4] = { JS_NewFloat64(RT.ctx, a), JS_NewFloat64(RT.ctx, b), JS_NewFloat64(RT.ctx, c), JS_NewFloat64(RT.ctx, d) };
    for (int i = n; i < 4; i++) JS_FreeValue(RT.ctx, v[i]);
    rt_emit(type, n, v);
}

// ----- Rocket.window -----

static void get_str(JSContext *ctx, JSValueConst obj, const char *key, char *out, size_t cap) {
    JSValue v = JS_GetPropertyStr(ctx, obj, key);
    if (JS_IsString(v)) {
        const char *s = JS_ToCString(ctx, v);
        if (s) { snprintf(out, cap, "%s", s); JS_FreeCString(ctx, s); }
    }
    JS_FreeValue(ctx, v);
}

static void get_int(JSContext *ctx, JSValueConst obj, const char *key, int *out) {
    JSValue v = JS_GetPropertyStr(ctx, obj, key);
    if (JS_IsNumber(v)) { int32_t n; if (!JS_ToInt32(ctx, &n, v)) *out = n; }
    JS_FreeValue(ctx, v);
}

static void get_bool(JSContext *ctx, JSValueConst obj, const char *key, bool *out) {
    JSValue v = JS_GetPropertyStr(ctx, obj, key);
    if (JS_IsBool(v)) *out = JS_ToBool(ctx, v) > 0;
    JS_FreeValue(ctx, v);
}

// configure({ kind, edge, size, width, height, exclusive, keyboard, title, appId })
// Takes effect when the surface is created, which is after the app's top-level
// code has run; later calls only change the title.
static JSValue w_configure(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1 || !JS_IsObject(argv[0])) return JS_UNDEFINED;
    char kind[32] = "", edge[32] = "";
    get_str(ctx, argv[0], "kind", kind, sizeof(kind));
    get_str(ctx, argv[0], "edge", edge, sizeof(edge));
    if (!strcmp(kind, "panel")) RT.cfg.kind = WIN_PANEL;
    else if (!strcmp(kind, "overlay")) RT.cfg.kind = WIN_OVERLAY;
    else if (!strcmp(kind, "background")) RT.cfg.kind = WIN_BACKGROUND;
    else if (!strcmp(kind, "window")) RT.cfg.kind = WIN_WINDOW;
    if (!strcmp(edge, "top")) RT.cfg.edge = EDGE_TOP;
    else if (!strcmp(edge, "bottom")) RT.cfg.edge = EDGE_BOTTOM;
    else if (!strcmp(edge, "left")) RT.cfg.edge = EDGE_LEFT;
    else if (!strcmp(edge, "right")) RT.cfg.edge = EDGE_RIGHT;
    get_int(ctx, argv[0], "size", &RT.cfg.size);
    get_int(ctx, argv[0], "width", &RT.cfg.width);
    get_int(ctx, argv[0], "height", &RT.cfg.height);
    get_bool(ctx, argv[0], "exclusive", &RT.cfg.exclusive);
    get_bool(ctx, argv[0], "keyboard", &RT.cfg.keyboard);
    get_str(ctx, argv[0], "title", RT.cfg.title, sizeof(RT.cfg.title));
    get_str(ctx, argv[0], "appId", RT.cfg.app_id, sizeof(RT.cfg.app_id));
    if (RT.be && RT.be->set_title && RT.canvas) RT.be->set_title(RT.cfg.title);
    return JS_UNDEFINED;
}

static JSValue w_request_frame(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    RT.want_frame = true;
    return JS_UNDEFINED;
}

static JSValue w_close(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    RT.running = false;
    return JS_UNDEFINED;
}

static JSValue w_get_width(JSContext *ctx, JSValueConst this_val) { return JS_NewInt32(ctx, RT.width); }
static JSValue w_get_height(JSContext *ctx, JSValueConst this_val) { return JS_NewInt32(ctx, RT.height); }

static JSValue t_list(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (RT.be && RT.be->toplevels) return RT.be->toplevels(ctx);
    return JS_NewArray(ctx);
}

// toplevels.action(id, "activate" | "close" | "minimize" | "unminimize")
static JSValue t_action(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    uint32_t id = 0;
    if (argc < 2 || JS_ToUint32(ctx, &id, argv[0])) return JS_UNDEFINED;
    const char *a = JS_ToCString(ctx, argv[1]);
    if (a && RT.be && RT.be->toplevel_action) RT.be->toplevel_action(id, a);
    if (a) JS_FreeCString(ctx, a);
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry window_funcs[] = {
    JS_CFUNC_DEF("configure", 1, w_configure),
    JS_CFUNC_DEF("requestFrame", 0, w_request_frame),
    JS_CFUNC_DEF("close", 0, w_close),
    JS_CGETSET_DEF("width", w_get_width, NULL),
    JS_CGETSET_DEF("height", w_get_height, NULL),
};
static const JSCFunctionListEntry toplevel_funcs[] = {
    JS_CFUNC_DEF("list", 0, t_list),
    JS_CFUNC_DEF("action", 2, t_action),
};

// Rocket.load(path): run another script in the global scope (libraries)
static char lib_dir[1024];
static char app_dir[1024];

static int eval_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc(len + 1);
    if (fread(buf, 1, len, f) != (size_t)len) { fclose(f); free(buf); return -1; }
    buf[len] = 0;
    fclose(f);
    JSValue r = JS_Eval(RT.ctx, buf, len, path, JS_EVAL_TYPE_GLOBAL);
    free(buf);
    int rc = 0;
    if (JS_IsException(r)) { rt_report_exception(); rc = -2; }
    JS_FreeValue(RT.ctx, r);
    rt_run_jobs();
    return rc;
}

// A bare name is looked for beside the app first, then in the library directory
static JSValue r_load(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *name = argc > 0 ? JS_ToCString(ctx, argv[0]) : NULL;
    if (!name) return JS_FALSE;
    char path[2100];
    int rc = -1;
    if (name[0] == '/') {
        rc = eval_file(name);
    } else {
        snprintf(path, sizeof(path), "%s/%s", app_dir, name);
        rc = eval_file(path);
        if (rc == -1) {
            snprintf(path, sizeof(path), "%s/%s", lib_dir, name);
            rc = eval_file(path);
        }
    }
    if (rc == -1) fprintf(stderr, "[error] Rocket.load: cannot find %s\n", name);
    JS_FreeCString(ctx, name);
    return JS_NewBool(ctx, rc == 0);
}

static void promise_rejection(JSContext *ctx, JSValueConst promise, JSValueConst reason, bool is_handled, void *opaque) {
    if (is_handled) return;
    const char *s = JS_ToCString(ctx, reason);
    fprintf(stderr, "[error] unhandled promise rejection: %s\n", s ? s : "?");
    if (s) JS_FreeCString(ctx, s);
}

static void usage(void) {
    fprintf(stderr,
        "usage: rocketjs [options] app.js [app args]\n"
        "  --lib DIR           library directory (default $ROCKET_LIB or /usr/share/rocket/lib)\n"
        "  --headless WxH      render off screen instead of opening a Wayland surface\n"
        "  --out FILE.png      headless: write the canvas here on exit\n"
        "  --duration MS       headless: run this long (default 500)\n"
        "  --events SCRIPT     headless: 'ms:down:x,y;ms:up:x,y;ms:move:x,y;ms:scroll:x,y,dy;\n"
        "                      ms:key:Name;ms:text:chars;ms:shot:file.png'\n");
}

int main(int argc, char **argv) {
    const char *app = NULL;
    bool headless = false;
    const char *env_lib = getenv("ROCKET_LIB");
    snprintf(lib_dir, sizeof(lib_dir), "%s", env_lib ? env_lib : "/usr/share/rocket/lib");
    int app_arg0 = argc;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--lib") && i + 1 < argc) snprintf(lib_dir, sizeof(lib_dir), "%s", argv[++i]);
        else if (!strcmp(argv[i], "--headless") && i + 1 < argc) {
            headless = true;
            if (sscanf(argv[++i], "%dx%d", &HEADLESS.width, &HEADLESS.height) != 2) { usage(); return 2; }
        }
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) HEADLESS.out = argv[++i];
        else if (!strcmp(argv[i], "--duration") && i + 1 < argc) HEADLESS.duration_ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--events") && i + 1 < argc) HEADLESS.events = argv[++i];
        else if (argv[i][0] == '-') { usage(); return 2; }
        else { app = argv[i]; app_arg0 = i + 1; break; }
    }
    if (!app) { usage(); return 2; }

    snprintf(app_dir, sizeof(app_dir), "%s", app);
    char *slash = strrchr(app_dir, '/');
    if (slash) *slash = 0; else snprintf(app_dir, sizeof(app_dir), ".");

#ifdef HAVE_WAYLAND
    RT.be = headless ? &backend_headless : &backend_wayland;
#else
    RT.be = &backend_headless;
    (void)headless;
#endif

    RT.cfg.kind = WIN_WINDOW;
    RT.cfg.edge = EDGE_BOTTOM;
    RT.cfg.size = 44;
    RT.cfg.width = 960;
    RT.cfg.height = 640;
    RT.cfg.exclusive = true;
    snprintf(RT.cfg.title, sizeof(RT.cfg.title), "Rocket");
    snprintf(RT.cfg.app_id, sizeof(RT.cfg.app_id), "rocket.app");
    RT.running = true;

    RT.jrt = JS_NewRuntime();
    RT.ctx = JS_NewContext(RT.jrt);
    JS_SetHostPromiseRejectionTracker(RT.jrt, promise_rejection, NULL);

    // A canvas exists from the start so top-level code can measure text
    rt_resize_canvas(RT.be == &backend_headless ? HEADLESS.width : RT.cfg.width,
                     RT.be == &backend_headless ? HEADLESS.height : RT.cfg.height, 1);

    JSValue global = JS_GetGlobalObject(RT.ctx);
    JSValue rocket = JS_NewObject(RT.ctx);
    js_display_init(RT.ctx, rocket);
    js_sys_init(RT.ctx, rocket);
    JSValue win = JS_NewObject(RT.ctx);
    JS_SetPropertyFunctionList(RT.ctx, win, window_funcs, sizeof(window_funcs) / sizeof(window_funcs[0]));
    JS_SetPropertyStr(RT.ctx, rocket, "window", win);
    JSValue tl = JS_NewObject(RT.ctx);
    JS_SetPropertyFunctionList(RT.ctx, tl, toplevel_funcs, sizeof(toplevel_funcs) / sizeof(toplevel_funcs[0]));
    JS_SetPropertyStr(RT.ctx, rocket, "toplevels", tl);
    JS_SetPropertyStr(RT.ctx, rocket, "load", JS_NewCFunction(RT.ctx, r_load, "load", 1));
    JS_SetPropertyStr(RT.ctx, rocket, "backend", JS_NewString(RT.ctx, RT.be->name));
    JSValue args = JS_NewArray(RT.ctx);
    for (int i = app_arg0; i < argc; i++) JS_SetPropertyUint32(RT.ctx, args, i - app_arg0, JS_NewString(RT.ctx, argv[i]));
    JS_SetPropertyStr(RT.ctx, rocket, "args", args);
    JS_SetPropertyStr(RT.ctx, global, "Rocket", rocket);
    JS_FreeValue(RT.ctx, global);

    // The framework is loaded for every app, as the firmware does on the device
    char fw[1100];
    snprintf(fw, sizeof(fw), "%s/ui_framework.js", lib_dir);
    if (eval_file(fw) == -1) fprintf(stderr, "[warn] no framework at %s\n", fw);

    int rc = eval_file(app);
    if (rc == -1) { fprintf(stderr, "rocketjs: cannot read %s\n", app); return 1; }
    if (rc == -2) return 1;

    if (RT.be->init() != 0) {
        fprintf(stderr, "rocketjs: %s backend failed to start\n", RT.be->name);
        return 1;
    }

    struct pollfd fds[1 + 128];
    while (RT.running) {
        if (RT.be->prepare) RT.be->prepare();
        int n = 0;
        int befd = RT.be->fd ? RT.be->fd() : -1;
        if (befd >= 0) { fds[0].fd = befd; fds[0].events = POLLIN; fds[0].revents = 0; n = 1; }
        int np = sys_poll_fds(fds + n, 128);

        int timeout = sys_next_timeout();
        int bt = RT.be->next_timeout ? RT.be->next_timeout() : -1;
        if (bt >= 0 && (timeout < 0 || bt < timeout)) timeout = bt;
        if (np > 0 && (timeout < 0 || timeout > 250)) timeout = 250;   // notice exited children without SIGCHLD plumbing

        int r = poll(fds, n + np, timeout);
        if (r < 0 && errno != EINTR) break;
        if (RT.be->dispatch) RT.be->dispatch(n && r > 0 ? fds[0].revents : 0);
        if (r > 0) sys_dispatch_fds(fds + n, np);
        sys_reap();
        sys_fire_timers();
        if (RT.be->tick) RT.be->tick();
    }

    if (RT.be->shutdown) RT.be->shutdown();
    return RT.exit_code;
}
