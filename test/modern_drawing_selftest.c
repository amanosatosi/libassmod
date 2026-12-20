/* Public API pixel checks. The legacy fingerprint also builds against the
 * preceding release so CI can compare the actual legacy pixel stream. */
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ass.h"

enum { W = 640, H = 360 };
static const char *test_name;
static unsigned failures;
static unsigned captures;
#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "%s:%d (%s): %s\n", __FILE__, __LINE__, test_name, #c); \
    exit(1); \
} } while (0)
#define VERIFY(c) do { if (!(c)) { \
    fprintf(stderr, "%s:%d (%s): %s\n", __FILE__, __LINE__, test_name, #c); \
    failures++; \
} } while (0)

#define RECT "m 0 0 l 200 0 200 100 0 100"
#define START "{\\an7\\pos(40,40)\\draw1"
#define LEGACY "{\\an7\\pos(40,40)\\p1}"
#define END "{\\draw0}"
#define HOLE " hm 50 25 hl 150 25 150 75 50 75"
#define CUT " km 50 25 kl 150 25 150 75 50 75"
#define NATIVE_RGBA "\\1grd(0,&HFFFFFF&,&HFFFFFF&)"

typedef struct {
    ASS_Library *library;
    ASS_Renderer *renderer;
    uint8_t *frame, *reference;
} Context;

static void quiet(int level, const char *fmt, va_list args, void *data)
{
    (void) level; (void) fmt; (void) args; (void) data;
}

static void add_font(ASS_Library *lib, const char *path)
{
    FILE *file = fopen(path, "rb");
    CHECK(file && !fseek(file, 0, SEEK_END));
    long size = ftell(file);
    CHECK(size > 0 && size <= INT_MAX && !fseek(file, 0, SEEK_SET));
    char *data = malloc(size);
    CHECK(data && fread(data, 1, size, file) == (size_t) size);
    fclose(file);
    ass_add_font(lib, path, data, size);
    free(data);
}

static ASS_Track *make_track_with_metadata(Context *ctx, const char *metadata, const char *lines)
{
    const char *header =
        "[Script Info]\nScriptType: v4.00+\nPlayResX: 640\nPlayResY: 360\n"
        "ScaledBorderAndShadow: yes\nWrapStyle: 0\n[V4+ Styles]\n"
        "Format: Name,Fontname,Fontsize,PrimaryColour,SecondaryColour,OutlineColour,BackColour,"
        "Bold,Italic,Underline,StrikeOut,ScaleX,ScaleY,Spacing,Angle,BorderStyle,Outline,Shadow,"
        "Alignment,MarginL,MarginR,MarginV,Encoding\n"
        "Style: Default,Deco Primary B,30,&H00FFFFFF,&H00FFFFFF,&H000000FF,&H0000FF00,"
        "0,0,0,0,100,100,0,0,1,0,0,7,20,30,20,1\n"
        "Style: Other,Deco Primary B,30,&H00FFFFFF,&H00FFFFFF,&H000000FF,&H0000FF00,"
        "0,0,0,0,100,100,0,0,1,0,0,7,20,30,20,1\n"
        "[Events]\nFormat: Layer,Start,End,Style,Name,MarginL,MarginR,MarginV,Effect,Text\n";
    const char *event = "Dialogue: 0,0:00:00.00,0:00:05.00,Default,,0,0,0,,";
    size_t size = strlen(header) + strlen(metadata) + strlen(event) + strlen(lines) + 2;
    char *script = malloc(size);
    CHECK(script);
    snprintf(script, size, "%s%s%s%s\n", header, metadata, event, lines);
    ASS_Track *track = ass_read_memory(ctx->library, script, strlen(script), NULL);
    free(script);
    CHECK(track && track->n_events > 0);
    return track;
}

static ASS_Track *make_track(Context *ctx, const char *lines)
{
    return make_track_with_metadata(ctx, "", lines);
}

static void put_pixel(uint8_t *out, int x, int y, const unsigned p[4])
{
    if (x < 0 || x >= W || y < 0 || y >= H)
        return;
    uint8_t *dst = out + 4 * (y * W + x);
    for (int c = 0; c < 4; c++)
        dst[c] = p[c] + (dst[c] * (255 - p[3]) + 127) / 255;
}

static void capture(Context *ctx, ASS_Track *track, bool rgba, long long time,
                    uint8_t *frame, int type)
{
    fprintf(stderr, "%s / %s / capture %u at %lld ms\n",
            test_name, rgba ? "ass_render_frame_rgba" : "ass_render_frame",
            ++captures, time);
    fflush(stderr);
    memset(frame, 0, W * H * 4);
    if (rgba) {
        ASS_ImageRGBA *images = ass_render_frame_rgba(ctx->renderer, track, time, NULL);
        for (ASS_ImageRGBA *img = images; img; img = img->next) {
            if (type >= 0 && img->type != type)
                continue;
            for (int y = 0; y < img->h; y++)
                for (int x = 0; x < img->w; x++) {
                    const uint8_t *p = img->rgba + (size_t) y * img->stride + 4 * x;
                    unsigned pixel[4] = { p[0], p[1], p[2], p[3] };
                    put_pixel(frame, img->dst_x + x, img->dst_y + y, pixel);
                }
        }
        ass_free_images_rgba(images);
    } else {
        for (ASS_Image *img = ass_render_frame(ctx->renderer, track, time, NULL); img; img = img->next) {
            if (type >= 0 && img->type != type)
                continue;
            for (int y = 0; y < img->h; y++)
                for (int x = 0; x < img->w; x++) {
                    unsigned a = (img->bitmap[(size_t) y * img->stride + x] *
                                  (255 - (img->color & 255)) + 127) / 255;
                    unsigned pixel[4] = {
                        (a * (img->color >> 24) + 127) / 255,
                        (a * ((img->color >> 16) & 255) + 127) / 255,
                        (a * ((img->color >> 8) & 255) + 127) / 255, a
                    };
                    put_pixel(frame, img->dst_x + x, img->dst_y + y, pixel);
                }
        }
    }
}

