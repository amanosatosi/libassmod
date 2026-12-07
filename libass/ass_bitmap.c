/*
 * Copyright (C) 2006 Evgeniy Stepanov <eugeni.stepanov@gmail.com>
 * Copyright (C) 2011 Grigori Goronzy <greg@chown.ath.cx>
 * Copyright (c) 2011-2014, Yu Zhuohuang <yuzhuohuang@qq.com>
 *
 * This file is part of libass.
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include "config.h"
#include "ass_compat.h"

#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdbool.h>
#include <assert.h>
#include <ft2build.h>
#include FT_GLYPH_H
#include FT_OUTLINE_H

#include "ass_utils.h"
#include "ass_outline.h"
#include "ass_bitmap.h"
#include "ass_render.h"


typedef struct {
    int index, end;
    float height, start;
} BorderDistanceSite;

/* Include the one-pixel halo consumed by the crossing interpolation.
 * A tightly packed copy removes clipping and origin arithmetic from both
 * edge passes and keeps tile padding out of the geometry key. */
static void border_coverage(const Bitmap *mask, ASS_Rect bounds,
                            uint8_t *coverage, int pitch, int rows)
{
    int64_t x = (int64_t) mask->left - bounds.x_min + 1;
    int64_t y = (int64_t) mask->top - bounds.y_min + 1;
    int64_t left = FFMAX(0, x), right = FFMIN(pitch, x + mask->w);
    memset(coverage, 0, (size_t) pitch * rows);
    if (!mask->buffer || left >= right)
        return;
    for (int64_t j = FFMAX(0, y); j < FFMIN(rows, y + mask->h); j++)
        memcpy(coverage + j * pitch + left,
               mask->buffer + (j - y) * mask->stride + (left - x), right - left);
}

static void border_edge_interval(float *dist, ptrdiff_t stride, int first, int end,
                                 float left, float right)
{
    float middle = left == -INFINITY ? -INFINITY : (left + right) * 0.5f;
    int i = first;
    for (; i < end && i < middle; i++) {
        float delta = i - left;
        dist[i * stride] = delta * delta;
    }
    for (; i < end; i++) {
        float delta = right - i;
        dist[i * stride] = delta * delta;
    }
}

/* Interpolate the 50%-coverage crossings along each raster line. Between
 * crossings, the nearer endpoint gives the squared distance along the line. */
static void border_edge_line(const uint8_t *src, ptrdiff_t step,
                             int length, float *dist, ptrdiff_t stride)
{
    int previous = src[-step];
    int first = 0;
    float left = -INFINITY;
    for (int i = 0; i < length; i++, src += step) {
        int coverage = *src;
        if ((previous >= 128) != (coverage >= 128)) {
            float right = i - 1 + (127.5f - previous) / (coverage - previous);
            border_edge_interval(dist, stride, first, i, left, right);
            first = i;
            left = right;
        }
        previous = coverage;
    }
    int coverage = *src;
    float right = (previous >= 128) != (coverage >= 128) ?
        length - 1 + (127.5f - previous) / (coverage - previous) : INFINITY;
    border_edge_interval(dist, stride, first, length, left, right);
}

/* Complete the squared Euclidean transform perpendicular to the crossings.
 * The lower envelope visits each parabola at most twice. Each site retains
 * its height so the envelope can be evaluated in place. */
