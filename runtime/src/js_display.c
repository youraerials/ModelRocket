// Rocket.display.* - immediate-mode drawing into the canvas with Cairo and Pango.
// Signatures follow Oriel.display.* so framework code ports across; the
// additions (clip, wrapped text, alpha colours, fonts) are for larger screens.
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <pango/pangocairo.h>
#include "rt.h"

struct rgba { double r, g, b, a; };

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// "#RGB", "#RRGGBB", "#RRGGBBAA" or a 0xRRGGBB number. Anything else is magenta,
// so a bad colour shows up on screen instead of failing quietly.
static struct rgba get_color(JSContext *ctx, JSValueConst v) {
    struct rgba c = { 1, 0, 1, 1 };
    if (JS_IsNumber(v)) {
        uint32_t n = 0;
        JS_ToUint32(ctx, &n, v);
        c.r = ((n >> 16) & 255) / 255.0; c.g = ((n >> 8) & 255) / 255.0; c.b = (n & 255) / 255.0;
        return c;
    }
    if (!JS_IsString(v)) return c;
    const char *s = JS_ToCString(ctx, v);
    if (!s) return c;
    size_t len = strlen(s);
    if (s[0] == '#') {
        int d[8], n = 0;
        for (size_t i = 1; i < len && n < 8; i++) {
            int h = hexval(s[i]);
            if (h < 0) { n = -1; break; }
            d[n++] = h;
        }
        if (n == 3) {
            c.r = d[0] / 15.0; c.g = d[1] / 15.0; c.b = d[2] / 15.0;
        } else if (n == 6 || n == 8) {
            c.r = (d[0] * 16 + d[1]) / 255.0; c.g = (d[2] * 16 + d[3]) / 255.0; c.b = (d[4] * 16 + d[5]) / 255.0;
            if (n == 8) c.a = (d[6] * 16 + d[7]) / 255.0;
        }
    }
    JS_FreeCString(ctx, s);
    return c;
}

static void set_color(JSContext *ctx, JSValueConst v, double alpha) {
    struct rgba c = get_color(ctx, v);
    cairo_set_source_rgba(RT.cr, c.r, c.g, c.b, c.a * alpha);
}

static double num(JSContext *ctx, JSValueConst v, double dflt) {
    double d;
    if (JS_IsUndefined(v) || JS_IsNull(v)) return dflt;
    if (JS_ToFloat64(ctx, &d, v)) return dflt;
    return isnan(d) ? dflt : d;
}

#define ARG(i) (i < argc ? argv[i] : JS_UNDEFINED)
#define N(i) num(ctx, ARG(i), 0)

// Optional alpha argument, 0-255 as on the device
static double alpha_arg(JSContext *ctx, JSValueConst v) {
    double a = num(ctx, v, 255);
    return a >= 255 ? 1.0 : a <= 0 ? 0.0 : a / 255.0;
}