static void render(Context *ctx, const char *text, bool rgba, uint8_t *frame, int type)
{
    ASS_Track *track = make_track(ctx, text);
    capture(ctx, track, rgba, 10, frame, type);
    ass_free_track(track);
}

static const uint8_t *pixel(const uint8_t *frame, int x, int y)
{
    return frame + 4 * (y * W + x);
}

static void compare(Context *ctx, const char *a, const char *b, bool rgba)
{
    render(ctx, a, rgba, ctx->frame, -1);
    render(ctx, b, rgba, ctx->reference, -1);
    if (memcmp(ctx->frame, ctx->reference, W * H * 4)) {
        size_t i = 0;
        while (ctx->frame[i] == ctx->reference[i])
            i++;
        fprintf(stderr, "(%s, %s): difference at (%zu,%zu) channel %zu: %u vs %u\n%s\n%s\n",
                test_name, rgba ? "RGBA" : "legacy", (i / 4) % W, i / (W * 4), i % 4,
                ctx->frame[i], ctx->reference[i], a, b);
        failures++;
    }
}

static void drawings(Context *ctx, bool rgba)
{
    test_name = "shared coordinates and all nine anchors";
    for (int an = 1; an <= 9; an++) {
        char text[512];
        snprintf(text, sizeof(text), "{\\an%d\\pos(320,180)\\draw1\\c&H0000FF&}"
            "m -25 -50 l 175 -50 175 50 -25 50"
            "{\\c&HFFFFFF&}m 25 -25 l 125 -25 125 25 25 25" END, an);
        render(ctx, text, rgba, ctx->frame, -1);
        int left = 320 - ((an - 1) % 3) * 100;
        int top = 180 - (2 - (an - 1) / 3) * 50;
        const uint8_t *red = pixel(ctx->frame, left + 10, top + 10);
        const uint8_t *white = pixel(ctx->frame, left + 100, top + 50);
        VERIFY(red[0] == 255 && red[1] == 0 && red[3] == 255);
        VERIFY(white[0] == 255 && white[1] == 255 && white[3] == 255);
        VERIFY(pixel(ctx->frame, left - 2, top + 10)[3] == 0);
        VERIFY(pixel(ctx->frame, left + 10, top - 2)[3] == 0);
    }

    test_name = "independent modes, scale, fractional geometry and subpaths";
    compare(ctx, START "\\fscx150\\fscy75}" RECT END,
            START "}m 0 0 l 300 0 300 75 0 75" END, rgba);
    compare(ctx, START "}m -10.5 -20.5 l 189.5 -20.5 189.5 79.5 -10.5 79.5" END,
            START "}" RECT END, rgba);
    compare(ctx, START "}m -15.375 -2 l 184.25 -2 184.25 98 -15.375 98" END,
            START "}m 0 0 l 199.625 0 199.625 100 0 100" END, rgba);
    compare(ctx, "{\\an7\\pos(40,40)\\p4\\draw1}" RECT END,
            START "}" RECT END, rgba);
    compare(ctx, START "\\p1}" RECT "{\\p0}",
            LEGACY RECT "{\\p0}", rgba);
    compare(ctx, START "}m 0 0 l 20 0 20 20 0 20 m 40 40 l 60 40 60 60 40 60" END,
            START "}m 0 0 l 20 0 20 20 0 20{\\c&HFFFFFF&}m 40 40 l 60 40 60 60 40 60" END, rgba);
    compare(ctx, START "}m 0 0 l 100 0 100 100 q 99 a 8 8 0 1 hl 30 40 "
                "n 9 10 l 0 100 ha 2 2 0 0 0 10 10 hm 1"
                " m 1e220 1e220 l 1e220 2 3 4" END,
            START "}m 0 0 l 100 0 100 100 0 100" END, rgba);

    test_name = "quadratic equivalence and vector clips";
    render(ctx, START "}m 0 60 q 60 -60 120 60 l 120 90 0 90" END, rgba, ctx->frame, -1);
    render(ctx, START "}m 0 60 b 40 -20 80 -20 120 60 l 120 90 0 90" END, rgba, ctx->reference, -1);
    unsigned difference = 0;
    for (size_t i = 3; i < W * H * 4; i += 4)
        difference += abs(ctx->frame[i] - ctx->reference[i]);
    VERIFY(difference < 2000);
    VERIFY(pixel(ctx->frame, 100, 60)[3] == 255);
    const char *clips[][2] = {
        { START "\\clip(m 40 100 q 100 -20 160 100 l 160 140 40 140)}" RECT END,
          START "\\clip(m 40 100 b 80 20 120 20 160 100 l 160 140 40 140)}" RECT END },
        { START "\\iclip(m 40 100 q 100 -20 160 100 l 160 140 40 140)}" RECT END,
          START "\\iclip(m 40 100 b 80 20 120 20 160 100 l 160 140 40 140)}" RECT END },
    };
    for (int i = 0; i < 2; i++) {
        render(ctx, clips[i][0], rgba, ctx->frame, -1);
        render(ctx, clips[i][1], rgba, ctx->reference, -1);
        difference = 0;
        for (size_t j = 3; j < W * H * 4; j += 4)
            difference += abs(ctx->frame[j] - ctx->reference[j]);
        VERIFY(difference < 2000);
        VERIFY(pixel(ctx->frame, 100, 75)[3] == (i ? 0 : 255));
        VERIFY(pixel(ctx->frame, 190, 75)[3] == (i ? 255 : 0));
    }

    test_name = "arc degeneracy, radius correction, rotation and sweep";
    compare(ctx, START "}m 0 0 a 0 50 30 1 0 200 0 25 40 0 0 1 200 0"
                        " l 200 100 0 100" END, START "}" RECT END, rgba);
    compare(ctx, START "}m 0 0 a 10 10 0 0 1 100 0 l 100 40 0 40" END,
                 START "}m 0 0 a 50 50 0 0 1 100 0 l 100 40 0 40" END, rgba);
    compare(ctx, START "}m 0 0 a -70 45 30 1 1 100 0 l 100 90 0 90" END,
                 START "}m 0 0 a 70 45 390 1 1 100 0 l 100 90 0 90" END, rgba);
    render(ctx, START "}m 0 0 a 70 45 30 1 0 100 0 l 100 90 0 90" END, rgba, ctx->frame, -1);
    render(ctx, START "}m 0 0 a 70 45 30 1 1 100 0 l 100 90 0 90" END, rgba, ctx->reference, -1);
    VERIFY(memcmp(ctx->frame, ctx->reference, W * H * 4));
    render(ctx, START "\\clip(m 60 85 a 60 35 0 0 1 180 85 l 180 115 60 115)}"
        RECT END, rgba, ctx->frame, -1);
    VERIFY(pixel(ctx->frame, 120, 72)[3] == 255 && !pixel(ctx->frame, 62, 60)[3]);

    test_name = "winding-independent overlapping and exterior holes";
    compare(ctx, START "}" RECT HOLE END,
            START "}" RECT " hm 50 25 hl 50 75 150 75 150 25" END, rgba);
    compare(ctx, START "}" RECT HOLE END,
        START "}" RECT " hm 50 25 hl 60 25 60 75 50 75"
                       " hm 55 25 hl 55 75 150 75 150 25" END, rgba);
    compare(ctx, START "}" RECT " hm 150 25 hl 230 25 230 75 150 75"
            " hm 300 20 hl 400 20 400 80 300 80" END,
            START "}m 0 0 l 200 0 200 25 150 25 150 75 200 75 200 100 0 100" END, rgba);
    render(ctx, START "\\bord3\\2bs2}" RECT HOLE
        " hm 12 50 hq 18 20 24 50 hb 26 55 29 55 32 50 ha 7 7 0 0 1 12 50"
        " hm 170 20 hs 190 20 190 70 170 70 hc" END, rgba, ctx->frame, -1);
    VERIFY(!pixel(ctx->frame, 140, 90)[3]);
    VERIFY(pixel(ctx->frame, 90, 90)[3]);
    render(ctx, START "}" RECT
        " hm 12 50 hq 18 20 24 50 hb 26 55 29 55 32 50 ha 7 7 0 0 1 12 50"
        " hm 170 20 hs 190 20 190 70 170 70 hp 165 55 hc" END,
        rgba, ctx->frame, -1);
    VERIFY(!pixel(ctx->frame, 58, 85)[3] && !pixel(ctx->frame, 64, 95)[3]);
    VERIFY(pixel(ctx->frame, 55, 74)[3] == 255 && !pixel(ctx->frame, 220, 85)[3]);
    compare(ctx, START "}" RECT
        " hm 170 20 hs 190 20 190 70 170 70 hp 165 55 hc" END,
        START "}" RECT " hm 170 20 hs 190 20 190 70 170 70 165 55 hc" END, rgba);

    test_name = "knockout paint locality, overlapping contours and antialiasing";
    const char *paint = START "\\bord6\\2bs3\\shad6\\blur1" NATIVE_RGBA "}" RECT;
    char text[2048];
    snprintf(text, sizeof(text), "%s%s" END, paint, CUT);
    render(ctx, text, rgba, ctx->frame, -1);
    VERIFY(!pixel(ctx->frame, 140, 90)[3] && pixel(ctx->frame, 60, 60)[3] > 250);
    render(ctx, START "\\bord5\\shad5\\blur1}" RECT
        " km 192.5 25 kl 225 25 225 125 192.5 125" END, rgba, ctx->frame, -1);
    VERIFY(!pixel(ctx->frame, 243, 95)[3]);
    VERIFY(pixel(ctx->frame, 232, 95)[3] > 0 && pixel(ctx->frame, 232, 95)[3] < 255);
    render(ctx, START "\\clip(60,40,180,130)}" RECT CUT END, rgba, ctx->frame, -1);
    VERIFY(!pixel(ctx->frame, 50, 60)[3] && !pixel(ctx->frame, 100, 90)[3]);
    VERIFY(pixel(ctx->frame, 66, 60)[3] == 255 && pixel(ctx->frame, 176, 55)[3] == 255);
    VERIFY(!pixel(ctx->frame, 186, 60)[3]);
    render(ctx, START "\\bord3\\shad3\\blur.7}" RECT
        " km 40 40 kq 55 11 70 40 kb 83 55 92 62 100 40 ka 30 17 0 0 1 40 40"
        " km 170 20 ks 190 20 190 70 170 70 kp 165 55 kc" END,
        rgba, ctx->frame, -1);
    VERIFY(!pixel(ctx->frame, 95, 76)[3] && !pixel(ctx->frame, 220, 85)[3]);
    compare(ctx, START "}" RECT CUT END, START "}" RECT
        " km 50 25 kl 90 25 90 75 50 75 km 70 25 kl 150 25 150 75 70 75" END, rgba);
    render(ctx, START "\\c&H0000FF&}" RECT HOLE
        "{\\c&H00FF00&}m 25 10 l 175 10 175 90 25 90"
        " km 30 20 kl 170 20 170 80 30 80" END, rgba, ctx->frame, -1);
    VERIFY(!pixel(ctx->frame, 140, 90)[3]);
    VERIFY(pixel(ctx->frame, 75, 90)[0] == 255);
    VERIFY(pixel(ctx->frame, 67, 90)[1] == 255);
    snprintf(text, sizeof(text), LEGACY RECT
        "\nDialogue: 1,0:00:00.00,0:00:05.00,Default,,0,0,0,,%s%s" END, paint, CUT);
    render(ctx, text, rgba, ctx->frame, -1);
    VERIFY(pixel(ctx->frame, 140, 90)[3] == 255);

    test_name = "gradient, rotation, animation and backward seeking";
    ASS_Track *track = make_track(ctx,
        "{\\an5\\move(150,120,380,210,0,4000)\\draw1\\bord3\\2bs2"
        "\\3grd(iso,&H0000FF&,&HFF0000&)\\t(0,4000,\\frz80\\fscx150)}" RECT HOLE CUT END);
    capture(ctx, track, rgba, 120, ctx->reference, -1);
    capture(ctx, track, rgba, 3500, ctx->frame, -1);
    VERIFY(memcmp(ctx->frame, ctx->reference, W * H * 4));
    capture(ctx, track, rgba, 120, ctx->frame, -1);
    VERIFY(!memcmp(ctx->frame, ctx->reference, W * H * 4));
    ass_free_track(track);
}

