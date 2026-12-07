/*
 * Copyright (C) 2006 Evgeniy Stepanov <eugeni.stepanov@gmail.com>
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

#ifndef LIBASS_BITMAP_H
#define LIBASS_BITMAP_H

#include <stdbool.h>
#include <ft2build.h>
#include FT_GLYPH_H

#include "ass.h"
#include "ass_outline.h"
#include "ass_bitmap_engine.h"

typedef struct {
    int32_t left, top;
    int32_t w, h;         // width, height
    int32_t logical_w, logical_h; // width/height without cache tile padding
    uint8_t sub_x, sub_y; // 1/8 px phase used by VSFilter-style \img sampling
    ptrdiff_t stride;
    uint8_t *buffer;      // h * stride buffer
} Bitmap;

typedef struct {
    uint16_t depth, thickness; // 0..65535 normalized depth, thickness in quarter pixels
} BorderDepthPixel;

typedef struct border_depth_map {
    struct border_depth_map *next;
    ASS_Rect bounds;
    int layer;
    BorderDepthPixel pixels[];
} BorderDepthMap;

typedef struct {
    struct border_boundary *entries[32];
    uint64_t recent[128];
    unsigned next, count;
    size_t bytes;
} BorderBoundaryCache;

void ass_clear_border_boundaries(BorderBoundaryCache *cache);

typedef struct {
    BorderBoundaryCache *cache;
    size_t limit;
    void *data;
    size_t size;
    unsigned inner_slot;
} BorderDepthScratch;

/* A reused inner boundary must be the previous outer mask, with the same bounds. */
bool ass_border_depth_begin(const Bitmap *inner, ASS_Rect bounds,
                             BorderDepthScratch *scratch, bool reuse_inner);
BorderDepthMap *ass_border_depth_end(const Bitmap *outer, ASS_Rect bounds,
                                    BorderDepthScratch *scratch);
BorderDepthMap *ass_border_depth_map(const Bitmap *inner, const Bitmap *outer,
                                    ASS_Rect bounds, BorderDepthScratch *scratch);
void ass_free_border_depth_maps(BorderDepthMap *map);

bool ass_alloc_bitmap(const BitmapEngine *engine, Bitmap *bm, int32_t w, int32_t h, bool zero);
bool ass_realloc_bitmap(const BitmapEngine *engine, Bitmap *bm, int32_t w, int32_t h);
bool ass_copy_bitmap(const BitmapEngine *engine, Bitmap *dst, const Bitmap *src);
void ass_free_bitmap(Bitmap *bm);

struct render_context;

bool ass_outline_to_bitmap(struct render_context *state, Bitmap *bm,
                           ASS_Outline *outline1, ASS_Outline *outline2);

void ass_synth_blur(const BitmapEngine *engine, Bitmap *bm,
                    int be, double blur_r2x, double blur_r2y);

bool ass_gaussian_blur(const BitmapEngine *engine, Bitmap *bm, double r2x, double r2y);
void ass_shift_bitmap(Bitmap *bm, int shift_x, int shift_y);
void ass_fix_outline(Bitmap *bm_g, Bitmap *bm_o);

#endif                          /* LIBASS_BITMAP_H */
