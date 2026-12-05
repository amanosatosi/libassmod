/* SPDX-License-Identifier: ISC */
#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "ass.h"
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

enum { SAMPLES = 600, WARMUP = 60 };
enum { LEGACY, RGBA, AUTO };
enum { ENGLISH, JAPANESE, BURMESE, BOTH, TYPING, COLOR, POSITION,
       FONT_SIZE, BORDER, SHADOW, UNCHANGED, CLIPPED, KARAOKE, MIXED, WORKLOADS };

static const char *const names[] = {
    "english", "japanese", "burmese", "burmese+japanese", "typing",
    "color+alpha", "position", "font-size", "border", "shadow", "unchanged",
    "clipped", "karaoke", "mixed",
};
static const char script[] =
    "[Script Info]\nScriptType: v4.00+\nPlayResX: 1280\nPlayResY: 720\n"
    "[V4+ Styles]\n"
    "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
    "BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
    "BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
    "Style: Default,Noto Sans,42,&H00FFFFFF,&H0000FFFF,&H00242A30,&H80000000,"
    "0,0,0,0,100,100,0,0,1,2,2,2,20,20,26,1\n"
    "[Events]\n"
    "Format: Layer,Start,End,Style,Name,MarginL,MarginR,MarginV,Effect,Text\n"
    "Dialogue: 0,0:00:00.00,0:00:03.00,Default,,0,0,0,,See you tomorrow.\n"
    "Dialogue: 0,0:00:00.00,0:00:03.00,Default,,0,0,0,,Placeholder\n";

#ifdef COUNT_ALLOCATIONS
static uint64_t allocations, bytes;
static int count_allocations;
void *__real_malloc(size_t);
void *__real_calloc(size_t, size_t);
void *__real_realloc(void *, size_t);
void *__wrap_malloc(size_t size)
{
    void *ptr = __real_malloc(size);
    if (count_allocations && ptr) {
        allocations++;
        bytes += size;
    }
    return ptr;
}
void *__wrap_calloc(size_t count, size_t size)
{
    void *ptr = __real_calloc(count, size);
    if (count_allocations && ptr) {
        allocations++;
        bytes += count * size;
    }
    return ptr;
}
void *__wrap_realloc(void *old, size_t size)
{
    void *ptr = __real_realloc(old, size);
    if (count_allocations && ptr) {
        allocations++;
        bytes += size;
    }
    return ptr;
}
#endif