static void decorations(Context *ctx, bool rgba)
{
    test_name = "underline and strike on all horizontal anchors";
    for (int an = 7; an <= 9; an++) {
        for (int kind = 0; kind < 3; kind++) {
            const char *base[] = {"\\u1", "\\s1", "\\u1\\s1"};
            const char *ext[] = {"\\ule1", "\\sle1", "\\ule1\\sle1"};
            char a[512], b[512];
            snprintf(a, sizeof(a), "{\\an%d\\pos(320,30)%s%s}AACCAACC\\NA",
                an, base[kind], ext[kind]);
            snprintf(b, sizeof(b), "{\\an%d\\pos(320,30)%s}AACCAACC\\NA", an, base[kind]);
            render(ctx, a, rgba, ctx->frame, -1);
            render(ctx, b, rgba, ctx->reference, -1);
            VERIFY(memcmp(ctx->frame, ctx->reference, W * H * 4));
            for (int y = 0; y < 59; y++)
                VERIFY(!memcmp(pixel(ctx->frame, 0, y), pixel(ctx->reference, 0, y), W * 4));
        }
    }
    test_name = "extension disabled, resets, plain and empty lines";
    compare(ctx, "{\\u1\\s1\\ule1\\sle1\\r\\u1\\s1}AACCAACC\\NA",
                 "{\\u1\\s1}AACCAACC\\NA", rgba);
    compare(ctx, "{\\u1\\s1\\ule0\\sle0}AACCAACC\\NA",
                 "{\\u1\\s1}AACCAACC\\NA", rgba);
    compare(ctx, "{\\u1\\s1\\ule1\\sle1}AACCAACC",
                 "{\\u1\\s1}AACCAACC", rgba);
    compare(ctx, "{\\u1\\s1\\ule1\\sle1}AACCAACC\\N\\N{\\u0\\s0}A",
                 "{\\u1\\s1}AACCAACC\\N\\N{\\u0\\s0}A", rgba);
    compare(ctx, "{\\u1\\ule1}AACCAACC\\NA{\\u0}A",
                 "{\\u1}AACCAACC\\NA{\\u0}A", rgba);

    test_name = "wrap, columns, fonts, scripts, and paint";
    const char *flow = "AAAA AAAA AAAA AAAA AAAA AAAA AAAA AAAA AAAA AAAA AAAA AAAA AAAA AAAA AA";
    char a[1024], b[1024];
    snprintf(a, sizeof(a), "{\\u1\\ule1\\fscx102.5}%s", flow);
    snprintf(b, sizeof(b), "{\\u1\\fscx102.5}%s", flow);
    render(ctx, a, rgba, ctx->frame, -1);
    render(ctx, b, rgba, ctx->reference, -1);
    VERIFY(memcmp(ctx->frame, ctx->reference, W * H * 4));
    const char *mixed = "AA|AACCAA\\N{\\fs24\\fnNoto Sans Myanmar}ဆာတို့|"
        "{\\fs35\\fnNative Vertical Furi}漢字\\N{\\fs25\\fnDeco Primary B}AA";
    snprintf(a, sizeof(a), "{\\col1\\box1\\frz5\\bord1\\u1\\s1\\ule1\\sle1" NATIVE_RGBA "}%s", mixed);
    snprintf(b, sizeof(b), "{\\col1\\box1\\frz5\\bord1\\u1\\s1" NATIVE_RGBA "}%s", mixed);
    render(ctx, a, rgba, ctx->frame, IMAGE_TYPE_SHADOW);
    render(ctx, b, rgba, ctx->reference, IMAGE_TYPE_SHADOW);
    VERIFY(!memcmp(ctx->frame, ctx->reference, W * H * 4));
    render(ctx, a, rgba, ctx->frame, -1);
    render(ctx, b, rgba, ctx->reference, -1);
    VERIFY(memcmp(ctx->frame, ctx->reference, W * H * 4));
}

