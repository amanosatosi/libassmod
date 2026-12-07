/* Differential test driver for the pinned and candidate static libraries.
 * Exercise clipped domains, halo crossings, equal-height runs and reuse with
 * varying padding. Compare the complete depth/thickness fields in CI. */
#include "config.h"
#include "ass_bitmap.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t seed = 17;
static unsigned next_value(void)
{
    seed = seed * 1664525u + 1013904223u;
    return seed >> 16;
}

int main(void)
{
#ifdef TEST_BOUNDARY_CACHE
    BorderBoundaryCache cache = {0};
    BorderDepthScratch scratch = {.cache = &cache, .limit = 256 * 1024};
#else
    BorderDepthScratch scratch = {0};
#endif
    for (int trial = 0; trial < 512; trial++) {
        int w = 1 + next_value() % 161, h = 1 + next_value() % 80;
        ASS_Rect bounds = {.x_min = -5, .y_min = 17, .x_max = w - 5, .y_max = h + 17};
        Bitmap masks[2] = {0};
        for (int m = 0; m < 2; m++) {
            Bitmap *bm = masks + m;
            bm->left = bounds.x_min - 2 + (int) (next_value() % 5);
            bm->top = bounds.y_min - 2 + (int) (next_value() % 5);
            bm->w = w + 3;
            bm->h = h + 3;
            bm->stride = w + 16;
            bm->buffer = calloc(bm->stride, bm->h);
            if (!bm->buffer) return 1;
            for (int y = 0; y < bm->h; y++) {
                uint8_t *row = bm->buffer + y * bm->stride;
                if (y && y % (1 + trial % 17)) {
                    memcpy(row, row - bm->stride, bm->w);
                    continue;
                }
                for (int x = 0; x < bm->w; x++)
                    row[x] = trial % 13 == 0 ? m * 255 :
                        x && x % (1 + trial % 11) ? row[x - 1] : next_value() & 255;
            }
        }
        for (int pass = 0; pass < 4; pass++) {
            if (pass == 3)
                masks[0].buffer[(h / 2) * masks[0].stride + w / 2] ^= 255;
            BorderDepthMap *map = ass_border_depth_map(masks, masks + 1, bounds, &scratch);
            if (!map || fwrite(map->pixels, sizeof(*map->pixels), w * h, stdout) != w * h)
                return 1;
            ass_free_border_depth_maps(map);
        }
        free(masks[0].buffer);
        free(masks[1].buffer);
    }
#ifdef TEST_BOUNDARY_CACHE
    if (!cache.count || cache.bytes > scratch.limit) return 1;
    ass_clear_border_boundaries(&cache);
#endif
    free(scratch.data);
    return fflush(stdout) || ferror(stdout);
}
