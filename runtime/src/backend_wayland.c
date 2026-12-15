// Wayland backend. An app's surface is one of:
//   window      xdg-toplevel; the compositor draws the title bar (xdg-decoration)
//   panel       layer-shell surface docked to a screen edge, reserving its space
//   overlay     layer-shell surface above everything (launcher), optionally fullscreen
//   background  layer-shell surface behind everything (wallpaper)
// The canvas is copied into a wl_shm buffer on each present. The shell also
// learns about other apps' windows through wlr-foreign-toplevel-management.
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "rt.h"
#include "xdg-shell-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "cursor-shape-v1-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"

#define BTN_LEFT 0x110

struct shm_buffer {
    struct wl_buffer *buf;
    void *data;
    size_t size;
    int w, h;
    bool busy;
};

struct toplevel {
    struct toplevel *next;
    struct zwlr_foreign_toplevel_handle_v1 *handle;
    uint32_t id;
    char title[256];
    char app_id[128];
    bool active, minimized;
};

static struct {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct wl_output *output;
    struct xdg_wm_base *wm_base;
    struct zxdg_decoration_manager_v1 *deco_mgr;
    struct zwlr_layer_shell_v1 *layer_shell;
    struct wp_cursor_shape_manager_v1 *cursor_mgr;
    struct zwlr_foreign_toplevel_manager_v1 *toplevel_mgr;

    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *xdg_toplevel;
    struct zwlr_layer_surface_v1 *layer_surface;
    struct wl_callback *frame_cb;
    bool configured;
    int pending_w, pending_h;
    int output_scale;
    uint32_t compositor_version;

    struct shm_buffer buffers[3];

    struct wl_pointer *pointer;
    struct wp_cursor_shape_device_v1 *cursor_dev;
    struct wl_keyboard *keyboard;
    struct wl_touch *touch;
    double px, py;
    bool pointer_down;
    double axis_x, axis_y;
    uint32_t axis_source;
    int32_t touch_id;

    struct xkb_context *xkb;
    struct xkb_keymap *keymap;
    struct xkb_state *xkb_state;
    int repeat_rate, repeat_delay;
    uint32_t repeat_key;       // xkb keycode, 0 = none
    int64_t repeat_at;

    struct toplevel *toplevels;
    uint32_t next_toplevel_id;
    bool toplevels_changed;
} W = { .output_scale = 1, .repeat_rate = 25, .repeat_delay = 400, .touch_id = -1, .next_toplevel_id = 1 };

// ----- buffers -----

static void buffer_release(void *data, struct wl_buffer *b) {
    ((struct shm_buffer *)data)->busy = false;
}
static const struct wl_buffer_listener buffer_listener = { buffer_release };

static void buffer_destroy(struct shm_buffer *b) {
    if (b->buf) wl_buffer_destroy(b->buf);
    if (b->data) munmap(b->data, b->size);
    memset(b, 0, sizeof(*b));
}

static struct shm_buffer *buffer_get(int w, int h) {
    struct shm_buffer *b = NULL;
    for (int i = 0; i < 3; i++) if (!W.buffers[i].busy) { b = &W.buffers[i]; break; }
    if (!b) return NULL;
    if (b->buf && b->w == w && b->h == h) return b;
    buffer_destroy(b);
    size_t size = (size_t)w * h * 4;
    int fd = memfd_create("rocket-shm", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)size) < 0) { if (fd >= 0) close(fd); return NULL; }
    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) { close(fd); return NULL; }
    struct wl_shm_pool *pool = wl_shm_create_pool(W.shm, fd, (int32_t)size);
    b->buf = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_buffer_add_listener(b->buf, &buffer_listener, b);
    b->data = data;
    b->size = size;
    b->w = w;
    b->h = h;
    return b;
}

static void frame_done(void *data, struct wl_callback *cb, uint32_t time) {
    wl_callback_destroy(cb);
    W.frame_cb = NULL;
}
static const struct wl_callback_listener frame_listener = { frame_done };