typedef struct { int l, t, r, b; } Ink;

static Ink ink_bounds(const uint8_t *frame)
{
    Ink box = {W, H, -1, -1};
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            if (pixel(frame, x, y)[3] < 128)
                continue;
            if (x < box.l) box.l = x;
            if (x > box.r) box.r = x;
            if (y < box.t) box.t = y;
            if (y > box.b) box.b = y;
        }
    return box;
}

static unsigned chroma_count(const uint8_t *frame, int channel)
{
    unsigned count = 0;
    for (size_t i = 0; i < W * H * 4; i += 4)
        count += frame[i + channel] > 192 && frame[i + (channel + 1) % 3] < 64 &&
                 frame[i + (channel + 2) % 3] < 64;
    return count;
}

static int band_opacity(const uint8_t *frame, Ink bounds)
{
    int opacity = 0;
    int center = (bounds.l + bounds.r) / 2;
    if (bounds.r >= bounds.l)
        for (int y = 0; y < H; y++)
            opacity += pixel(frame, center, y)[3];
    return opacity;
}

static void verify_half_pixel_band(const uint8_t *frame, Ink bounds, int height)
{
    int center = (bounds.l + bounds.r) / 2;
    VERIFY(bounds.r > bounds.l + 30);
    VERIFY(bounds.b - bounds.t == height);
    if (bounds.r < bounds.l || bounds.t < 1 || bounds.b >= H - 1)
        return;
    VERIFY(!pixel(frame, center, bounds.t - 1)[3]);
    VERIFY(!pixel(frame, center, bounds.b + 1)[3]);
    VERIFY(pixel(frame, center, bounds.t)[3] == 128);
    VERIFY(pixel(frame, center, bounds.b)[3] == 128);
    for (int y = bounds.t + 1; y < bounds.b; y++)
        VERIFY(pixel(frame, center, y)[3] == 255);
    VERIFY(band_opacity(frame, bounds) == height * 255 + 1);
}

