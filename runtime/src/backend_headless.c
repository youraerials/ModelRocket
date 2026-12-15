// Headless backend: no display server. Frames tick at 60 Hz, scripted input is
// injected at given times, and the canvas is written to a PNG. This is how the
// framework and apps are tested on any machine, including macOS.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"

#define MAX_EVENTS 256
static struct ev {
    int at;
    char type[16];
    char arg[512];
    bool done;
} events[MAX_EVENTS];
static int event_count;
static int64_t start_ms, last_frame_ms;

static void parse_events(const char *script) {
    char *copy = strdup(script), *save = NULL;
    for (char *tok = strtok_r(copy, ";", &save); tok && event_count < MAX_EVENTS; tok = strtok_r(NULL, ";", &save)) {
        struct ev *e = &events[event_count];
        char *c1 = strchr(tok, ':');
        if (!c1) continue;
        *c1 = 0;
        e->at = atoi(tok);
        char *c2 = strchr(c1 + 1, ':');
        if (c2) { *c2 = 0; snprintf(e->arg, sizeof(e->arg), "%s", c2 + 1); }
        snprintf(e->type, sizeof(e->type), "%s", c1 + 1);
        event_count++;
    }
    free(copy);
}

static void write_png(const char *path) {
    cairo_surface_flush(RT.canvas);
    if (cairo_surface_write_to_png(RT.canvas, path) != CAIRO_STATUS_SUCCESS)
        fprintf(stderr, "rocketjs: cannot write %s\n", path);
}

static void run_event(struct ev *e) {
    double x = 0, y = 0, z = 0;
    if (!strcmp(e->type, "down") || !strcmp(e->type, "up") || !strcmp(e->type, "move")) {
        sscanf(e->arg, "%lf,%lf", &x, &y);
        int phase = !strcmp(e->type, "down") ? 0 : !strcmp(e->type, "move") ? 1 : 2;
        rt_emit_nums("pointer", 4, phase, x, y, 1);
    } else if (!strcmp(e->type, "scroll")) {
        sscanf(e->arg, "%lf,%lf,%lf", &x, &y, &z);
        rt_emit_nums("scroll", 4, x, y, 0, z);
    } else if (!strcmp(e->type, "key")) {
        // "Name" or "Name+mods" where mods is the bitmask (1 shift, 2 ctrl, 4 alt, 8 super)
        char name[64];
        int mods = 0;
        char *plus = strrchr(e->arg, '+');
        if (plus && plus != e->arg) { mods = atoi(plus + 1); *plus = 0; }
        snprintf(name, sizeof(name), "%s", e->arg);
        JSValue v[4] = { JS_NewInt32(RT.ctx, 1), JS_NewString(RT.ctx, name), JS_NewInt32(RT.ctx, mods), JS_NewString(RT.ctx, "") };
        rt_emit("key", 4, v);
    } else if (!strcmp(e->type, "text")) {
        JSValue v[4] = { JS_NewInt32(RT.ctx, 1), JS_NewString(RT.ctx, ""), JS_NewInt32(RT.ctx, 0), JS_NewString(RT.ctx, e->arg) };
        rt_emit("key", 4, v);
    } else if (!strcmp(e->type, "shot")) {
        write_png(e->arg);
    } else if (!strcmp(e->type, "resize")) {
        sscanf(e->arg, "%lf,%lf", &x, &y);
        rt_resize_canvas((int)x, (int)y, 1);
        rt_emit_nums("resize", 2, x, y, 0, 0);
    }
}

static int h_init(void) {
    start_ms = rt_now_ms();
    if (HEADLESS.events) parse_events(HEADLESS.events);
    rt_resize_canvas(HEADLESS.width, HEADLESS.height, 1);
    rt_emit_nums("resize", 2, RT.width, RT.height, 0, 0);
    return 0;
}

static int h_next_timeout(void) {
    return 8;
}

static void h_tick(void) {
    int64_t now = rt_now_ms();
    int elapsed = (int)(now - start_ms);
    for (int i = 0; i < event_count; i++) {
        if (events[i].done || events[i].at > elapsed) continue;
        events[i].done = true;
        run_event(&events[i]);
    }
    if (RT.want_frame && now - last_frame_ms >= 16) {
        RT.want_frame = false;
        last_frame_ms = now;
        rt_emit_nums("frame", 1, (double)now, 0, 0, 0);
    }
    RT.dirty = false;
    if (elapsed >= HEADLESS.duration_ms) RT.running = false;
}

static void h_shutdown(void) {
    if (HEADLESS.out) write_png(HEADLESS.out);
}

const struct backend backend_headless = {
    .name = "headless",
    .init = h_init,
    .next_timeout = h_next_timeout,
    .tick = h_tick,
    .shutdown = h_shutdown,
};