static void present(void) {
    int w = cairo_image_surface_get_width(RT.canvas), h = cairo_image_surface_get_height(RT.canvas);
    struct shm_buffer *b = buffer_get(w, h);
    if (!b) return;   // all buffers still held by the compositor; try again next turn
    cairo_surface_flush(RT.canvas);
    int stride = cairo_image_surface_get_stride(RT.canvas);
    unsigned char *src = cairo_image_surface_get_data(RT.canvas);
    if (stride == w * 4) memcpy(b->data, src, b->size);
    else for (int y = 0; y < h; y++) memcpy((char *)b->data + (size_t)y * w * 4, src + (size_t)y * stride, (size_t)w * 4);
    b->busy = true;
    wl_surface_set_buffer_scale(W.surface, RT.scale);
    wl_surface_attach(W.surface, b->buf, 0, 0);
    if (W.compositor_version >= 4) wl_surface_damage_buffer(W.surface, 0, 0, w, h);
    else wl_surface_damage(W.surface, 0, 0, RT.width, RT.height);
    W.frame_cb = wl_surface_frame(W.surface);
    wl_callback_add_listener(W.frame_cb, &frame_listener, NULL);
    wl_surface_commit(W.surface);
    RT.dirty = false;
}

static void apply_size(int w, int h) {
    if (w <= 0) w = RT.cfg.width > 0 ? RT.cfg.width : 960;
    if (h <= 0) h = RT.cfg.height > 0 ? RT.cfg.height : 640;
    bool changed = w != RT.width || h != RT.height || W.output_scale != RT.scale || !W.configured;
    W.configured = true;
    if (!changed) return;
    rt_resize_canvas(w, h, W.output_scale);
    rt_emit_nums("resize", 2, w, h, 0, 0);
    RT.want_frame = true;
}

// ----- xdg-shell -----

static void wm_ping(void *data, struct xdg_wm_base *b, uint32_t serial) { xdg_wm_base_pong(b, serial); }
static const struct xdg_wm_base_listener wm_listener = { wm_ping };

static void xdg_surface_configure(void *data, struct xdg_surface *s, uint32_t serial) {
    xdg_surface_ack_configure(s, serial);
    apply_size(W.pending_w, W.pending_h);
}
static const struct xdg_surface_listener xdg_surface_listener = { xdg_surface_configure };

static void toplevel_configure(void *data, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *states) {
    // 0 means "you choose": keep the current size once there is one
    W.pending_w = w > 0 ? w : (W.configured ? RT.width : 0);
    W.pending_h = h > 0 ? h : (W.configured ? RT.height : 0);
}
static void toplevel_close(void *data, struct xdg_toplevel *t) { rt_emit("close", 0, NULL); }
static void toplevel_bounds(void *data, struct xdg_toplevel *t, int32_t w, int32_t h) {}
static void toplevel_caps(void *data, struct xdg_toplevel *t, struct wl_array *caps) {}
static const struct xdg_toplevel_listener toplevel_listener = { toplevel_configure, toplevel_close, toplevel_bounds, toplevel_caps };

// ----- layer-shell -----

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *s, uint32_t serial, uint32_t w, uint32_t h) {
    zwlr_layer_surface_v1_ack_configure(s, serial);
    apply_size((int)w, (int)h);
}
static void layer_closed(void *data, struct zwlr_layer_surface_v1 *s) { RT.running = false; }
static const struct zwlr_layer_surface_v1_listener layer_listener = { layer_configure, layer_closed };

// ----- output scale -----

static void out_geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sub, const char *make, const char *model, int32_t tr) {}
static void out_mode(void *d, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t refresh) {}
static void out_done(void *d, struct wl_output *o) {}
static void out_scale(void *d, struct wl_output *o, int32_t factor) {
    const char *force = getenv("ROCKET_SCALE");
    W.output_scale = force ? atoi(force) : factor;
    if (W.output_scale < 1) W.output_scale = 1;
    if (W.configured && W.output_scale != RT.scale) {
        int w = RT.width, h = RT.height;
        W.configured = false;
        apply_size(w, h);
    }
}
static void out_name(void *d, struct wl_output *o, const char *name) {}
static void out_desc(void *d, struct wl_output *o, const char *desc) {}
static const struct wl_output_listener output_listener = { out_geometry, out_mode, out_done, out_scale, out_name, out_desc };

// ----- pointer -----