static void advanced_decorations(Context *ctx, bool rgba)
{
    #define U "{\\an7\\pos(80,45)\\1a&HFF&\\u1\\ua&H00&"
    test_name = "custom bands: thickness, font metrics, offsets and rotation";
    render(ctx, U "\\ut4}AAAA", rgba, ctx->frame, -1);
    Ink thin = ink_bounds(ctx->frame);
    verify_half_pixel_band(ctx->frame, thin, 4);
    render(ctx, U "\\ut8\\uy5}AAAA", rgba, ctx->frame, -1);
    Ink thick = ink_bounds(ctx->frame);
    verify_half_pixel_band(ctx->frame, thick, 8);
    VERIFY(abs((thick.b + thick.t) - (thin.b + thin.t) - 10) <= 2);

    /* At the half-pixel phase both edge rows reach the 128 cutoff.
     * A quarter-pixel offset puts just one of them above it. */
    render(ctx, U "\\ut4\\uy0.25}AAAA", rgba, ctx->frame, -1);
    Ink thin_shifted = ink_bounds(ctx->frame);
    VERIFY(thin_shifted.r > thin_shifted.l + 30 && thin_shifted.b - thin_shifted.t == 3);
    VERIFY(thin_shifted.t == thin.t + 1 && thin_shifted.b == thin.b);
    VERIFY(abs(band_opacity(ctx->frame, thin_shifted) - 4 * 255) <= 1);
    render(ctx, U "\\ut8\\uy5.25}AAAA", rgba, ctx->frame, -1);
    Ink thick_shifted = ink_bounds(ctx->frame);
    VERIFY(thick_shifted.b - thick_shifted.t == 7);
    VERIFY(thick_shifted.t == thick.t + 1 && thick_shifted.b == thick.b);
    VERIFY(abs(band_opacity(ctx->frame, thick_shifted) - 8 * 255) <= 1);
    render(ctx, U "\\ut50%}AAAA", rgba, ctx->frame, -1);
    Ink relative = ink_bounds(ctx->frame);
    render(ctx, U "\\ut200%}AAAA", rgba, ctx->frame, -1);
    Ink twice = ink_bounds(ctx->frame);
    VERIFY(relative.r > relative.l && twice.b - twice.t > (relative.b - relative.t) * 3);
    render(ctx, U "\\fnDeco Primary A\\ut100%}AAAA", rgba, ctx->frame, -1);
    Ink another = ink_bounds(ctx->frame);
    VERIFY(another.r > another.l && another.t != relative.t && another.b - another.t != twice.b - twice.t);
    compare(ctx, U "\\ut(2+2)\\uy(-2)\\fscx125\\frz15}AAAA",
                 U "\\ut4\\uy-2\\fscx125\\frz15}AAAA", rgba);
    compare(ctx, U "\\ut4\\uy(1/0)\\ut(inf)\\upad(1e50,-2)\\upad(,10)\\urnd-3}AAAA",
                 U "\\ut4}AAAA", rgba);

    test_name = "custom bands: asymmetric padding, caps, gaps and common bounds";
    compare(ctx, U "\\ut8\\upad10}AAAA", U "\\ut8\\upad(10)}AAAA", rgba);
    render(ctx, U "\\ut4\\upad(-5,10)}AAAA", rgba, ctx->frame, -1);
    Ink inset = ink_bounds(ctx->frame);
    VERIFY(inset.l == thin.l + 5 && inset.r == thin.r + 10);
    render(ctx, U "\\ut8\\upad(-200,-200)}AAAA", rgba, ctx->frame, -1);
    VERIFY(ink_bounds(ctx->frame).r == -1);
    compare(ctx, U "\\ut8\\upad(-200,-200)}AAAA", "{\\an7\\pos(80,45)\\1a&HFF&}AAAA", rgba);
    render(ctx, U "\\ut12\\urnd6\\upad4}AAAA", rgba, ctx->frame, -1);
    Ink cap = ink_bounds(ctx->frame);
    VERIFY(cap.l < thin.l && cap.r > thin.r);
    VERIFY(pixel(ctx->frame, cap.l, cap.t)[3] < 128);
    for (int x = cap.l + 8; x <= cap.r - 8; x++)
        VERIFY(pixel(ctx->frame, x, cap.t + 2)[3] > 192);
    compare(ctx, U "\\ut12\\urnd6\\upad4}AAAA", U "\\ut12\\urnd6\\upad4}AA{\\uc&HFFFFFF&}AA", rgba);
    render(ctx, U "\\ut8\\upad3}AA{\\u0}AA{\\u1}AA", rgba, ctx->frame, -1);
    Ink gap = ink_bounds(ctx->frame);
    VERIFY(gap.r > gap.l + 60 && !pixel(ctx->frame, (gap.l + gap.r) / 2, gap.t + 1)[3]);
    render(ctx, U "\\ut6\\ule1\\upad(5,10)}AAAA\\NA", rgba, ctx->frame, -1);
    Ink extent = ink_bounds(ctx->frame);
    VERIFY(extent.l == thin.l - 5 && extent.r == thin.r + 10);
    VERIFY(pixel(ctx->frame, extent.r - 1, extent.b - 1)[3] > 192);
    /* Multi-glyph shaped clusters (e.g. Myanmar) must keep \ule1 bounds on
     * advanced decoration bands for both right- and left-side extensions. */
    render(ctx, "{\\an7\\pos(40,40)\\fnNoto Sans Myanmar\\fs32\\bord0\\1a&HFF&\\u1\\ua&H00&\\ut4\\ule1\\uc&H0000FF&}"
        "ဦးတည်ရာ\\Nပွဲတော်မှာ သုံးမယ့်ပိုက်ဆံ", rgba, ctx->frame, -1);
    Ink myanmar_r = ink_bounds(ctx->frame);
    VERIFY(myanmar_r.r > myanmar_r.l + 150);
    VERIFY(pixel(ctx->frame, myanmar_r.r - 2, myanmar_r.t + 2)[3] > 192);
    render(ctx, "{\\an9\\pos(600,40)\\fnNoto Sans Myanmar\\fs32\\bord0\\1a&HFF&\\u1\\ua&H00&\\ut4\\ule1\\uc&H0000FF&}"
        "လက်ရှိငွေ\\Nပွဲတော်မှာ သုံးမယ့်ပိုက်ဆံ", rgba, ctx->frame, -1);
    Ink myanmar_l = ink_bounds(ctx->frame);
    VERIFY(myanmar_l.r > myanmar_l.l + 150);
    VERIFY(pixel(ctx->frame, myanmar_l.l + 2, myanmar_l.t + 2)[3] > 192);

    test_name = "custom bands: independent paint, stroke, gradients and order";
    render(ctx, U "\\ut5\\uc&HFFFFFF&\\ubord3\\ubc&HFF0000&"
        "\\s1\\st5\\sc&H0000FF&\\sa&H00&\\sbord0}AAAA", rgba, ctx->frame, -1);
    VERIFY(chroma_count(ctx->frame, 0) > 100 && chroma_count(ctx->frame, 2) > 100);
    render(ctx, U "\\ut5\\uc&HFFFFFF&\\ubord3\\ubc&HFF0000&\\uba&HFF&"
        "\\s1\\st5\\sc&H0000FF&\\sa&HFF&\\sbord0}AAAA", rgba, ctx->frame, -1);
    VERIFY(chroma_count(ctx->frame, 0) == 0 && chroma_count(ctx->frame, 2) == 0);
    compare(ctx, U "\\ut12\\usep0\\urnd5}AAAA", U "\\ut12\\usep1\\urnd5}AAAA", rgba);
    render(ctx, U "\\ut4\\uc&H0000FF&\\5c&HFF0000&\\5a&HFF&}AAAA", rgba, ctx->frame, -1);
    VERIFY(chroma_count(ctx->frame, 0) > 100 && chroma_count(ctx->frame, 2) == 0);
    render(ctx, "{\\an7\\pos(80,45)\\s1\\st18\\sc&H0000FF&\\slayer1}AAAA",
           rgba, ctx->frame, -1);
    render(ctx, "{\\an7\\pos(80,45)\\s1\\st18\\sc&H0000FF&\\slayer2}AAAA",
           rgba, ctx->reference, -1);
    VERIFY(chroma_count(ctx->reference, 0) > chroma_count(ctx->frame, 0));
    render(ctx, "{\\an7\\pos(80,45)\\u1\\bord3}AAAA", rgba, ctx->reference, -1);
    render(ctx, "{\\an7\\pos(80,45)\\u1\\bord3\\usep1}AAAA", rgba, ctx->frame, -1);
    VERIFY(memcmp(ctx->frame, ctx->reference, W * H * 4));
    compare(ctx, "{\\an7\\pos(80,45)\\u1\\bord3\\usep0}AAAA",
                 "{\\an7\\pos(80,45)\\u1\\bord3}AAAA", rgba);
    if (rgba) {
        const char *solid = U "\\ut6\\upad(5,8)\\urnd3\\uc&HFF0000&\\ubord2}AAAA";
        render(ctx, solid, false, ctx->frame, -1);
        render(ctx, solid, true, ctx->reference, -1);
        VERIFY(!memcmp(ctx->frame, ctx->reference, W * H * 4));
        render(ctx, U "\\ut8\\ugrd(0,&H0000FF&,&HFF0000&)\\1grd(90,&H00FF00&,&H00FF00&)}AAAAAA",
               true, ctx->frame, -1);
        VERIFY(chroma_count(ctx->frame, 0) > 20 && chroma_count(ctx->frame, 2) > 20 &&
               chroma_count(ctx->frame, 1) == 0);
        ASS_Track *gradient = make_track(ctx, U "\\ut8\\ugrd(0,&H0000FF&,&HFF0000&)}AAAAAA");
        ASS_RenderResult result = ass_render_frame_auto(ctx->renderer, gradient, 10, NULL);
        VERIFY(result.use_rgba && result.imgs_rgba && ass_track_has_rgba(gradient));
        ass_render_result_free(&result);
        ass_free_track(gradient);
    }

    test_name = "custom bands: metadata, resets, animation and clipping";
    const char *meta =
        "Comment: 0,0:00:00.00,0:00:00.00,Default,,0,0,0,mangetsu-style,{\\ut6\\upad($dur/500)\\uc&H0000FF&\\ule1}\n"
        "Comment: 0,0:00:00.00,0:00:00.00,Other,,0,0,0,mangetsu-style,{\\ut9\\upad2\\uc&HFF0000&}\n";
    const char *texts[][2] = {
        { U "}AAAA\\NA", U "\\ut6\\upad10\\uc&H0000FF&\\ule1}AAAA\\NA" },
        { U "\\ule0\\ule}AAAA\\NA", U "\\ut6\\upad10\\uc&H0000FF&\\ule1}AAAA\\NA" },
        { U "\\upad0}AAAA", U "\\ut6\\uc&H0000FF&\\upad0}AAAA" },
        { U "\\upad30\\upad\\ut15\\ut\\uc&HFF0000&\\uc}AAAA",
          U "\\ut6\\upad10\\uc&H0000FF&}AAAA" },
        { "{\\an7\\pos(80,45)\\upad90\\r\\1a&HFF&\\u1\\ua&H00&}AAAA",
          U "\\ut6\\upad10\\uc&H0000FF&}AAAA" },
        { "{\\an7\\pos(80,45)\\rOther\\1a&HFF&\\u1\\ua&H00&}AAAA",
          U "\\ut9\\upad2\\uc&HFF0000&}AAAA" },
        { "{\\an7\\pos(80,45)}AAAA", "{\\an7\\pos(80,45)}AAAA" },
    };
    for (size_t i = 0; i < sizeof(texts) / sizeof(*texts); i++) {
        ASS_Track *track = make_track_with_metadata(ctx, meta, texts[i][0]);
        capture(ctx, track, rgba, 100, ctx->frame, -1);
        ass_free_track(track);
        render(ctx, texts[i][1], rgba, ctx->reference, -1);
        VERIFY(!memcmp(ctx->frame, ctx->reference, W * H * 4));
    }
    ASS_Track *track = make_track(ctx, U "\\ut4\\upad0\\uc&H0000FF&"
        "\\t(0,1000,\\ut12\\upad(8,16)\\uy6\\uc&HFF0000&)}AAAA");
    capture(ctx, track, rgba, 500, ctx->frame, -1);
    render(ctx, U "\\ut8\\upad(4,8)\\uy3\\uc&H800080&}AAAA", rgba, ctx->reference, -1);
    Ink animated = ink_bounds(ctx->frame), expected = ink_bounds(ctx->reference);
    VERIFY(animated.l == expected.l && animated.r == expected.r &&
           animated.t == expected.t && animated.b == expected.b);
    VERIFY(pixel(ctx->frame, (animated.l + animated.r) / 2, animated.t + 2)[2] >= 120);
    ass_free_track(track);
    render(ctx, U "\\ut8\\clip(90,0,110,360)}AAAA", rgba, ctx->frame, -1);
    Ink clipped = ink_bounds(ctx->frame);
    VERIFY(clipped.l == 90 && clipped.r == 109);
    compare(ctx, "{\\an7\\pos(80,45)\\box1\\u1\\ut19\\uy30\\upad(60,40)\\ua&HFF&}AAAA\\NAA",
                 "{\\an7\\pos(80,45)\\box1}AAAA\\NAA", rgba);
    #undef U
}

