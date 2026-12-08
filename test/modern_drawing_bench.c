/* Benchmark the public RGBA API with the same harness in both releases. */
#define _POSIX_C_SOURCE 200809L
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/resource.h>

#include "ass.h"

static int measure;
static uint64_t allocations;
void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *p, size_t size);

void *__wrap_malloc(size_t size)
{
    allocations += measure;
    return __real_malloc(size);
}
void *__wrap_calloc(size_t count, size_t size)
{
    allocations += measure;
    return __real_calloc(count, size);
}
void *__wrap_realloc(void *p, size_t size)
{
    allocations += measure;
    return __real_realloc(p, size);
}

#define RECT "m 0 0 l 240 0 240 130 0 130"
#define CURVES "m 0 90 b 20 50 40 36 60 20 95 25 150 -10 180 20 220 48 240 80 240 105 l 210 140 60 140"
#define PAINT "\\bord4\\2bs5\\3bs5\\shad3\\blur.6" \
              "\\1grd(45,&HFF6666&,&H66FFFF&)\\3grd(iso,&H000000&,&HFF8822&)"

static const struct {
    const char *name, *old_tags, *old_text, *new_tags, *new_text;
} workloads[] = {
    {"legacy", "\\p1\\bord2", CURVES, "\\p1\\bord2", CURVES},
    {"modern", "\\p1\\bord2", RECT, "\\draw1\\bord2", RECT},
    {"multicolor", "\\p1\\1c&H3333FF&", RECT
        "{\\p0}\nDialogue: 1,0:00:00.00,0:00:05.00,Default,,0,0,0,,"
        "{\\an7\\pos(80,75)\\p1\\1c&HFFFF33&}m 0 0 l 130 0 130 65 0 65",
        "\\draw1\\1c&H3333FF&", RECT "{\\1c&HFFFF33&}m 50 35 l 180 35 180 100 50 100"},
    {"holes", "\\p1\\bord3", RECT " m 50 30 l 50 100 180 100 180 30",
        "\\draw1\\bord3", RECT " hm 50 30 hl 180 30 180 100 50 100"},
    {"knockout", "\\p1\\bord4\\shad5\\blur2\\iclip(80,70,210,140)", RECT,
        "\\draw1\\bord4\\shad5\\blur2", RECT " km 50 30 kl 180 30 180 100 50 100"},
    {"curved-knockout",
        "\\p1\\bord4\\shad5\\blur2\\iclip(m 90 100 b 120 70 150 70 180 100 150 130 120 130 90 100)",
        RECT, "\\draw1\\bord4\\shad5\\blur2",
        RECT " km 60 60 kq 105 15 150 60 105 105 60 60"},
    {"curves", "\\p1\\bord3", CURVES,
        "\\draw1\\bord3", "m 0 90 q 30 48 60 20 b 95 25 150 -10 180 20"
                           " a 64 88 20 0 1 240 105 l 210 140 60 140"},
    {"multiborder-gradient", "\\p1" PAINT, CURVES " m 50 82 l 50 105 180 105 180 82",
        "\\draw1" PAINT, CURVES " hm 50 82 hl 180 82 180 105 50 105"},
    {"decorations", "\\u1\\s1", "ACAAAAAACCAACAAA\\NAACAACCAAA\\h\\h\\h\\h\\h\\N"
        "ACCAA\\h\\h\\h\\h\\h\\h\\h\\h\\h\\h\\h\\NACAACCCAACAAA\\h\\h\\h",
        "\\u1\\s1\\ule1\\sle1", "ACAAAAAACCAACAAA\\NAACAACCAAA\\NACCAA\\NACAACCCAACAAA"},
};

static void quiet(int level, const char *fmt, va_list args, void *data)
{
    (void) level; (void) fmt; (void) args; (void) data;
}

static void add_font(ASS_Library *lib, const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file || fseek(file, 0, SEEK_END))
        exit(2);
    long size = ftell(file);
    if (size <= 0 || fseek(file, 0, SEEK_SET))
        exit(2);
    char *data = malloc(size);
    if (!data || fread(data, 1, size, file) != (size_t) size)
        exit(2);
    ass_add_font(lib, path, data, size);
    free(data);
    fclose(file);
}