static void ptr_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
    W.px = wl_fixed_to_double(x);
    W.py = wl_fixed_to_double(y);
    if (W.cursor_dev) wp_cursor_shape_device_v1_set_shape(W.cursor_dev, serial, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
    rt_emit_nums("pointer", 4, 1, W.px, W.py, 0);
}
static void ptr_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
    if (W.pointer_down) { W.pointer_down = false; rt_emit_nums("pointer", 4, 2, -1, -1, 1); }
    rt_emit("leave", 0, NULL);
}
static void ptr_motion(void *d, struct wl_pointer *p, uint32_t time, wl_fixed_t x, wl_fixed_t y) {
    W.px = wl_fixed_to_double(x);
    W.py = wl_fixed_to_double(y);
    rt_emit_nums("pointer", 4, 1, W.px, W.py, 0);
}
static void ptr_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t time, uint32_t button, uint32_t state) {
    if (button != BTN_LEFT) return;
    W.pointer_down = state == WL_POINTER_BUTTON_STATE_PRESSED;
    rt_emit_nums("pointer", 4, W.pointer_down ? 0 : 2, W.px, W.py, 1);
}
static void ptr_axis(void *d, struct wl_pointer *p, uint32_t time, uint32_t axis, wl_fixed_t value) {
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) W.axis_y += wl_fixed_to_double(value);
    else W.axis_x += wl_fixed_to_double(value);
}
static void ptr_frame(void *d, struct wl_pointer *p) {
    if (W.axis_x != 0 || W.axis_y != 0) {
        // A wheel notch arrives as 15 units; make it a useful distance. Touchpads send pixels.
        double k = W.axis_source == WL_POINTER_AXIS_SOURCE_FINGER ? 1.0 : 4.0;
        rt_emit_nums("scroll", 4, W.px, W.py, W.axis_x * k, W.axis_y * k);
        W.axis_x = W.axis_y = 0;
    }
    W.axis_source = WL_POINTER_AXIS_SOURCE_WHEEL;
}
static void ptr_axis_source(void *d, struct wl_pointer *p, uint32_t source) { W.axis_source = source; }
static void ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t time, uint32_t axis) {}
static void ptr_axis_discrete(void *d, struct wl_pointer *p, uint32_t axis, int32_t discrete) {}
static void ptr_axis_value120(void *d, struct wl_pointer *p, uint32_t axis, int32_t v) {}
static void ptr_axis_rel_dir(void *d, struct wl_pointer *p, uint32_t axis, uint32_t dir) {}
static const struct wl_pointer_listener pointer_listener = {
    ptr_enter, ptr_leave, ptr_motion, ptr_button, ptr_axis, ptr_frame,
    ptr_axis_source, ptr_axis_stop, ptr_axis_discrete, ptr_axis_value120, ptr_axis_rel_dir,
};

// ----- touch (first finger acts as the pointer) -----

static void touch_down(void *d, struct wl_touch *t, uint32_t serial, uint32_t time, struct wl_surface *s, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    if (W.touch_id >= 0) return;
    W.touch_id = id;
    W.px = wl_fixed_to_double(x);
    W.py = wl_fixed_to_double(y);
    rt_emit_nums("pointer", 4, 0, W.px, W.py, 1);
}
static void touch_up(void *d, struct wl_touch *t, uint32_t serial, uint32_t time, int32_t id) {
    if (id != W.touch_id) return;
    W.touch_id = -1;
    rt_emit_nums("pointer", 4, 2, W.px, W.py, 1);
    rt_emit("leave", 0, NULL);
}
static void touch_motion(void *d, struct wl_touch *t, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    if (id != W.touch_id) return;
    W.px = wl_fixed_to_double(x);
    W.py = wl_fixed_to_double(y);
    rt_emit_nums("pointer", 4, 1, W.px, W.py, 1);
}
static void touch_frame(void *d, struct wl_touch *t) {}
static void touch_cancel(void *d, struct wl_touch *t) { W.touch_id = -1; }
static void touch_shape(void *d, struct wl_touch *t, int32_t id, wl_fixed_t major, wl_fixed_t minor) {}
static void touch_orientation(void *d, struct wl_touch *t, int32_t id, wl_fixed_t o) {}
static const struct wl_touch_listener touch_listener = { touch_down, touch_up, touch_motion, touch_frame, touch_cancel, touch_shape, touch_orientation };

// ----- keyboard -----