static void border_distance_line(float *dist, ptrdiff_t stride, int length,
                                 BorderDistanceSite *sites)
{
    // Slanted edges rarely repeat heights. Sample a few pairs to avoid
    // run bookkeeping on these lines and on very large float coordinates.
    bool runs = false;
    if (length <= (1 << 23)) {
        int step = length / 16 + 1;
        for (int i = 1; i < length; i += step) {
            float v = dist[i * stride];
            if (isfinite(v) && v == dist[(i - 1) * stride]) {
                runs = true;
                break;
            }
        }
    }
    int count = 0;
    if (!runs) {
        for (int i = 0; i < length; i++) {
            float height = dist[i * stride];
            if (!isfinite(height))
                continue;
            float start = -INFINITY;
            while (count) {
                const BorderDistanceSite *last = &sites[count - 1];
                start = 0.5f * (i + last->index +
                                (height - last->height) / (i - last->index));
                if (start > last->start)
                    break;
                count--;
            }
            sites[count] = (BorderDistanceSite) {
                i, i, height, count ? start : -INFINITY,
            };
            count++;
        }
        if (!count)
            return;
        int site = 0;
        for (int i = 0; i < length; i++) {
            while (site + 1 < count && sites[site + 1].start < i)
                site++;
            float delta = i - sites[site].index;
            dist[i * stride] = delta * delta + sites[site].height;
        }
        return;
    }
    int run_end = -1;
    for (int i = 0; i < length; i++) {
        float height = dist[i * stride];
        if (!isfinite(height))
            continue;
        if (i > run_end) {
            run_end = i;
            while (run_end + 1 < length && dist[(run_end + 1) * stride] == height)
                run_end++;
        }
        float start = -INFINITY;
        while (count) {
            BorderDistanceSite *last = &sites[count - 1];
            /* Equal-height neighbours intersect at j + 1/2. If even
             * the farthest candidate j before run_end meets the preceding
             * site k at or after j + 1/2, all those candidates would be
             * popped by their successors. The test (height-H)/(j-k) >=
             * j-k+1 is monotone as the separation shrinks. */
            if (run_end > i + 1 && last->start <= i) {
                int d = run_end - 1 - last->end;
                if ((height - last->height) / d >= d + 1)
                    i = run_end;
            }
            start = 0.5f * (i + last->end +
                            (height - last->height) / (i - last->end));
            if (last->end == last->index) {
                if (start > last->start)
                    break;
                count--;
            } else if (start > last->end - 0.5f) {
                break;
            } else {
                // The symmetric test can discard the whole equal-height
                // tail. Its first site has an independent start.
                int d = i - last->index - 1;
                if (last->end > last->index + 1 && (last->height - height) / d >= d + 1)
                    last->end = last->index;
                else
                    last->end--;
            }
        }
        /* Consecutive sites at equal height intersect at half integers.
         * Once the first is on the envelope before the next crossing,
         * append the entire run. Its tail can still be popped individually. */
        int end = !count || start < i + 0.5f ? run_end : i;
        sites[count] = (BorderDistanceSite) {
            i, end, height, count ? start : -INFINITY,
        };
        i = end;
        count++;
    }
    if (!count)
        return;
    int i = 0;
    for (int site = 0; site < count; site++) {
        BorderDistanceSite s = sites[site];
        float next = site + 1 < count ? sites[site + 1].start : INFINITY;
        for (; i < s.index && i <= next; i++) {
            float delta = i - s.index;
            dist[i * stride] = delta * delta + s.height;
        }
        // The original input already holds s.height throughout this run.
        if (i <= s.end && next >= s.end)
            i = s.end + 1;
        for (; i < length && i <= next; i++) {
            float delta = i - FFMINMAX(i, s.index, s.end);
            dist[i * stride] = delta * delta + s.height;
        }
    }
}

static void border_mask_distances(const uint8_t *coverage, int w, int h,
                                  float *dist, float *vertical, BorderDistanceSite *sites)
{
    int pitch = w + 2;
    const uint8_t *src = coverage + pitch + 1;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = src + (size_t) y * pitch;
        float *out = dist + (size_t) y * w;
        if (y && !memcmp(row - 1, row - pitch - 1, pitch))
            memcpy(out, out - w, w * sizeof(float));
        else
            border_edge_line(row, 1, w, out, 1);
    }
    for (int x = 0; x < w; x++) {
        border_edge_line(src + x, pitch, h, vertical + x, w);
        border_distance_line(dist + x, w, h, sites);
    }
    for (int y = 0; y < h; y++)
        border_distance_line(vertical + (size_t) y * w, 1, w, sites);

    // The sign records which side of the boundary contains the pixel centre.
    size_t i = 0;
    for (int y = 0; y < h; y++, src += pitch) {
        for (int x = 0; x < w; x++, i++) {
            float distance = sqrtf(FFMIN(dist[i], vertical[i]));
            dist[i] = src[x] >= 128 ? -distance : distance;
        }
    }
}

