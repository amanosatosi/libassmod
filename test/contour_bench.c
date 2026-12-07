/* Linux Actions driver. Input is a sequence of height, time, script length
 * and optional replacement script. A zero length keeps the current track. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "ass.h"

static void quiet(int level, const char *fmt, va_list args, void *data) {}

static double seconds(clockid_t id)
{
    struct timespec t;
    clock_gettime(id, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

static void dump(ASS_ImageRGBA *list)
{
    for (; list; list = list->next) {
        int meta[] = {1, list->dst_x, list->dst_y, list->w, list->h, list->type};
        fwrite(meta, sizeof(meta), 1, stdout);
        for (int y = 0; y < list->h; y++)
            fwrite(list->rgba + y * list->stride, 4, list->w, stdout);
    }
    int end = 0;
    fwrite(&end, sizeof(end), 1, stdout);
}

int main(int argc, char **argv)
{
    if (argc != 3) return 1;
    int fresh = !strcmp(argv[1], "fresh");
    int check = fresh || !strcmp(argv[1], "check");
    ASS_Library *lib = ass_library_init();
    if (!lib) return 1;
    ass_set_message_cb(lib, quiet, NULL);
    FILE *f = fopen(argv[2], "rb");
    if (!f || fseek(f, 0, SEEK_END)) return 1;
    long n = ftell(f);
    if (n <= 0 || n > 10000000) return 1;
    rewind(f);
    char *data = malloc(n);
    if (!data || fread(data, 1, n, f) != n) return 1;
    ass_add_font(lib, argv[2], data, n);
    free(data);
    fclose(f);
    ASS_Renderer *r = NULL;
    ASS_Track *track = NULL;
    char script[65536];
    int height, now, len, timed, last_len = 0;
    while (scanf("%d %d %d %d", &height, &now, &len, &timed) == 4) {
        if (getchar() != '\n' || len < 0 || len >= sizeof(script)) return 1;
        if (len) {
            if (fread(script, 1, len, stdin) != len) return 1;
            script[len] = 0;
            last_len = len;
        }
        if (fresh || !strcmp(argv[1], "cold")) {
            if (r) ass_renderer_done(r);
            r = NULL;
        }
        if (!r) {
            r = ass_renderer_init(lib);
            if (!r) return 1;
            ass_set_fonts(r, NULL, "Pixel Operator Mono", ASS_FONTPROVIDER_NONE, NULL, 1);
        }
        if (len || fresh) {
            if (track) ass_free_track(track);
            track = ass_read_memory(lib, script, last_len, NULL);
            if (!track || !track->n_events) return 1;
        }
        double cpu = seconds(CLOCK_PROCESS_CPUTIME_ID), t = seconds(CLOCK_MONOTONIC);
        ass_set_frame_size(r, height * 16 / 9, height);
        ass_set_storage_size(r, height * 16 / 9, height);
        ASS_ImageRGBA *list = ass_render_frame_rgba(r, track, now, NULL);
        if (!list) return 2;
        if (check) dump(list);
        ass_free_images_rgba(list);
        if (timed && !check) {
            double ms = (seconds(CLOCK_MONOTONIC) - t) * 1000;
            printf("%.6f %.6f\n", ms, (seconds(CLOCK_PROCESS_CPUTIME_ID) - cpu) * 1000);
        }
    }
    if (!track || !feof(stdin)) return 1;
    ass_free_track(track);
    ass_renderer_done(r);
    ass_library_done(lib);
    if (!check) {
        // ru_maxrss may include the Python launcher's pre-exec high water.
        FILE *status = fopen("/proc/self/status", "r");
        char line[256];
        long peak = 0;
        if (!status) return 1;
        while (fgets(line, sizeof(line), status))
            if (sscanf(line, "VmHWM: %ld", &peak) == 1) break;
        fclose(status);
        if (!peak) return 1;
        printf("%ld\n", peak);
    }
    return fflush(stdout) || ferror(stdout);
}