static void fingerprint_legacy(Context *ctx)
{
    test_name = "legacy fingerprint";
    const char *cases[] = {
        LEGACY RECT "{\\p0}",
        "{\\an5\\pos(150,150)\\p3\\pbo3\\bord5\\2bs1\\shad4\\blur.5}"
        "m -30 -20 b 300 -80 390 120 390 200 l 10 215 "
        "{\\1c&H0000FF&}m 0 0 s 50 50 150 10 150 100 p 50 100 c{\\p0}ACA",
        "{\\an8\\pos(200,80)\\p1\\iclip(m 180 90 l 205 90 200 120 180 120)}" RECT,
        "{\\an7\\pos(50,40)\\u1\\s1\\bord1\\q2\\box1}ACCA\\N{\\fs20}ACA",
        "{\\an8\\p1\\bord1\\1grd(0,&H0000FF&,&HFF0000&)}" RECT
        "{\\c&H00FF00&}m 40 30 l 60 30 60 50 40 50{\\p0}",
        "{\\u1\\s1\\ule1\\sle1\\5c&HAA3377&\\5a&H80&\\bord2\\shad3}AACCAA\\N{\\fs18}ACA",
        "{\\an8\\box1\\u1\\ule1\\5grd(0,&H0000FF&,&HFF0000&)}AAAACC\\NAC",
        "{\\u1\\ule1\\col1}AAAA|AC\\NA|AACCA",
        "{\\u1\\s1\\t(2000,3000,\\ule1\\sle1)}AAAA\\NA",
    };
    uint64_t hash = UINT64_C(14695981039346656037);
    for (int rgba = 0; rgba < 2; rgba++)
        for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
            render(ctx, cases[i], rgba, ctx->frame, -1);
            for (size_t j = 0; j < W * H * 4; j++)
                hash = (hash ^ ctx->frame[j]) * UINT64_C(1099511628211);
        }
    printf("%016" PRIx64 "\n", hash);
}