typedef struct border_boundary {
    uint64_t hash;
    size_t bytes;
    int w, h;
    float distance[];
} BorderBoundary;

static void discard_boundary(BorderBoundaryCache *cache)
{
    BorderBoundary *entry = cache->entries[--cache->count];
    cache->bytes -= entry->bytes;
    free(entry);
}

void ass_clear_border_boundaries(BorderBoundaryCache *cache)
{
    while (cache->count)
        discard_boundary(cache);
    memset(cache, 0, sizeof(*cache));
}

/* Cache individual cumulative silhouettes, independent of filter state and
 * all other rings. A hash only controls admission and shortlists candidates.
 * Always compare the complete local domain, including both edge samples.
 * Even adding empty space on the left can change float crossing rounding. */
static void border_boundary(const Bitmap *mask, ASS_Rect bounds,
                            BorderDepthScratch *scratch, float *dist)
{
    int w = bounds.x_max - bounds.x_min, h = bounds.y_max - bounds.y_min;
    size_t count = (size_t) w * h, mask_size = (size_t) (w + 2) * (h + 2);
    size_t bytes = sizeof(BorderBoundary) + count * sizeof(float) + mask_size;
    float *vertical = (float *) scratch->data + 2 * count;
    BorderDistanceSite *sites = (void *) (vertical + count);
    uint8_t *coverage = (uint8_t *) (sites + FFMAX(w, h));
    border_coverage(mask, bounds, coverage, w + 2, h + 2);
    BorderBoundaryCache *cache = scratch->cache;
    uint64_t hash = 0;
    if (cache && bytes <= scratch->limit) {
        hash = ass_mask_hash(coverage, mask_size);
        for (unsigned i = 0; i < cache->count; i++) {
            BorderBoundary *entry = cache->entries[i];
            if (entry->hash != hash || entry->w != w || entry->h != h ||
                    memcmp(entry->distance + count, coverage, mask_size))
                continue;
            memmove(cache->entries + 1, cache->entries, i * sizeof(entry));
            cache->entries[0] = entry;
            memcpy(dist, entry->distance, count * sizeof(float));
            return;
        }
    }
    border_mask_distances(coverage, w, h, dist, vertical, sites);
    if (!cache || bytes > scratch->limit)
        return;

    // One-off animation frames should not displace reusable silhouettes.
    unsigned history = sizeof(cache->recent) / sizeof(cache->recent[0]);
    unsigned i = 0;
    while (i < history && cache->recent[i] != hash)
        i++;
    cache->recent[cache->next++ % history] = hash;
    if (i == history)
        return;
    while (cache->count == sizeof(cache->entries) / sizeof(cache->entries[0]) ||
           cache->bytes > scratch->limit - bytes)
        discard_boundary(cache);
    BorderBoundary *entry = malloc(bytes);
    if (!entry)
        return;
    entry->hash = hash;
    entry->w = w;
    entry->h = h;
    entry->bytes = bytes;
    memcpy(entry->distance, dist, count * sizeof(float));
    memcpy(entry->distance + count, coverage, mask_size);
    memmove(cache->entries + 1, cache->entries, cache->count * sizeof(entry));
    cache->entries[0] = entry;
    cache->count++;
    cache->bytes += bytes;
}