static double timestamp(int cpu)
{
#ifdef _WIN32
    if (cpu) {
        ULONG64 cycles;
        QueryThreadCycleTime(GetCurrentThread(), &cycles);
        return (double) cycles;
    }
    static LARGE_INTEGER frequency;
    if (!frequency.QuadPart)
        QueryPerformanceFrequency(&frequency);
    LARGE_INTEGER ticks;
    QueryPerformanceCounter(&ticks);
    return (double) ticks.QuadPart * 1e6 / frequency.QuadPart;
#else
    struct timespec ts;
    clock_gettime(cpu ? CLOCK_THREAD_CPUTIME_ID : CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec * 1e-3;
#endif
}

#ifdef PROFILE_STAGES
enum { STAGES = 6 };
struct DialogueScope { double start; int stage, parent; };
static double stage_time[STAGES];
static int profile_stages, parent_stage = -1;

struct DialogueScope dialogue_stage_enter(int stage)
{
    if (!profile_stages)
        return (struct DialogueScope) {0, -1, -1};
    struct DialogueScope scope = {timestamp(0), stage, parent_stage};
    parent_stage = stage;
    return scope;
}

void dialogue_stage_finish(struct DialogueScope *scope)
{
    if (scope->stage < 0)
        return;
    double elapsed = timestamp(0) - scope->start;
    stage_time[scope->stage] += elapsed;
    if (scope->parent >= 0)
        stage_time[scope->parent] -= elapsed;
    parent_stage = scope->parent;
}
#endif

static int compare(const void *a, const void *b)
{
    double first = *(const double *) a, second = *(const double *) b;
    return (first > second) - (first < second);
}

static int add_font(ASS_Library *library, const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return 0;
    fseek(file, 0, SEEK_END);
    long length = ftell(file);
    rewind(file);
    char *font = length > 0 && length <= INT32_MAX ? malloc(length) : NULL;
    int ok = font && fread(font, 1, length, file) == (size_t) length;
    fclose(file);
    if (ok)
        ass_add_font(library, path, font, (int) length);
    free(font);
    return ok;
}

static void set_text(char *text, int kind, int i)
{
    const char *english = "See you tomorrow.";
    const char *japanese = "{\\fnNoto Sans CJK JP}明日また会いましょう。";
    const char *burmese = "{\\fnNoto Sans Myanmar}မနက်ဖြန် ပြန်တွေ့မယ်။";
    int step = i % 12;
    switch (kind) {
    case JAPANESE: strcpy(text, japanese); break;
    case BURMESE:
    case BOTH: strcpy(text, burmese); break;
    case TYPING:
        snprintf(text, 256, "%.*s", 6 + (step < 6 ? step : 12 - step), english);
        break;
    case COLOR:
        snprintf(text, 256, "{\\1c&H%06X&\\1a&H%02X&}%s",
                 (unsigned) ((i * 87211) & 0xffffff), (unsigned) (i % 128), english);
        break;
    case POSITION: snprintf(text, 256, "{\\pos(%d,620)}%s", 610 + step, english); break;
    case FONT_SIZE: snprintf(text, 256, "{\\fs%d}%s", 35 + step, english); break;
    case BORDER: snprintf(text, 256, "{\\bord%.1f}%s", 1 + step * 0.2, english); break;
    case SHADOW: snprintf(text, 256, "{\\shad%.1f}%s", 1 + step * 0.2, english); break;
    case CLIPPED: strcpy(text, "{\\iclip(571,640,710,675)\\1a&H77&}See you tomorrow."); break;
    case KARAOKE: strcpy(text, "{\\kf70}See {\\kf45}you {\\kf50}tomorrow."); break;
    default: strcpy(text, english); break;
    }
}

static uint64_t hash_bytes(uint64_t hash, const uint8_t *data, size_t size)
{
    for (size_t i = 0; i < size; i++)
        hash = (hash ^ data[i]) * UINT64_C(1099511628211);
    return hash;
}

static uint64_t hash_legacy(uint64_t hash, ASS_Image *image)
{
    for (; image; image = image->next) {
        int rect[] = {image->w, image->h, image->dst_x, image->dst_y, image->type};
        hash = hash_bytes(hash, (const uint8_t *) rect, sizeof(rect));
        hash = hash_bytes(hash, (const uint8_t *) &image->color, sizeof(image->color));
        for (int y = 0; y < image->h; y++)
            hash = hash_bytes(hash, image->bitmap + (size_t) y * image->stride, image->w);
    }
    return hash;
}

#ifdef MANGETSU
static uint64_t hash_rgba(uint64_t hash, ASS_ImageRGBA *image)
{
    for (; image; image = image->next) {
        int rect[] = {image->w, image->h, image->dst_x, image->dst_y, image->type};
        hash = hash_bytes(hash, (const uint8_t *) rect, sizeof(rect));
        for (int y = 0; y < image->h; y++)
            hash = hash_bytes(hash, image->rgba + (size_t) y * image->stride, image->w * 4);
    }
    return hash;
}

/* Scalar source-over reference for the ordinary, already clipped RGBA tiles
 * in the timing workloads. Run without tile validation or sidecar dispatch. */
static void compose_rgba_reference(ASS_ImageRGBA *image, uint8_t *frame, int stride)
{
    for (; image; image = image->next)
        for (int y = 0; y < image->h; y++) {
            const uint8_t *src = image->rgba + (size_t) y * image->stride;
            uint8_t *dst = frame + (size_t) (image->dst_y + y) * stride + image->dst_x * 4;
            for (int x = 0; x < image->w; x++, src += 4, dst += 4) {
                unsigned inv = 255 - src[3];
                dst[0] = src[2] + dst[0] * inv / 255;
                dst[1] = src[1] + dst[1] * inv / 255;
                dst[2] = src[0] + dst[2] * inv / 255;
                dst[3] = 0;
            }
        }
}
#endif

static void compose_legacy(ASS_Image *image, uint8_t *frame, int stride)
{
    for (; image; image = image->next) {
        if (!image->w || !image->h)
            continue;
        unsigned opacity = 255 - (image->color & 255);
        for (int y = 0; y < image->h; y++) {
            const uint8_t *mask = image->bitmap + (size_t) y * image->stride;
            uint8_t *out = frame + (size_t) (image->dst_y + y) * stride + 4 * image->dst_x;
            for (int x = 0; x < image->w; x++, out += 4) {
                unsigned alpha = mask[x] * opacity / 255;
                for (int c = 0; c < 3; c++) {
                    unsigned color = (image->color >> (8 * (c + 1))) & 255;
                    out[c] = (uint8_t) (color * alpha / 255 + out[c] * (255 - alpha) / 255);
                }
                out[3] = 0;
            }
        }
    }
}

static int run(ASS_Library *library, int mode, int kind, int width, int height,
               int verify, int scalar)
{
#ifndef MANGETSU
    (void) scalar;
#endif
    ASS_Renderer *renderer = ass_renderer_init(library);
    char header[sizeof(script)];
    memcpy(header, script, sizeof(script));
    ASS_Track *track = ass_read_memory(library, header, sizeof(header) - 1, NULL);
    uint8_t *frame = calloc((size_t) width * height, 4);
    if (!renderer || !track || track->n_events != 2 || !frame)
        return 0;
    ass_set_frame_size(renderer, width, height);
    ass_set_storage_size(renderer, width, height);
    ass_set_fonts(renderer, NULL, "Noto Sans", ASS_FONTPROVIDER_NONE, NULL, 0);
    ASS_Event *event = &track->events[0];
    ASS_Event *second = &track->events[1];
    char *original = event->Text, *original_second = second->Text;
    char text[256], text_second[256];
    set_text(text_second, JAPANESE, 0);
    event->Text = text;
    second->Text = text_second;
    if (kind == MIXED) {
        strcpy(text_second, "{\\2bs3\\2bgrd(45,&HFF0000&,&H0000FF&)\\1grd(45,&HFFFFFF&,&H0044FF&)}Gradient");
        /* Force the second rendered event to paint first after collision. */
        event->ReadOrder = 1;
        second->ReadOrder = 0;
    } else if (kind != BOTH) {
        second->Duration = 0;
    }
    double wall[SAMPLES], cpu[SAMPLES], compose[SAMPLES];
    double render_sum = 0;
    uint64_t hash = UINT64_C(14695981039346656037);
#ifdef COUNT_ALLOCATIONS
    allocations = bytes = 0;
#endif
    int samples = verify ? 12 : SAMPLES;
    for (int i = verify ? 0 : -WARMUP; i < samples; i++) {
        set_text(text, kind, i + WARMUP);
        ASS_Image *legacy = NULL;
#ifdef MANGETSU
        ASS_ImageRGBA *rgba = NULL;
#endif
#ifdef COUNT_ALLOCATIONS
        count_allocations = !verify && i >= 0;
#endif
#ifdef PROFILE_STAGES
        profile_stages = !verify && i >= 0;
#endif
        double cpu_start = timestamp(1);
        double start = timestamp(0);
#ifdef MANGETSU
        if (mode == RGBA)
            rgba = ass_render_frame_rgba(renderer, track, 500, NULL);
        else if (mode == AUTO) {
            ASS_RenderResult result = ass_render_frame_auto(renderer, track, 500, NULL);
            rgba = result.imgs_rgba;
            legacy = result.imgs;
        } else
#endif
            legacy = ass_render_frame(renderer, track, 500, NULL);
        double rendered = timestamp(0);
        double cpu_end = timestamp(1);
#ifdef PROFILE_STAGES
        profile_stages = 0;
#endif
#ifdef COUNT_ALLOCATIONS
        count_allocations = 0;
#endif
        if (verify) {
#ifdef MANGETSU
            if (rgba)
                hash = hash_rgba(hash, rgba);
            else
#endif
                hash = hash_legacy(hash, legacy);
        }
        double compose_start = timestamp(0);
#ifdef MANGETSU
        if (rgba) {
            if (scalar)
                compose_rgba_reference(rgba, frame, width * 4);
            else if (ass_composite_images_bgra(rgba, frame, width, height, width * 4))
                return 0;
        } else
#endif
            compose_legacy(legacy, frame, width * 4);
        double composed = timestamp(0);
#ifdef MANGETSU
        ass_free_images_rgba(rgba);
#endif
        if (i >= 0 && !verify) {
            wall[i] = rendered - start;
            render_sum += wall[i];
            cpu[i] = cpu_end - cpu_start;
            compose[i] = composed - compose_start;
        }
#ifdef MANGETSU
        if (!legacy && !rgba)
#else
        if (!legacy)
#endif
            return 0;
    }
    const char *mode_name = mode == RGBA ? "rgba" : mode == AUTO ? "auto" : "legacy";
    if (verify) {
        printf("%s,%d,%s,%016" PRIx64 "\n", mode_name, height, names[kind], hash);
    } else {
        qsort(wall, SAMPLES, sizeof(*wall), compare);
        qsort(cpu, SAMPLES, sizeof(*cpu), compare);
        qsort(compose, SAMPLES, sizeof(*compose), compare);
        printf("%s,%d,%s,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f",
               mode_name, height, names[kind], wall[299], wall[569], wall[593],
               cpu[299], cpu[569], cpu[593], compose[299], compose[569], compose[593]);
#ifdef COUNT_ALLOCATIONS
        printf(",%.3f,%.3f", (double) allocations / SAMPLES, (double) bytes / SAMPLES);
#else
        printf(",,");
#endif
#ifdef PROFILE_STAGES
        for (int stage = 0; stage < STAGES; stage++) {
            printf(",%.3f", stage_time[stage] / SAMPLES);
            render_sum -= stage_time[stage];
            stage_time[stage] = 0;
        }
        printf(",%.3f", render_sum / SAMPLES);
#else
        (void) render_sum;
#endif
        putchar('\n');
    }
    event->Text = original;
    second->Text = original_second;
    free(frame);
    ass_free_track(track);
    ass_renderer_done(renderer);
    return 1;
}

static void quiet(int level, const char *fmt, va_list args, void *data)
{
    (void) level;
    (void) fmt;
    (void) args;
    (void) data;
}

int main(int argc, char **argv)
{
    if (argc != 6)
        return 2;
    ASS_Library *library = ass_library_init();
    if (!library)
        return 1;
    ass_set_message_cb(library, quiet, NULL);
    for (int i = 3; i < argc; i++)
        if (!add_font(library, argv[i])) {
            fprintf(stderr, "Could not load %s\n", argv[i]);
            return 1;
        }
    int verify = !strcmp(argv[1], "verify");
    int scalar = !strcmp(argv[1], "scalar");
    int mode = !strcmp(argv[2], "rgba") ? RGBA : !strcmp(argv[2], "auto") ? AUTO : LEGACY;
    if (!verify) {
        fputs("api,height,workload,median_us,p95_us,p99_us,cpu_median,cpu_p95,cpu_p99,"
              "composition_median_us,composition_p95_us,composition_p99_us,allocations,bytes", stdout);
#ifdef PROFILE_STAGES
        fputs(",parsing_us,shaping_us,layout_us,raster_us,mask_paint_us,rgba_paint_us,other_us", stdout);
#endif
        putchar('\n');
    }
    const int heights[] = {720, 1080, 2160};
    for (int i = 0; i < 3; i++)
        for (int kind = 0; kind < (verify ? WORKLOADS : UNCHANGED + 1); kind++)
            if (!run(library, mode, kind, heights[i] * 16 / 9, heights[i], verify, scalar)) {
                fprintf(stderr, "%s at %dp failed\n", names[kind], heights[i]);
                return 1;
            }
    ass_library_done(library);
    return 0;
}