static int current_mods(void) {
    int m = 0;
    if (!W.xkb_state) return 0;
    if (xkb_state_mod_name_is_active(W.xkb_state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0) m |= 1;
    if (xkb_state_mod_name_is_active(W.xkb_state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0) m |= 2;
    if (xkb_state_mod_name_is_active(W.xkb_state, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0) m |= 4;
    if (xkb_state_mod_name_is_active(W.xkb_state, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0) m |= 8;
    return m;
}

// "key" event: (pressed, keysym name, modifier mask, text). Text is the typed
// characters, empty for keys that do not type anything or when Ctrl/Alt/Super is held.
static void emit_key(uint32_t keycode, bool pressed) {
    if (!W.xkb_state) return;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(W.xkb_state, keycode);
    char name[64] = "", text[16] = "";
    xkb_keysym_get_name(sym, name, sizeof(name));
    int mods = current_mods();
    if (pressed && !(mods & (2 | 4 | 8))) {
        xkb_state_key_get_utf8(W.xkb_state, keycode, text, sizeof(text));
        unsigned char c = (unsigned char)text[0];
        if (c < 0x20 || c == 0x7f) text[0] = 0;
    }
    JSValue v[4] = { JS_NewInt32(RT.ctx, pressed), JS_NewString(RT.ctx, name), JS_NewInt32(RT.ctx, mods), JS_NewString(RT.ctx, text) };
    rt_emit("key", 4, v);
}

static void kb_keymap(void *d, struct wl_keyboard *k, uint32_t format, int32_t fd, uint32_t size) {
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
    char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (map == MAP_FAILED) { close(fd); return; }
    struct xkb_keymap *km = xkb_keymap_new_from_buffer(W.xkb, map, size - 1, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, size);
    close(fd);
    if (!km) return;
    if (W.xkb_state) xkb_state_unref(W.xkb_state);
    if (W.keymap) xkb_keymap_unref(W.keymap);
    W.keymap = km;
    W.xkb_state = xkb_state_new(km);
}
static void kb_enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s, struct wl_array *keys) {
    rt_emit_nums("focus", 1, 1, 0, 0, 0);
}
static void kb_leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s) {
    W.repeat_key = 0;
    rt_emit_nums("focus", 1, 0, 0, 0, 0);
}
static void kb_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key, uint32_t state) {
    uint32_t keycode = key + 8;
    bool pressed = state == WL_KEYBOARD_KEY_STATE_PRESSED;
    emit_key(keycode, pressed);
    if (pressed && W.keymap && xkb_keymap_key_repeats(W.keymap, keycode) && W.repeat_rate > 0) {
        W.repeat_key = keycode;
        W.repeat_at = rt_now_ms() + W.repeat_delay;
    } else if (!pressed && keycode == W.repeat_key) {
        W.repeat_key = 0;
    }
}
static void kb_modifiers(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t group) {
    if (W.xkb_state) xkb_state_update_mask(W.xkb_state, dep, lat, lock, 0, 0, group);
}
static void kb_repeat(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay) {
    W.repeat_rate = rate;
    W.repeat_delay = delay;
}
static const struct wl_keyboard_listener keyboard_listener = { kb_keymap, kb_enter, kb_leave, kb_key, kb_modifiers, kb_repeat };

static void seat_caps(void *d, struct wl_seat *seat, uint32_t caps) {
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !W.pointer) {
        W.pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(W.pointer, &pointer_listener, NULL);
        if (W.cursor_mgr) W.cursor_dev = wp_cursor_shape_manager_v1_get_pointer(W.cursor_mgr, W.pointer);
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !W.keyboard) {
        W.keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(W.keyboard, &keyboard_listener, NULL);
    }
    if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !W.touch) {
        W.touch = wl_seat_get_touch(seat);
        wl_touch_add_listener(W.touch, &touch_listener, NULL);
    }
}
static void seat_name(void *d, struct wl_seat *seat, const char *name) {}
static const struct wl_seat_listener seat_listener = { seat_caps, seat_name };

// ----- other apps' windows -----