static void round_rect_path(double x, double y, double w, double h, double r) {
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r <= 0) { cairo_rectangle(RT.cr, x, y, w, h); return; }
    cairo_new_sub_path(RT.cr);
    cairo_arc(RT.cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(RT.cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(RT.cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(RT.cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(RT.cr);
}

static JSValue d_clear(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    struct rgba c = { 0, 0, 0, 1 };
    if (argc > 0) c = get_color(ctx, argv[0]);
    cairo_save(RT.cr);
    cairo_reset_clip(RT.cr);
    cairo_set_operator(RT.cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(RT.cr, c.r, c.g, c.b, c.a);
    cairo_paint(RT.cr);
    cairo_restore(RT.cr);
    return JS_UNDEFINED;
}

static JSValue d_refresh(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    RT.dirty = true;
    return JS_UNDEFINED;
}

static JSValue d_fill_rect(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    set_color(ctx, ARG(4), alpha_arg(ctx, ARG(5)));
    cairo_rectangle(RT.cr, N(0), N(1), N(2), N(3));
    cairo_fill(RT.cr);
    return JS_UNDEFINED;
}

static JSValue d_draw_rect(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    double lw = num(ctx, ARG(5), 1);
    set_color(ctx, ARG(4), 1);
    cairo_set_line_width(RT.cr, lw);
    cairo_rectangle(RT.cr, N(0) + lw / 2, N(1) + lw / 2, N(2) - lw, N(3) - lw);
    cairo_stroke(RT.cr);
    return JS_UNDEFINED;
}

// fillRoundRect(x, y, w, h, r, color, alpha?)
static JSValue d_fill_round_rect(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    set_color(ctx, ARG(5), alpha_arg(ctx, ARG(6)));
    round_rect_path(N(0), N(1), N(2), N(3), N(4));
    cairo_fill(RT.cr);
    return JS_UNDEFINED;
}

// drawRoundRect(x, y, w, h, r, color, lineWidth?)
static JSValue d_draw_round_rect(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    double lw = num(ctx, ARG(6), 1);
    set_color(ctx, ARG(5), 1);
    cairo_set_line_width(RT.cr, lw);
    round_rect_path(N(0) + lw / 2, N(1) + lw / 2, N(2) - lw, N(3) - lw, N(4));
    cairo_stroke(RT.cr);
    return JS_UNDEFINED;
}

static JSValue d_fill_circle(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    set_color(ctx, ARG(3), alpha_arg(ctx, ARG(4)));
    cairo_new_sub_path(RT.cr);
    cairo_arc(RT.cr, N(0), N(1), N(2), 0, 2 * M_PI);
    cairo_fill(RT.cr);
    return JS_UNDEFINED;
}

static JSValue d_draw_circle(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    set_color(ctx, ARG(3), 1);
    cairo_set_line_width(RT.cr, num(ctx, ARG(4), 1));
    cairo_new_sub_path(RT.cr);
    cairo_arc(RT.cr, N(0), N(1), N(2), 0, 2 * M_PI);
    cairo_stroke(RT.cr);
    return JS_UNDEFINED;
}

// drawLine(x0, y0, x1, y1, color, width?)
static JSValue d_draw_line(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    double w = num(ctx, ARG(5), 1);
    set_color(ctx, ARG(4), 1);
    cairo_set_line_width(RT.cr, w);
    cairo_set_line_cap(RT.cr, w > 1 ? CAIRO_LINE_CAP_ROUND : CAIRO_LINE_CAP_BUTT);
    double o = w <= 1 ? 0.5 : 0;
    cairo_move_to(RT.cr, N(0) + o, N(1) + o);
    cairo_line_to(RT.cr, N(2) + o, N(3) + o);
    cairo_stroke(RT.cr);
    return JS_UNDEFINED;
}

// drawArc(cx, cy, radius, thickness, startDeg, endDeg, color, roundCaps?, alpha?)
// Angles are clockwise from 12 o'clock; radius is the centre line of the stroke.
static JSValue d_draw_arc(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    double a0 = N(4), a1 = N(5);
    if (a1 < a0) { double t = a0; a0 = a1; a1 = t; }
    if (a1 - a0 <= 0) return JS_UNDEFINED;
    bool round = argc > 7 ? JS_ToBool(ctx, argv[7]) : true;
    set_color(ctx, ARG(6), alpha_arg(ctx, ARG(8)));
    cairo_set_line_width(RT.cr, N(3));
    cairo_set_line_cap(RT.cr, round ? CAIRO_LINE_CAP_ROUND : CAIRO_LINE_CAP_BUTT);
    cairo_new_sub_path(RT.cr);
    cairo_arc(RT.cr, N(0), N(1), N(2), (a0 - 90) * M_PI / 180, (a1 - 90) * M_PI / 180);
    cairo_stroke(RT.cr);
    return JS_UNDEFINED;
}

static JSValue d_fill_triangle(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    set_color(ctx, ARG(6), 1);
    cairo_move_to(RT.cr, N(0), N(1));
    cairo_line_to(RT.cr, N(2), N(3));
    cairo_line_to(RT.cr, N(4), N(5));
    cairo_close_path(RT.cr);
    cairo_fill(RT.cr);
    return JS_UNDEFINED;
}

// ----- text -----

// Sizes 1-6 are the Oriel font steps; 7 and up is a pixel height
static double font_px(double size) {
    static const double steps[] = { 0, 12, 24, 36, 48, 56, 72 };
    if (size >= 1 && size <= 6 && size == floor(size)) return steps[(int)size];
    return size < 7 ? 14 : size;
}

static PangoLayout *make_layout(JSContext *ctx, JSValueConst text, double size, JSValueConst font, const char **out_text) {
    PangoLayout *layout = pango_cairo_create_layout(RT.cr);
    const char *family = JS_IsString(font) ? JS_ToCString(ctx, font) : NULL;
    PangoFontDescription *desc = pango_font_description_from_string(family ? family : "Sans");
    pango_font_description_set_absolute_size(desc, font_px(size) * PANGO_SCALE);
    pango_layout_set_font_description(layout, desc);
    pango_font_description_free(desc);
    if (family) JS_FreeCString(ctx, family);
    const char *s = JS_ToCString(ctx, text);
    pango_layout_set_text(layout, s ? s : "", -1);
    *out_text = s;
    return layout;
}

// drawText(x, y, text, color, size, bgColor?, font?)
static JSValue d_draw_text(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *s;
    PangoLayout *layout = make_layout(ctx, ARG(2), num(ctx, ARG(4), 2), ARG(6), &s);
    double x = N(0), y = N(1);
    // A background equal to the text colour means "transparent" on the device
    if (argc > 5 && JS_IsString(argv[5]) && JS_IsString(argv[3])) {
        struct rgba fg = get_color(ctx, argv[3]), bg = get_color(ctx, argv[5]);
        if (fg.r != bg.r || fg.g != bg.g || fg.b != bg.b) {
            int w, h;
            pango_layout_get_pixel_size(layout, &w, &h);
            cairo_set_source_rgba(RT.cr, bg.r, bg.g, bg.b, bg.a);
            cairo_rectangle(RT.cr, x, y, w, h);
            cairo_fill(RT.cr);
        }
    }
    set_color(ctx, ARG(3), 1);
    cairo_move_to(RT.cr, x, y);
    pango_cairo_show_layout(RT.cr, layout);
    g_object_unref(layout);
    if (s) JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue size_object(JSContext *ctx, PangoLayout *layout) {
    int w, h;
    pango_layout_get_pixel_size(layout, &w, &h);
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, "width", JS_NewInt32(ctx, w));
    JS_SetPropertyStr(ctx, o, "height", JS_NewInt32(ctx, h));
    JS_SetPropertyStr(ctx, o, "lines", JS_NewInt32(ctx, pango_layout_get_line_count(layout)));
    return o;
}

// measureText(text, size, font?) -> { width, height }
static JSValue d_measure_text(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *s;
    PangoLayout *layout = make_layout(ctx, ARG(0), num(ctx, ARG(1), 2), ARG(2), &s);
    JSValue o = size_object(ctx, layout);
    g_object_unref(layout);
    if (s) JS_FreeCString(ctx, s);
    return o;
}

static PangoLayout *make_box_layout(JSContext *ctx, JSValueConst text, double width, double size, JSValueConst font, double max_lines, const char **s) {
    PangoLayout *layout = make_layout(ctx, text, size, font, s);
    pango_layout_set_width(layout, (int)(width * PANGO_SCALE));
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
    if (max_lines > 0) {
        pango_layout_set_height(layout, -(int)max_lines);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    }
    return layout;
}

// drawTextBox(x, y, width, text, color, size, font?, maxLines?, align?) -> { width, height, lines }
// Word-wrapped to width. align: 0 left, 1 centre, 2 right.
static JSValue d_draw_text_box(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *s;
    PangoLayout *layout = make_box_layout(ctx, ARG(3), N(2), num(ctx, ARG(5), 2), ARG(6), num(ctx, ARG(7), 0), &s);
    int align = (int)num(ctx, ARG(8), 0);
    pango_layout_set_alignment(layout, align == 1 ? PANGO_ALIGN_CENTER : align == 2 ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);
    set_color(ctx, ARG(4), 1);
    cairo_move_to(RT.cr, N(0), N(1));
    pango_cairo_show_layout(RT.cr, layout);
    JSValue o = size_object(ctx, layout);
    g_object_unref(layout);
    if (s) JS_FreeCString(ctx, s);
    return o;
}

// measureTextBox(width, text, size, font?, maxLines?) -> { width, height, lines }
static JSValue d_measure_text_box(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *s;
    PangoLayout *layout = make_box_layout(ctx, ARG(1), N(0), num(ctx, ARG(2), 2), ARG(3), num(ctx, ARG(4), 0), &s);
    JSValue o = size_object(ctx, layout);
    g_object_unref(layout);
    if (s) JS_FreeCString(ctx, s);
    return o;
}

// ----- clipping -----

static int clip_depth;

static JSValue d_push_clip(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    cairo_save(RT.cr);
    clip_depth++;
    if (argc > 4 && N(4) > 0) round_rect_path(N(0), N(1), N(2), N(3), N(4));
    else cairo_rectangle(RT.cr, N(0), N(1), N(2), N(3));
    cairo_clip(RT.cr);
    return JS_UNDEFINED;
}

static JSValue d_pop_clip(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (clip_depth > 0) { cairo_restore(RT.cr); clip_depth--; }
    return JS_UNDEFINED;
}

// ----- images (PNG) -----

#define IMG_CACHE 64
static struct { char *path; cairo_surface_t *surf; } images[IMG_CACHE];
static int image_count;

static cairo_surface_t *load_image(const char *path) {
    for (int i = 0; i < image_count; i++)
        if (!strcmp(images[i].path, path)) return images[i].surf;
    cairo_surface_t *s = cairo_image_surface_create_from_png(path);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) { cairo_surface_destroy(s); s = NULL; }
    if (image_count < IMG_CACHE) {
        images[image_count].path = strdup(path);
        images[image_count].surf = s;   // a failed load is cached too, so it is not retried every frame
        image_count++;
    }
    return s;
}

// drawImage(path, x, y, w?, h?) -> true when drawn
static JSValue d_draw_image(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *path = JS_ToCString(ctx, ARG(0));
    if (!path) return JS_FALSE;
    cairo_surface_t *s = load_image(path);
    JS_FreeCString(ctx, path);
    if (!s) return JS_FALSE;
    double iw = cairo_image_surface_get_width(s), ih = cairo_image_surface_get_height(s);
    double x = N(1), y = N(2), w = num(ctx, ARG(3), iw), h = num(ctx, ARG(4), ih);
    if (w <= 0) w = iw;
    if (h <= 0) h = ih;
    cairo_save(RT.cr);
    cairo_translate(RT.cr, x, y);
    cairo_scale(RT.cr, w / iw, h / ih);
    cairo_set_source_surface(RT.cr, s, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(RT.cr), CAIRO_FILTER_GOOD);
    cairo_paint(RT.cr);
    cairo_restore(RT.cr);
    return JS_TRUE;
}

static JSValue d_get_width(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) { return JS_NewInt32(ctx, RT.width); }
static JSValue d_get_height(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) { return JS_NewInt32(ctx, RT.height); }

// Called when the canvas is replaced: saved clip states belonged to the old context
void js_display_reset(void) { clip_depth = 0; }

static const JSCFunctionListEntry display_funcs[] = {
    JS_CFUNC_DEF("getWidth", 0, d_get_width),
    JS_CFUNC_DEF("getHeight", 0, d_get_height),
    JS_CFUNC_DEF("clearScreen", 1, d_clear),
    JS_CFUNC_DEF("refreshDisplay", 0, d_refresh),
    JS_CFUNC_DEF("fillRect", 5, d_fill_rect),
    JS_CFUNC_DEF("fillRectAlpha", 6, d_fill_rect),
    JS_CFUNC_DEF("drawFilledRect", 5, d_fill_rect),
    JS_CFUNC_DEF("drawRect", 5, d_draw_rect),
    JS_CFUNC_DEF("fillRoundRect", 6, d_fill_round_rect),
    JS_CFUNC_DEF("fillSmoothRoundRect", 6, d_fill_round_rect),
    JS_CFUNC_DEF("drawFilledRoundedRect", 6, d_fill_round_rect),
    JS_CFUNC_DEF("drawRoundRect", 6, d_draw_round_rect),
    JS_CFUNC_DEF("drawRoundedRect", 6, d_draw_round_rect),
    JS_CFUNC_DEF("fillCircle", 4, d_fill_circle),
    JS_CFUNC_DEF("fillSmoothCircle", 5, d_fill_circle),
    JS_CFUNC_DEF("drawFilledCircle", 4, d_fill_circle),
    JS_CFUNC_DEF("drawCircle", 4, d_draw_circle),
    JS_CFUNC_DEF("drawLine", 5, d_draw_line),
    JS_CFUNC_DEF("drawWideLine", 6, d_draw_line),
    JS_CFUNC_DEF("drawArc", 9, d_draw_arc),
    JS_CFUNC_DEF("drawFilledTriangle", 7, d_fill_triangle),
    JS_CFUNC_DEF("drawText", 7, d_draw_text),
    JS_CFUNC_DEF("measureText", 3, d_measure_text),
    JS_CFUNC_DEF("drawTextBox", 9, d_draw_text_box),
    JS_CFUNC_DEF("measureTextBox", 5, d_measure_text_box),
    JS_CFUNC_DEF("pushClip", 5, d_push_clip),
    JS_CFUNC_DEF("popClip", 0, d_pop_clip),
    JS_CFUNC_DEF("drawImage", 5, d_draw_image),
};

void js_display_init(JSContext *ctx, JSValue rocket) {
    JSValue d = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, d, display_funcs, sizeof(display_funcs) / sizeof(display_funcs[0]));
    JS_SetPropertyStr(ctx, rocket, "display", d);
}