bool ass_border_depth_begin(const Bitmap *inner, ASS_Rect bounds,
                             BorderDepthScratch *scratch, bool reuse_inner)
{
    int64_t w = (int64_t) bounds.x_max - bounds.x_min;
    int64_t h = (int64_t) bounds.y_max - bounds.y_min;
    // Bound optional scratch space even for off-frame drawings.
    if (w <= 0 || h <= 0 || w > (16 * 1024 * 1024) / h ||
            bounds.x_min == INT32_MIN || bounds.y_min == INT32_MIN)
        return false;
    if (reuse_inner) {
        // Ring subtraction leaves the cumulative outer silhouette as the
        // next ring's inner silhouette. Swap roles without copying the field.
        scratch->inner_slot ^= 1;
        return true;
    }
    size_t count = (size_t) (w * h);
    size_t size = 3 * count * sizeof(float) +
        FFMAX(w, h) * sizeof(BorderDistanceSite) + (w + 2) * (h + 2);
    if (scratch->size < size) {
        void *data = realloc(scratch->data, size);
        if (!data)
            return false;
        scratch->data = data;
        scratch->size = size;
    }
    scratch->inner_slot = 0;
    float *data = scratch->data;
    border_boundary(inner, bounds, scratch, data);
    return true;
}

BorderDepthMap *ass_border_depth_end(const Bitmap *outer, ASS_Rect bounds,
                                    BorderDepthScratch *scratch)
{
    if (!outer->buffer)
        return NULL;
    size_t count = (size_t) (bounds.x_max - bounds.x_min) *
        (bounds.y_max - bounds.y_min);
    BorderDepthMap *map = malloc(sizeof(*map) + count * sizeof(*map->pixels));
    if (!map)
        return NULL;
    map->next = NULL;
    map->bounds = bounds;
    map->layer = 0;

    float *data = scratch->data;
    const float *di = data + scratch->inner_slot * count;
    float *dout = data + (1 - scratch->inner_slot) * count;
    border_boundary(outer, bounds, scratch, dout);
    for (size_t i = 0; i < count; i++) {
        bool inside_inner = signbit(di[i]), inside_outer = signbit(dout[i]);
        float a = fabsf(di[i]), b = fabsf(dout[i]);
        float span = a + b;
        float depth;
        if (inside_inner)
            depth = 0;
        else if (!inside_outer || !isfinite(a))
            depth = 1;
        else if (span > 0 && isfinite(span))
            depth = a / span;
        else
            depth = 0.5f;
        if (inside_inner || !inside_outer)
            span = fabsf(a - b);
        if (!isfinite(span))
            span = 1;
        map->pixels[i] = (BorderDepthPixel) {
            (uint16_t) (depth * 65535 + 0.5f),
            (uint16_t) FFMIN(65535, span * 4 + 0.5f),
        };
    }
    return map;
}

BorderDepthMap *ass_border_depth_map(const Bitmap *inner, const Bitmap *outer,
                                    ASS_Rect bounds, BorderDepthScratch *scratch)
{
    return outer->buffer && ass_border_depth_begin(inner, bounds, scratch, false) ?
        ass_border_depth_end(outer, bounds, scratch) : NULL;
}

void ass_free_border_depth_maps(BorderDepthMap *map)
{
    while (map) {
        BorderDepthMap *next = map->next;
        free(map);
        map = next;
    }
}

static void be_blur_pre(uint8_t *buf, intptr_t stride, intptr_t width, intptr_t height)
{
    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < width; ++x)
        {
            // This is equivalent to (value * 64 + 127) / 255 for all
            // values from 0 to 256 inclusive. Assist vectorizing
            // compilers by noting that all temporaries fit in 8 bits.
            buf[y * stride + x] =
                (uint8_t) ((buf[y * stride + x] >> 1) + 1) >> 1;
        }
    }
}

static void be_blur_post(uint8_t *buf, intptr_t stride, intptr_t width, intptr_t height)
{
    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < width; ++x)
        {
            // This is equivalent to (value * 255 + 32) / 64 for all values
            // from 0 to 96 inclusive, and we only care about 0 to 64.
            uint8_t value = buf[y * stride + x];
            buf[y * stride + x] = (value << 2) - (value > 32);
        }
    }
}