static void tl_title(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *title) {
    snprintf(((struct toplevel *)d)->title, sizeof(((struct toplevel *)d)->title), "%s", title);
}
static void tl_app_id(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *app_id) {
    snprintf(((struct toplevel *)d)->app_id, sizeof(((struct toplevel *)d)->app_id), "%s", app_id);
}
static void tl_output_enter(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o) {}
static void tl_output_leave(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o) {}
static void tl_state(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_array *state) {
    struct toplevel *t = d;
    t->active = t->minimized = false;
    uint32_t *s;
    wl_array_for_each(s, state) {
        if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED) t->active = true;
        if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED) t->minimized = true;
    }
}
static void tl_done(void *d, struct zwlr_foreign_toplevel_handle_v1 *h) { W.toplevels_changed = true; }
static void tl_closed(void *d, struct zwlr_foreign_toplevel_handle_v1 *h) {
    struct toplevel *t = d;
    for (struct toplevel **p = &W.toplevels; *p; p = &(*p)->next) {
        if (*p == t) { *p = t->next; break; }
    }
    zwlr_foreign_toplevel_handle_v1_destroy(h);
    free(t);
    W.toplevels_changed = true;
}
static void tl_parent(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct zwlr_foreign_toplevel_handle_v1 *parent) {}
static const struct zwlr_foreign_toplevel_handle_v1_listener tl_listener = {
    tl_title, tl_app_id, tl_output_enter, tl_output_leave, tl_state, tl_done, tl_closed, tl_parent,
};

static void mgr_toplevel(void *d, struct zwlr_foreign_toplevel_manager_v1 *m, struct zwlr_foreign_toplevel_handle_v1 *h) {
    struct toplevel *t = calloc(1, sizeof(*t));
    t->handle = h;
    t->id = W.next_toplevel_id++;
    // Appended, so the list stays in the order windows were opened
    struct toplevel **p = &W.toplevels;
    while (*p) p = &(*p)->next;
    *p = t;
    zwlr_foreign_toplevel_handle_v1_add_listener(h, &tl_listener, t);
}
static void mgr_finished(void *d, struct zwlr_foreign_toplevel_manager_v1 *m) {}
static const struct zwlr_foreign_toplevel_manager_v1_listener mgr_listener = { mgr_toplevel, mgr_finished };

static JSValue w_toplevels(JSContext *ctx) {
    JSValue arr = JS_NewArray(ctx);
    uint32_t n = 0;
    for (struct toplevel *t = W.toplevels; t; t = t->next) {
        JSValue o = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, o, "id", JS_NewUint32(ctx, t->id));
        JS_SetPropertyStr(ctx, o, "title", JS_NewString(ctx, t->title));
        JS_SetPropertyStr(ctx, o, "appId", JS_NewString(ctx, t->app_id));
        JS_SetPropertyStr(ctx, o, "active", JS_NewBool(ctx, t->active));
        JS_SetPropertyStr(ctx, o, "minimized", JS_NewBool(ctx, t->minimized));
        JS_SetPropertyUint32(ctx, arr, n++, o);
    }
    return arr;
}

static void w_toplevel_action(uint32_t id, const char *action) {
    for (struct toplevel *t = W.toplevels; t; t = t->next) {
        if (t->id != id) continue;
        if (!strcmp(action, "activate")) {
            if (t->minimized) zwlr_foreign_toplevel_handle_v1_unset_minimized(t->handle);
            if (W.seat) zwlr_foreign_toplevel_handle_v1_activate(t->handle, W.seat);
        }
        else if (!strcmp(action, "close")) zwlr_foreign_toplevel_handle_v1_close(t->handle);
        else if (!strcmp(action, "minimize")) zwlr_foreign_toplevel_handle_v1_set_minimized(t->handle);
        else if (!strcmp(action, "unminimize")) zwlr_foreign_toplevel_handle_v1_unset_minimized(t->handle);
        return;
    }
}

// ----- registry -----