int main(int argc, char **argv)
{
    test_name = "font and renderer initialization";
    bool legacy = argc == 5 && !strcmp(argv[4], "--legacy");
    CHECK(argc == 1 || argc == 4 || legacy);
    Context ctx = {0};
    ctx.library = ass_library_init();
    CHECK(ctx.library);
    ass_set_message_cb(ctx.library, quiet, NULL);
    const char *fonts[3] = {
        "decoration-primary-b.ttf", "NotoSansMyanmar-Regular.ttf", "native-vertical-furi.ttf"
    };
    const char *dir = getenv("MODERN_DRAWING_FONT_DIR");
    for (int i = 0; i < 3; i++) {
        if (argc != 1) {
            add_font(ctx.library, argv[i + 1]);
        } else {
            char path[4096];
            int n = snprintf(path, sizeof(path), "%s/%s", dir ? dir : "test/fonts", fonts[i]);
            CHECK(n > 0 && n < (int) sizeof(path));
            add_font(ctx.library, path);
        }
    }
    if (argc > 1) {
        const char *slash = strrchr(argv[1], '/');
        const char *backslash = strrchr(argv[1], '\\');
        if (backslash && (!slash || backslash > slash))
            slash = backslash;
        char font[4096];
        int len = slash ? (int) (slash + 1 - argv[1]) : 0;
        int n = snprintf(font, sizeof(font), "%.*sdecoration-primary-a.ttf", len, argv[1]);
        CHECK(n > 0 && n < (int) sizeof(font));
        add_font(ctx.library, font);
    } else {
        char font[4096];
        int n = snprintf(font, sizeof(font), "%s/decoration-primary-a.ttf", dir ? dir : "test/fonts");
        CHECK(n > 0 && n < (int) sizeof(font));
        add_font(ctx.library, font);
    }
    ctx.renderer = ass_renderer_init(ctx.library);
    CHECK(ctx.renderer);
    ass_set_fonts(ctx.renderer, NULL, "Deco Primary B", ASS_FONTPROVIDER_NONE, NULL, 1);
    ass_set_frame_size(ctx.renderer, W, H);
    ass_set_storage_size(ctx.renderer, W, H);
    ctx.frame = malloc(W * H * 4);
    ctx.reference = malloc(W * H * 4);
    CHECK(ctx.frame && ctx.reference);
    if (legacy)
        fingerprint_legacy(&ctx);
    else
        for (int rgba = 0; rgba < 2; rgba++) {
            drawings(&ctx, rgba);
            decorations(&ctx, rgba);
            advanced_decorations(&ctx, rgba);
        }
    free(ctx.frame);
    free(ctx.reference);
    ass_renderer_done(ctx.renderer);
    ass_library_done(ctx.library);
    return failures != 0;
}