void ass_synth_blur(const BitmapEngine *engine, Bitmap *bm,
                    int be, double blur_r2x, double blur_r2y)
{
    if (!bm->buffer)
        return;

    // Apply gaussian blur
    if (blur_r2x > 0.001 || blur_r2y > 0.001)
        ass_gaussian_blur(engine, bm, blur_r2x, blur_r2y);

    if (!be)
        return;

    // Apply box blur (multiple passes, if requested)
    unsigned align = 1 << engine->align_order;
    size_t size = sizeof(uint16_t) * bm->stride * 2;
    uint16_t *tmp = ass_aligned_alloc_tagged(
        align, size, false, ASS_ALIGNED_ALLOC_BLUR_SCRATCH, bm);
    if (!tmp)
        return;

    int32_t w = bm->w;
    int32_t h = bm->h;
    ptrdiff_t stride = bm->stride;
    uint8_t *buf = bm->buffer;
    if (--be) {
        be_blur_pre(buf, stride, w, h);
        do {
            engine->be_blur(buf, stride, w, h, tmp);
        } while (--be);
        be_blur_post(buf, stride, w, h);
    }
    engine->be_blur(buf, stride, w, h, tmp);
    ass_aligned_free_tagged(tmp, ASS_ALIGNED_ALLOC_BLUR_SCRATCH, bm);
}

bool ass_alloc_bitmap(const BitmapEngine *engine, Bitmap *bm,
                      int32_t w, int32_t h, bool zero)
{
    unsigned align = 1 << engine->align_order;
    size_t s = ass_align(align, w);
    // Too often we use ints as offset for bitmaps => use INT_MAX.
    if (s > (INT_MAX - align) / FFMAX(h, 1))
        return false;
    uint8_t *buf = ass_aligned_alloc_tagged(
        align, s * h + align, zero, ASS_ALIGNED_ALLOC_BITMAP, bm);
    if (!buf)
        return false;
    bm->w = w;
    bm->h = h;
    bm->logical_w = w;
    bm->logical_h = h;
    bm->sub_x = 0;
    bm->sub_y = 0;
    bm->stride = s;
    bm->buffer = buf;
    return true;
}

bool ass_realloc_bitmap(const BitmapEngine *engine, Bitmap *bm, int32_t w, int32_t h)
{
    uint8_t *old = bm->buffer;
    if (!ass_alloc_bitmap(engine, bm, w, h, false))
        return false;
    bm->logical_w = w;
    bm->logical_h = h;
    ass_aligned_free_tagged(old, ASS_ALIGNED_ALLOC_BITMAP, bm);
    return true;
}

void ass_free_bitmap(Bitmap *bm)
{
    uint8_t *buffer = bm->buffer;
    bm->buffer = NULL;
    ass_aligned_free_tagged(buffer, ASS_ALIGNED_ALLOC_BITMAP, bm);
}

bool ass_copy_bitmap(const BitmapEngine *engine, Bitmap *dst, const Bitmap *src)
{
    if (!src->buffer) {
        memset(dst, 0, sizeof(*dst));
        return true;
    }
    if (!ass_alloc_bitmap(engine, dst, src->w, src->h, false))
        return false;
    dst->left = src->left;
    dst->top  = src->top;
    dst->logical_w = src->logical_w;
    dst->logical_h = src->logical_h;
    dst->sub_x = src->sub_x;
    dst->sub_y = src->sub_y;
    memcpy(dst->buffer, src->buffer, src->stride * src->h);
    return true;
}