static uint32_t umin(uint32_t a, uint32_t b) { return a < b ? a : b; }

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t version) {
    if (!strcmp(iface, wl_compositor_interface.name)) {
        W.compositor_version = umin(version, 4);
        W.compositor = wl_registry_bind(r, name, &wl_compositor_interface, W.compositor_version);
    } else if (!strcmp(iface, wl_shm_interface.name)) {
        W.shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    } else if (!strcmp(iface, wl_seat_interface.name) && !W.seat) {
        W.seat = wl_registry_bind(r, name, &wl_seat_interface, umin(version, 7));
        wl_seat_add_listener(W.seat, &seat_listener, NULL);
    } else if (!strcmp(iface, wl_output_interface.name) && !W.output) {
        W.output = wl_registry_bind(r, name, &wl_output_interface, umin(version, 4));
        wl_output_add_listener(W.output, &output_listener, NULL);
    } else if (!strcmp(iface, xdg_wm_base_interface.name)) {
        W.wm_base = wl_registry_bind(r, name, &xdg_wm_base_interface, umin(version, 5));
        xdg_wm_base_add_listener(W.wm_base, &wm_listener, NULL);
    } else if (!strcmp(iface, zxdg_decoration_manager_v1_interface.name)) {
        W.deco_mgr = wl_registry_bind(r, name, &zxdg_decoration_manager_v1_interface, 1);
    } else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name)) {
        W.layer_shell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, umin(version, 4));
    } else if (!strcmp(iface, wp_cursor_shape_manager_v1_interface.name)) {
        W.cursor_mgr = wl_registry_bind(r, name, &wp_cursor_shape_manager_v1_interface, 1);
    } else if (!strcmp(iface, zwlr_foreign_toplevel_manager_v1_interface.name)) {
        W.toplevel_mgr = wl_registry_bind(r, name, &zwlr_foreign_toplevel_manager_v1_interface, umin(version, 3));
        zwlr_foreign_toplevel_manager_v1_add_listener(W.toplevel_mgr, &mgr_listener, NULL);
    }
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t name) {}
static const struct wl_registry_listener registry_listener = { reg_global, reg_remove };

// ----- backend interface -----