static ASS_Track *make_track(ASS_Library *lib, const char *tags, const char *drawing,
                            int edit)
{
    char script[8192];
    const char *header =
        "[Script Info]\nScriptType: v4.00+\nPlayResX: 640\nPlayResY: 360\n"
        "ScaledBorderAndShadow: yes\n[V4+ Styles]\n"
        "Format: Name,Fontname,Fontsize,PrimaryColour,SecondaryColour,OutlineColour,BackColour,"
        "Bold,Italic,Underline,StrikeOut,ScaleX,ScaleY,Spacing,Angle,BorderStyle,Outline,Shadow,"
        "Alignment,MarginL,MarginR,MarginV,Encoding\n"
        "Style: Default,Deco Primary B,32,&H00FFFFFF,&H00FFFFFF,&H00000000,&H80000000,"
        "0,0,0,0,100,100,0,0,1,0,0,7,0,0,0,1\n"
        "[Events]\nFormat: Layer,Start,End,Style,Name,MarginL,MarginR,MarginV,Effect,Text\n";
    char edited[4096];
    bool draw_edit = drawing[0] == 'm';
    if (edit > 0 && draw_edit) {
        char *end;
        double x = strtod(drawing + 1, &end);
        int size = snprintf(edited, sizeof(edited), "m %.3f%s", x + edit * 0.125, end);
        if (size <= 0 || size >= (int) sizeof(edited))
            exit(2);
        drawing = edited;
    }
    int n = snprintf(script, sizeof(script), "%s"
        "Dialogue: 0,0:00:00.00,0:00:05.00,Default,,0,0,0,,"
        "{\\an7\\pos(30,40)%s%s}%s\n", header, tags,
        !draw_edit && edit % 2 ? "\\fscx101" : "", drawing);
    if (n <= 0 || n >= (int) sizeof(script))
        exit(2);
    ASS_Track *track = ass_read_memory(lib, script, n, NULL);
    if (!track || !track->n_events)
        exit(2);
    return track;
}

static double milliseconds(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return 1000 * (double) now.tv_sec + 1e-6 * now.tv_nsec;
}

static int compare_double(const void *a, const void *b)
{
    double x = *(const double *) a, y = *(const double *) b;
    return (x > y) - (x < y);
}

int main(int argc, char **argv)
{
    if (argc != 7)
        return 2;
    int height = atoi(argv[3]), frames = atoi(argv[5]);
    if ((height != 1080 && height != 2160) || frames <= 0 || frames > 1000)
        return 2;
    size_t workload = 0;
    while (workload < sizeof(workloads) / sizeof(*workloads) &&
            strcmp(argv[2], workloads[workload].name))
        workload++;
    if (workload == sizeof(workloads) / sizeof(*workloads))
        return 2;
    int width = height * 16 / 9;
    int cold = !strcmp(argv[4], "cold"), edit = !strcmp(argv[4], "edit");
    int modern = !strcmp(argv[6], "candidate");
    ASS_Library *lib = ass_library_init();
    if (!lib)
        return 2;
    ass_set_message_cb(lib, quiet, NULL);
    add_font(lib, argv[1]);
    ASS_Renderer *renderer = ass_renderer_init(lib);
    if (!renderer)
        return 2;
    ass_set_frame_size(renderer, width, height);
    ass_set_storage_size(renderer, width, height);
    ass_set_fonts(renderer, NULL, "Deco Primary B", ASS_FONTPROVIDER_NONE, NULL, 1);
    const char *tags = modern ? workloads[workload].new_tags : workloads[workload].old_tags;
    const char *text = modern ? workloads[workload].new_text : workloads[workload].old_text;
    ASS_Track *track = make_track(lib, tags, text, 0);
    double samples[1000];
    for (int i = -3; i < frames; i++) {
        if (cold) {
            ass_set_frame_size(renderer, width - 1, height);
            ass_set_frame_size(renderer, width, height);
        }
        if (edit) {
            ass_free_track(track);
            track = make_track(lib, tags, text, i + 4);
        }
        measure = i >= 0;
        double start = milliseconds();
        ASS_ImageRGBA *images = ass_render_frame_rgba(renderer, track, 30, NULL);
        double elapsed = milliseconds() - start;
        measure = 0;
        if (!images)
            return 1;
        ass_free_images_rgba(images);
        if (i >= 0)
            samples[i] = elapsed;
    }
    qsort(samples, frames, sizeof(*samples), compare_double);
    double median = (samples[frames / 2] + samples[(frames - 1) / 2]) / 2;
    struct rusage info;
    if (getrusage(RUSAGE_SELF, &info))
        return 2;
    printf("%s,%s,%s,%d,%.4f,%.1f,%.2f,%ld\n", argv[6], argv[2], argv[4], height,
           median, 1000 / median, allocations / (double) frames, info.ru_maxrss);
    ass_free_track(track);
    ass_renderer_done(renderer);
    ass_library_done(lib);
    return 0;
}