bool ass_outline_to_bitmap(RenderContext *state, Bitmap *bm,
                           ASS_Outline *outline1, ASS_Outline *outline2)
{
    ASS_Renderer *render_priv = state->renderer;
    RasterizerData *rst = &state->rasterizer;
    if (outline1 && !ass_rasterizer_set_outline(rst, outline1, false)) {
        ass_msg(render_priv->library, MSGL_WARN, "Failed to process glyph outline!\n");
        return false;
    }
    if (outline2 && !ass_rasterizer_set_outline(rst, outline2, !!outline1)) {
        ass_msg(render_priv->library, MSGL_WARN, "Failed to process glyph outline!\n");
        return false;
    }
    if (rst->bbox.x_min > rst->bbox.x_max || rst->bbox.y_min > rst->bbox.y_max)
        return false;

    // enlarge by 1/64th of pixel to bypass slow rasterizer path, add 1 pixel for shift_bitmap
    int32_t x_min = (rst->bbox.x_min -   1) >> 6;
    int32_t y_min = (rst->bbox.y_min -   1) >> 6;
    int32_t x_max = (rst->bbox.x_max + 127) >> 6;
    int32_t y_max = (rst->bbox.y_max + 127) >> 6;
    int32_t w = x_max - x_min;
    int32_t h = y_max - y_min;
    int32_t logical_w = w;
    int32_t logical_h = h;

    int mask = (1 << render_priv->engine.tile_order) - 1;

    // XXX: is that possible to trigger at all?
    if (w < 0 || h < 0 || w > INT_MAX - mask || h > INT_MAX - mask) {
        ass_msg(render_priv->library, MSGL_WARN,
                "Glyph bounding box too large: %dx%dpx", w, h);
        return false;
    }

    int32_t tile_w = (w + mask) & ~mask;
    int32_t tile_h = (h + mask) & ~mask;
    if (!ass_alloc_bitmap(&render_priv->engine, bm, tile_w, tile_h, false))
        return false;
    ass_aligned_retag(bm->buffer, ASS_ALIGNED_ALLOC_GLYPH_BITMAP, bm,
                      "outline rasterization");
    bm->left = x_min;
    bm->top  = y_min;
    bm->logical_w = logical_w;
    bm->logical_h = logical_h;

    if (!ass_rasterizer_fill(&render_priv->engine, rst, bm->buffer,
                             x_min, y_min, bm->stride, tile_h, bm->stride)) {
        ass_msg(render_priv->library, MSGL_WARN, "Failed to rasterize glyph!\n");
        ass_free_bitmap(bm);
        return false;
    }

    return true;
}

/**
 * \brief fix outline bitmap
 *
 * The glyph bitmap is subtracted from outline bitmap. This way looks much
 * better in some cases.
 */
void ass_fix_outline(Bitmap *bm_g, Bitmap *bm_o)
{
    if (!bm_g->buffer || !bm_o->buffer)
        return;

    int32_t l = FFMAX(bm_o->left, bm_g->left);
    int32_t t = FFMAX(bm_o->top,  bm_g->top);
    int32_t r = FFMIN(bm_o->left + bm_o->stride, bm_g->left + bm_g->stride);
    int32_t b = FFMIN(bm_o->top  + bm_o->h,      bm_g->top  + bm_g->h);

    uint8_t *g = bm_g->buffer + (t - bm_g->top) * bm_g->stride + (l - bm_g->left);
    uint8_t *o = bm_o->buffer + (t - bm_o->top) * bm_o->stride + (l - bm_o->left);

    for (int32_t y = 0; y < b - t; y++) {
        for (int32_t x = 0; x < r - l; x++)
            o[x] = (o[x] > g[x]) ? o[x] - (g[x] / 2) : 0;
        g += bm_g->stride;
        o += bm_o->stride;
    }
}

/**
 * \brief Shift a bitmap by the fraction of a pixel in x and y direction
 * expressed in 26.6 fixed point
 */
void ass_shift_bitmap(Bitmap *bm, int shift_x, int shift_y)
{
    assert((shift_x & ~63) == 0 && (shift_y & ~63) == 0);

    if (!bm->buffer)
        return;

    int32_t w = bm->w, h = bm->h;
    ptrdiff_t s = bm->stride;
    uint8_t *buf = bm->buffer;

    // Shift in x direction
    if (shift_x)
        for (int32_t y = 0; y < h; y++) {
            for (int32_t x = w - 1; x > 0; x--) {
                uint8_t b = buf[x + y * s - 1] * shift_x >> 6;
                buf[x + y * s - 1] -= b;
                buf[x + y * s] += b;
            }
        }

    // Shift in y direction
    if (shift_y)
        for (int32_t x = 0; x < w; x++) {
            for (int32_t y = h - 1; y > 0; y--) {
                uint8_t b = buf[x + y * s - s] * shift_y >> 6;
                buf[x + y * s - s] -= b;
                buf[x + y * s] += b;
            }
        }
}