static int w_init(void) {
    W.display = wl_display_connect(NULL);
    if (!W.display) { fprintf(stderr, "rocketjs: no Wayland display (is WAYLAND_DISPLAY set?)\n"); return -1; }
    W.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    W.registry = wl_display_get_registry(W.display);
    wl_registry_add_listener(W.registry, &registry_listener, NULL);
    wl_display_roundtrip(W.display);   // globals
    wl_display_roundtrip(W.display);   // seat capabilities, output scale
    if (!W.compositor || !W.shm) { fprintf(stderr, "rocketjs: compositor lacks wl_compositor or wl_shm\n"); return -1; }
    if (W.pointer && W.cursor_mgr && !W.cursor_dev) W.cursor_dev = wp_cursor_shape_manager_v1_get_pointer(W.cursor_mgr, W.pointer);

    W.surface = wl_compositor_create_surface(W.compositor);
    struct win_config *c = &RT.cfg;

    if (c->kind == WIN_WINDOW) {
        if (!W.wm_base) { fprintf(stderr, "rocketjs: compositor lacks xdg-shell\n"); return -1; }
        W.xdg_surface = xdg_wm_base_get_xdg_surface(W.wm_base, W.surface);
        xdg_surface_add_listener(W.xdg_surface, &xdg_surface_listener, NULL);
        W.xdg_toplevel = xdg_surface_get_toplevel(W.xdg_surface);
        xdg_toplevel_add_listener(W.xdg_toplevel, &toplevel_listener, NULL);
        xdg_toplevel_set_title(W.xdg_toplevel, c->title);
        xdg_toplevel_set_app_id(W.xdg_toplevel, c->app_id);
        xdg_toplevel_set_min_size(W.xdg_toplevel, 240, 160);
        if (W.deco_mgr) {
            struct zxdg_toplevel_decoration_v1 *deco = zxdg_decoration_manager_v1_get_toplevel_decoration(W.deco_mgr, W.xdg_toplevel);
            zxdg_toplevel_decoration_v1_set_mode(deco, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
        }
    } else {
        if (!W.layer_shell) { fprintf(stderr, "rocketjs: compositor lacks wlr-layer-shell (needed for panel/overlay/background)\n"); return -1; }
        uint32_t layer = c->kind == WIN_PANEL ? ZWLR_LAYER_SHELL_V1_LAYER_TOP
                       : c->kind == WIN_OVERLAY ? ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY
                       : ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND;
        W.layer_surface = zwlr_layer_shell_v1_get_layer_surface(W.layer_shell, W.surface, NULL, layer, c->app_id);
        zwlr_layer_surface_v1_add_listener(W.layer_surface, &layer_listener, NULL);
        const uint32_t T = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP, B = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM,
                       L = ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT, R = ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        if (c->kind == WIN_PANEL) {
            bool horizontal = c->edge == EDGE_TOP || c->edge == EDGE_BOTTOM;
            uint32_t anchor = c->edge == EDGE_TOP ? (T | L | R) : c->edge == EDGE_BOTTOM ? (B | L | R)
                            : c->edge == EDGE_LEFT ? (L | T | B) : (R | T | B);
            zwlr_layer_surface_v1_set_anchor(W.layer_surface, anchor);
            zwlr_layer_surface_v1_set_size(W.layer_surface, horizontal ? 0 : c->size, horizontal ? c->size : 0);
            if (c->exclusive) zwlr_layer_surface_v1_set_exclusive_zone(W.layer_surface, c->size);
        } else if (c->kind == WIN_OVERLAY && c->width > 0 && c->height > 0) {
            // A sized overlay floats in the middle of the screen
            zwlr_layer_surface_v1_set_size(W.layer_surface, c->width, c->height);
            zwlr_layer_surface_v1_set_exclusive_zone(W.layer_surface, -1);
        } else {
            zwlr_layer_surface_v1_set_anchor(W.layer_surface, T | B | L | R);
            zwlr_layer_surface_v1_set_size(W.layer_surface, 0, 0);
            zwlr_layer_surface_v1_set_exclusive_zone(W.layer_surface, -1);
        }
        if (c->keyboard) {
            zwlr_layer_surface_v1_set_keyboard_interactivity(W.layer_surface,
                c->kind == WIN_OVERLAY ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE
                                       : ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
        }
    }
    wl_surface_commit(W.surface);   // the first configure follows
    wl_display_roundtrip(W.display);
    return 0;
}

static int w_fd(void) { return wl_display_get_fd(W.display); }

static void w_prepare(void) {
    while (wl_display_prepare_read(W.display) != 0) wl_display_dispatch_pending(W.display);
    if (wl_display_flush(W.display) < 0 && errno != EAGAIN) RT.running = false;
}

static void w_dispatch(short revents) {
    if (revents & POLLIN) wl_display_read_events(W.display);
    else wl_display_cancel_read(W.display);
    if (revents & (POLLERR | POLLHUP)) { RT.running = false; return; }
    if (wl_display_dispatch_pending(W.display) < 0) RT.running = false;
}

static int w_next_timeout(void) {
    int t = -1;
    if (W.repeat_key) {
        int64_t d = W.repeat_at - rt_now_ms();
        t = d < 0 ? 0 : (int)d;
    }
    // Work is waiting on nothing but the next loop turn
    if (W.configured && !W.frame_cb && (RT.want_frame || RT.dirty)) { if (t < 0 || t > 16) t = 16; }
    return t;
}

static void w_tick(void) {
    if (W.repeat_key && rt_now_ms() >= W.repeat_at) {
        W.repeat_at = rt_now_ms() + 1000 / (W.repeat_rate > 0 ? W.repeat_rate : 25);
        emit_key(W.repeat_key, true);
    }
    if (W.toplevels_changed) {
        W.toplevels_changed = false;
        rt_emit("toplevels", 0, NULL);
    }
    if (!W.configured || W.frame_cb) return;   // frames follow the compositor's pace
    if (RT.want_frame) {
        RT.want_frame = false;
        rt_emit_nums("frame", 1, (double)rt_now_ms(), 0, 0, 0);
    }
    if (RT.dirty) present();
}

static void w_set_title(const char *t) {
    if (W.xdg_toplevel) xdg_toplevel_set_title(W.xdg_toplevel, t);
}

static void w_shutdown(void) {
    if (W.display) {
        wl_display_flush(W.display);
        wl_display_disconnect(W.display);
    }
}

const struct backend backend_wayland = {
    .name = "wayland",
    .init = w_init,
    .fd = w_fd,
    .prepare = w_prepare,
    .dispatch = w_dispatch,
    .next_timeout = w_next_timeout,
    .tick = w_tick,
    .set_title = w_set_title,
    .toplevel_action = w_toplevel_action,
    .toplevels = w_toplevels,
    .shutdown = w_shutdown,
};
