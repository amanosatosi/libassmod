/*
 * Copyright (C) 2025 libass contributors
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

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#if CONFIG_ASM && ARCH_X86 && (defined(__SSE2__) || defined(_M_X64) || \
                              (defined(_M_IX86_FP) && _M_IX86_FP >= 2))
#include <emmintrin.h>
#define COMPOSE_BGRA_SSE2 1
#elif CONFIG_ASM && ARCH_AARCH64 && (defined(__ARM_NEON) || defined(_M_ARM64))
#if defined(_MSC_VER) && !defined(__clang__)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#define COMPOSE_BGRA_NEON 1
#endif

#ifndef NDEBUG
#include "ass_debug_lock.h"
#endif

#include "ass_render.h"
#include "ass_utils.h"
#include "ass_priv.h"

#define _r(c)   ((c) >> 24)
#define _g(c)   (((c) >> 16) & 0xFF)
#define _b(c)   (((c) >> 8) & 0xFF)
#define _a(c)   ((c) & 0xFF)

#ifndef NDEBUG

#define ASS_RGBA_DEBUG_MAGIC UINT64_C(0x4153535f52474241)

typedef struct rgba_debug_allocation {
    uint8_t *base;
    size_t size;
    ASS_ImageRGBAPriv *image;
    uint64_t id;
    const char *creation_site;
    const char *last_operation;
    struct rgba_debug_allocation *next;
} RgbaDebugAllocation;

static RgbaDebugAllocation *rgba_debug_allocations;
static uint64_t rgba_debug_next_id = 1;
static size_t rgba_debug_allocation_count;
static uint64_t rgba_debug_registry_scans;
static uint64_t rgba_debug_registry_scan_steps;

static ASS_DebugLock rgba_debug_lock_state = ASS_DEBUG_LOCK_INITIALIZER;

static void rgba_debug_lock(void)
{
    ass_debug_lock(&rgba_debug_lock_state);
}

static void rgba_debug_unlock(void)
{
    ass_debug_unlock(&rgba_debug_lock_state);
}

static const char *rgba_owner_name(ASS_RGBAOwner owner)
{
    switch (owner) {
    case ASS_RGBA_OWNER_NEW:          return "new";
    case ASS_RGBA_OWNER_EVENT:        return "event";
    case ASS_RGBA_OWNER_FRAME_RESULT: return "frame result";
    case ASS_RGBA_OWNER_CALLER:       return "caller";
    case ASS_RGBA_OWNER_FREED:        return "freed";
    }
    return "unknown";
}

static void rgba_debug_fail(const char *operation, ASS_ImageRGBA *img,
                            const RgbaDebugAllocation *allocation)
{
    fprintf(stderr,
            "Invalid RGBA aligned free/ownership operation: pointer=%p "
            "image=%p allocation_id=%" PRIu64 " creation_site=%s "
            "last_owner=%s last_operation=%s operation=%s\n",
            allocation ? (void *) allocation->base : NULL, (void *) img,
            allocation ? allocation->id : 0,
            allocation && allocation->creation_site ?
                allocation->creation_site : "unknown",
            allocation && allocation->image ?
                rgba_owner_name(allocation->image->owner) : "unowned",
            allocation && allocation->last_operation ?
                allocation->last_operation : "unknown",
            operation ? operation : "unknown");
    abort();
}

static RgbaDebugAllocation *rgba_debug_find_buffer(uint8_t *buffer)
{
    // The list is shared; the returned entry remains live because its buffer
    // is exclusively owned by the caller. Concurrently freeing the same
    // image/buffer is not a supported ownership operation.
    rgba_debug_lock();
    rgba_debug_registry_scans++;
    for (RgbaDebugAllocation *cur = rgba_debug_allocations; cur; cur = cur->next) {
        rgba_debug_registry_scan_steps++;
        if (cur->base == buffer) {
            rgba_debug_unlock();
            return cur;
        }
    }
    rgba_debug_unlock();
    return NULL;
}

static RgbaDebugAllocation *rgba_debug_find_image(ASS_ImageRGBA *img)
{
    rgba_debug_lock();
    rgba_debug_registry_scans++;
    for (RgbaDebugAllocation *cur = rgba_debug_allocations; cur; cur = cur->next) {
        rgba_debug_registry_scan_steps++;
        if ((ASS_ImageRGBA *) cur->image == img) {
            rgba_debug_unlock();
            return cur;
        }
    }
    rgba_debug_unlock();
    return NULL;
}

static void rgba_debug_track_buffer(uint8_t *buffer, size_t size,
                                    const char *creation_site)
{
    RgbaDebugAllocation *allocation = malloc(sizeof(*allocation));
    if (!allocation) {
        fprintf(stderr, "Could not allocate RGBA ownership registry entry\n");
        abort();
    }
    *allocation = (RgbaDebugAllocation) {
        .base = buffer,
        .size = size,
        .creation_site = creation_site,
        .last_operation = "allocated",
    };
    rgba_debug_lock();
    allocation->id = rgba_debug_next_id++;
    if (!allocation->id)
        allocation->id = rgba_debug_next_id++;
    allocation->next = rgba_debug_allocations;
    rgba_debug_allocations = allocation;
    rgba_debug_allocation_count++;
    rgba_debug_unlock();
}

static void rgba_debug_remove(RgbaDebugAllocation *allocation)
{
    rgba_debug_lock();
    RgbaDebugAllocation **link = &rgba_debug_allocations;
    rgba_debug_registry_scans++;
    while (*link && *link != allocation) {
        rgba_debug_registry_scan_steps++;
        link = &(*link)->next;
    }
    if (*link)
        rgba_debug_registry_scan_steps++;
    if (!*link)
        rgba_debug_fail("remove allocation", NULL, allocation);
    *link = allocation->next;
    rgba_debug_allocation_count--;
    rgba_debug_unlock();
    free(allocation);
}

static ASS_ImageRGBAPriv *rgba_debug_validate_image(ASS_ImageRGBA *img,
                                                     const char *operation,
                                                     RgbaDebugAllocation **out)
{
    RgbaDebugAllocation *allocation = rgba_debug_find_image(img);
    if (!allocation)
        rgba_debug_fail(operation, img, NULL);

    ASS_ImageRGBAPriv *priv = allocation->image;
    if (priv->magic != ASS_RGBA_DEBUG_MAGIC || !priv->alive ||
        priv->allocation_id != allocation->id || priv->buffer != allocation->base ||
        allocation->size != priv->alloc_size)
        rgba_debug_fail(operation, img, allocation);
    if (out)
        *out = allocation;
    return priv;
}

static void rgba_debug_claim_buffer(ASS_ImageRGBAPriv *image,
                                    uint8_t *buffer, size_t size,
                                    ASS_RGBAOwner owner,
                                    const char *operation)
{
    RgbaDebugAllocation *allocation = rgba_debug_find_buffer(buffer);
    rgba_debug_lock();
    if (!allocation || allocation->image || allocation->size != size)
        rgba_debug_fail(operation, &image->result, allocation);

    allocation->image = image;
    allocation->last_operation = operation;
    image->magic = ASS_RGBA_DEBUG_MAGIC;
    image->allocation_id = allocation->id;
    image->owner = owner;
    image->alive = true;
    rgba_debug_unlock();
}

static void rgba_debug_release_unowned_buffer(uint8_t *buffer,
                                              const char *operation)
{
    RgbaDebugAllocation *allocation = rgba_debug_find_buffer(buffer);
    if (!allocation || allocation->image)
        rgba_debug_fail(operation, NULL, allocation);
    rgba_debug_remove(allocation);
}

#else

#define rgba_debug_track_buffer(buffer, size, creation_site) ((void) 0)
#define rgba_debug_release_unowned_buffer(buffer, operation) ((void) 0)

#endif

size_t ass_rgba_debug_live_allocation_count(void)
{
#ifndef NDEBUG
    rgba_debug_lock();
    size_t count = rgba_debug_allocation_count;
    rgba_debug_unlock();
    return count;
#else
    return 0;
#endif
}

void ass_rgba_debug_allocation_stats(size_t *live_allocations,
                                     uint64_t *registry_scans,
                                     uint64_t *registry_scan_steps)
{
#ifndef NDEBUG
    rgba_debug_lock();
    if (live_allocations)
        *live_allocations = rgba_debug_allocation_count;
    if (registry_scans)
        *registry_scans = rgba_debug_registry_scans;
    if (registry_scan_steps)
        *registry_scan_steps = rgba_debug_registry_scan_steps;
    rgba_debug_unlock();
#else
    if (live_allocations)
        *live_allocations = 0;
    if (registry_scans)
        *registry_scans = 0;
    if (registry_scan_steps)
        *registry_scan_steps = 0;
#endif
}

static bool rgba_alloc_size(int stride, int h, unsigned align, size_t *size)
{
    if (stride <= 0 || h <= 0)
        return false;
    if ((size_t) stride > (SIZE_MAX - align) / (size_t) h)
        return false;
    if ((size_t) stride > (size_t) (INT_MAX - align) / (size_t) h)
        return false;
    *size = (size_t) stride * h + align;
    return true;
}

static bool rgba_stride_size(ASS_Renderer *priv, int w, int h,
                             int *stride, size_t *size)
{
    if (!priv || w <= 0 || h <= 0 || w > INT_MAX / 4)
        return false;

    unsigned align = 1U << priv->engine.align_order;
    size_t raw_stride = (size_t) w * 4;
    size_t aligned_stride = ass_align(align, raw_stride);
    if (aligned_stride < raw_stride || aligned_stride > INT_MAX)
        return false;
    if (!rgba_alloc_size((int) aligned_stride, h, align, size))
        return false;

    *stride = (int) aligned_stride;
    return true;
}

static bool rgba_reserve(ASS_Renderer *priv, size_t replace_size,
                         size_t alloc_size)
{
    size_t used = priv->rgba_output_size;
    size_t kept = used > replace_size ? used - replace_size : 0;
    size_t max_size = priv->rgba_output_max_size;

    if (alloc_size > SIZE_MAX - kept ||
        (max_size && (kept > max_size || alloc_size > max_size - kept))) {
        if (!priv->rgba_output_limit_hit) {
            ass_msg(priv->library, MSGL_WARN,
                    "RGBA output memory limit exceeded; dropping RGBA tiles");
            priv->rgba_output_limit_hit = true;
        }
        return false;
    }

    priv->rgba_output_size = kept + alloc_size;
    return true;
}

uint8_t *ass_rgba_alloc_buffer_stride(ASS_Renderer *priv, int stride, int h,
                                      size_t replace_size,
                                      size_t *alloc_size,
                                      const char *allocation_site)
{
    if (!priv)
        return NULL;

    unsigned align = 1U << priv->engine.align_order;
    size_t size;
    if (!rgba_alloc_size(stride, h, align, &size))
        return NULL;

    size_t old_used = priv->rgba_output_size;
    if (!rgba_reserve(priv, replace_size, size))
        return NULL;

    uint8_t *buffer = ass_aligned_alloc_tagged(
        align, size, false, ASS_ALIGNED_ALLOC_RGBA_IMAGE, priv);
    if (!buffer) {
        priv->rgba_output_size = old_used;
        return NULL;
    }
    rgba_debug_track_buffer(buffer, size, allocation_site);

    if (alloc_size)
        *alloc_size = size;
    return buffer;
}

uint8_t *ass_rgba_alloc_buffer(ASS_Renderer *priv, int w, int h,
                               size_t replace_size, int *stride,
                               size_t *alloc_size,
                               const char *allocation_site)
{
    int rgba_stride;
    size_t size;
    if (!rgba_stride_size(priv, w, h, &rgba_stride, &size))
        return NULL;

    size_t old_used = priv->rgba_output_size;
    if (!rgba_reserve(priv, replace_size, size))
        return NULL;

    unsigned align = 1U << priv->engine.align_order;
    uint8_t *buffer = ass_aligned_alloc_tagged(
        align, size, false, ASS_ALIGNED_ALLOC_RGBA_IMAGE, priv);
    if (!buffer) {
        priv->rgba_output_size = old_used;
        return NULL;
    }
    rgba_debug_track_buffer(buffer, size, allocation_site);

    if (stride)
        *stride = rgba_stride;
    if (alloc_size)
        *alloc_size = size;
    return buffer;
}

static void positioned_alpha_unref(PositionedAlphaMask *mask)
{
    if (mask && !--mask->references) {
        ass_gradient_slide_unref(mask->gradient.slide);
        free(mask);
    }
}

void ass_positioned_alpha_mask_set(RenderContext *state,
                                    const MangetsuGradientLayer *gradient)
{
    MangetsuGradientLayer value = *gradient;
    /* Global masks have no attached segment identity. Intern equal snapshots
     * so every surface in a scope shares one immutable field. */
    value.segment_id = 0;
    for (PositionedAlphaMask *mask = state->positioned_alpha_masks; mask; mask = mask->next) {
        if (ass_mangetsu_gradient_layer_equal(&mask->gradient, &value)) {
            state->positioned_alpha_mask = mask;
            return;
        }
    }
    PositionedAlphaMask *mask = malloc(sizeof(*mask));
    if (!mask)
        return;
    if (value.slide)
        value.slide->references++;
    *mask = (PositionedAlphaMask) {
        .gradient = value, .references = 1, .next = state->positioned_alpha_masks,
    };
    state->positioned_alpha_masks = mask;
    state->positioned_alpha_mask = mask;
}

void ass_positioned_alpha_masks_clear(RenderContext *state)
{
    while (state->positioned_alpha_masks) {
        PositionedAlphaMask *mask = state->positioned_alpha_masks;
        state->positioned_alpha_masks = mask->next;
        mask->next = NULL;
        positioned_alpha_unref(mask);
    }
    state->positioned_alpha_mask = NULL;
}

void ass_rgba_image_set_positioned_alpha(ASS_ImageRGBA *image,
                                         PositionedAlphaMask *mask)
{
    ASS_ImageRGBAPriv *priv = ass_rgba_image_private(image, "positioned alpha snapshot");
    if (!priv || priv->positioned_alpha_mask == mask)
        return;
    if (mask)
        mask->references++;
    positioned_alpha_unref(priv->positioned_alpha_mask);
    priv->positioned_alpha_mask = mask;
}

ASS_ImageRGBA *ass_rgba_image_alloc(ASS_Renderer *priv, int w, int h,
                                    int dst_x, int dst_y, int type,
                                    ASS_RGBAOwner owner,
                                    const char *allocation_site)
{
    int stride;
    size_t alloc_size;
    uint8_t *buffer =
        ass_rgba_alloc_buffer(priv, w, h, 0, &stride, &alloc_size,
                              allocation_site);
    if (!buffer)
        return NULL;

    ASS_ImageRGBAPriv *img = malloc(sizeof(*img));
    if (!img) {
        if (priv && priv->rgba_output_size >= alloc_size)
            priv->rgba_output_size -= alloc_size;
        else if (priv)
            priv->rgba_output_size = 0;
        rgba_debug_release_unowned_buffer(buffer, "image object allocation failure");
        ass_aligned_free_tagged(
            buffer, ASS_ALIGNED_ALLOC_RGBA_IMAGE, priv);
        return NULL;
    }

    img->result.w = w;
    img->result.h = h;
    img->result.stride = stride;
    img->result.rgba = buffer;
    img->result.dst_x = dst_x;
    img->result.dst_y = dst_y;
    img->result.type = type;
    img->result.next = NULL;
    img->buffer = buffer;
    img->alloc_size = alloc_size;
    img->blend_rgb = NULL;
    img->blend_alloc_size = 0;
    img->blend_stride = 0;
    img->blend_mode = ASS_BLEND_NORMAL;
    img->compose_normal_row = priv->engine.compose_normal_row;
    img->positioned_alpha_mask = NULL;
    ass_aligned_retag(buffer, ASS_ALIGNED_ALLOC_RGBA_IMAGE, img,
                      allocation_site);
#ifndef NDEBUG
    rgba_debug_claim_buffer(img, buffer, alloc_size, owner, "image allocation");
#else
    (void) owner;
#endif
    return &img->result;
}

void ass_rgba_image_replace_buffer(ASS_ImageRGBA *img, uint8_t *buffer,
                                   size_t alloc_size, int w, int h,
                                   int stride)
{
    if (!img || !buffer || !alloc_size || w <= 0 || h <= 0 || stride <= 0)
        return;

#ifndef NDEBUG
    RgbaDebugAllocation *old_allocation;
    ASS_ImageRGBAPriv *priv = rgba_debug_validate_image(
        img, "replace buffer", &old_allocation);
    RgbaDebugAllocation *new_allocation = rgba_debug_find_buffer(buffer);
    rgba_debug_lock();
    if (!new_allocation || new_allocation->image ||
        new_allocation->size != alloc_size)
        rgba_debug_fail("replace buffer", img, new_allocation);

    new_allocation->image = priv;
    new_allocation->last_operation = "replace buffer";
    priv->allocation_id = new_allocation->id;
    rgba_debug_unlock();
    rgba_debug_remove(old_allocation);
#else
    ASS_ImageRGBAPriv *priv = ass_rgba_image_private(img, "replace buffer");
#endif
    if (!priv)
        return;
    ass_aligned_free_tagged(
        priv->buffer, ASS_ALIGNED_ALLOC_RGBA_IMAGE, priv);
    priv->buffer = buffer;
    priv->alloc_size = alloc_size;
    ass_aligned_retag(buffer, ASS_ALIGNED_ALLOC_RGBA_IMAGE, priv,
                      "RGBA buffer replacement");
    img->w = w;
    img->h = h;
    img->stride = stride;
    img->rgba = buffer;
}

void ass_rgba_image_free(ASS_Renderer *priv, ASS_ImageRGBA *img)
{
    if (!img)
        return;

#ifndef NDEBUG
    RgbaDebugAllocation *allocation;
    ASS_ImageRGBAPriv *rgba_priv = rgba_debug_validate_image(
        img, "image destruction", &allocation);
#else
    ASS_ImageRGBAPriv *rgba_priv = ass_rgba_image_private(img,
                                                            "image destruction");
#endif
    if (!rgba_priv)
        return;
    if (priv) {
        if (priv->rgba_output_size >= rgba_priv->alloc_size)
            priv->rgba_output_size -= rgba_priv->alloc_size;
        else
            priv->rgba_output_size = 0;
    }
#ifndef NDEBUG
    rgba_debug_lock();
    rgba_priv->owner = ASS_RGBA_OWNER_FREED;
    rgba_priv->alive = false;
    allocation->last_operation = "image destruction";
    rgba_debug_unlock();
    rgba_debug_remove(allocation);
#endif
    ass_aligned_free_tagged(
        rgba_priv->buffer, ASS_ALIGNED_ALLOC_RGBA_IMAGE, rgba_priv);
    positioned_alpha_unref(rgba_priv->positioned_alpha_mask);
    free(rgba_priv->blend_rgb);
    free(rgba_priv);
}

ASS_ImageRGBAPriv *ass_rgba_image_private(ASS_ImageRGBA *img,
                                           const char *operation)
{
    if (!img)
        return NULL;
#ifndef NDEBUG
    return rgba_debug_validate_image(img, operation, NULL);
#else
    (void) operation;
    return (ASS_ImageRGBAPriv *) img;
#endif
}

bool ass_rgba_image_view_valid(ASS_ImageRGBA *img, const char *operation)
{
    ASS_ImageRGBAPriv *priv = ass_rgba_image_private(img, operation);
    if (!priv || !img->rgba || img->w <= 0 || img->h <= 0 || img->stride <= 0)
        return false;

    size_t row_size = 0;
    uintptr_t base = (uintptr_t) priv->buffer;
    uintptr_t view = (uintptr_t) img->rgba;
    bool valid = (size_t) img->w <= SIZE_MAX / 4;
    if (valid)
        row_size = (size_t) img->w * 4;
    valid = valid && row_size <= (size_t) img->stride && view >= base;
    size_t offset = valid ? (size_t) (view - base) : 0;
    if (valid && (offset > priv->alloc_size || row_size > priv->alloc_size - offset))
        valid = false;
    if (valid && img->h > 1 &&
        (size_t) img->stride > (priv->alloc_size - offset - row_size) /
                              (size_t) (img->h - 1))
        valid = false;

#ifndef NDEBUG
    if (!valid)
        rgba_debug_fail(operation, img, rgba_debug_find_image(img));
#endif
    return valid;
}

bool ass_rgba_image_alloc_blend_rgb(ASS_ImageRGBA *img,
                                    ASS_BlendMode blend_mode)
{
    ASS_ImageRGBAPriv *priv = ass_rgba_image_private(img, "blend source allocation");
    if (!priv || blend_mode == ASS_BLEND_NORMAL || img->w <= 0 || img->h <= 0 ||
            img->stride <= 0 || (size_t) img->stride > SIZE_MAX / (size_t) img->h)
        return false;

    size_t size = (size_t) img->stride * (size_t) img->h;
    uint8_t *buffer = malloc(size);
    if (!buffer)
        return false;
    free(priv->blend_rgb);
    priv->blend_rgb = buffer;
    priv->blend_alloc_size = size;
    priv->blend_stride = img->stride;
    priv->blend_mode = blend_mode;
    return true;
}

bool ass_rgba_image_crop_blend_rgb(ASS_ImageRGBA *img, int x, int y,
                                   int w, int h, int stride)
{
    ASS_ImageRGBAPriv *priv = ass_rgba_image_private(img, "blend source crop");
    if (!priv || !priv->blend_rgb)
        return true;
    if (x < 0 || y < 0 || w <= 0 || h <= 0 || w > INT_MAX / 4 ||
            stride < w * 4 ||
            (size_t) stride > SIZE_MAX / (size_t) h) {
        free(priv->blend_rgb);
        priv->blend_rgb = NULL;
        priv->blend_alloc_size = 0;
        priv->blend_stride = 0;
        priv->blend_mode = ASS_BLEND_NORMAL;
        return false;
    }

    size_t public_offset = (size_t) (img->rgba - priv->buffer);
    size_t view_y = public_offset / (size_t) img->stride;
    size_t view_x_bytes = public_offset % (size_t) img->stride;
    size_t src_y = view_y + (size_t) y;
    size_t src_x_bytes = view_x_bytes + (size_t) x * 4;
    size_t row_bytes = (size_t) w * 4;
    bool source_valid = src_x_bytes + row_bytes <=
        (size_t) priv->blend_stride;
    size_t source_start = 0;
    if (source_valid && src_y <= SIZE_MAX / (size_t) priv->blend_stride) {
        source_start = src_y * (size_t) priv->blend_stride;
        source_valid = source_start <= SIZE_MAX - src_x_bytes;
        source_start += src_x_bytes;
    } else {
        source_valid = false;
    }
    size_t last_row = (size_t) (h - 1) * (size_t) priv->blend_stride;
    source_valid = source_valid && source_start <= priv->blend_alloc_size &&
        last_row <= priv->blend_alloc_size - source_start &&
        row_bytes <= priv->blend_alloc_size - source_start - last_row;
    if (!source_valid) {
        free(priv->blend_rgb);
        priv->blend_rgb = NULL;
        priv->blend_alloc_size = 0;
        priv->blend_stride = 0;
        priv->blend_mode = ASS_BLEND_NORMAL;
        return false;
    }

    size_t size = (size_t) stride * (size_t) h;
    uint8_t *buffer = malloc(size);
    if (!buffer) {
        free(priv->blend_rgb);
        priv->blend_rgb = NULL;
        priv->blend_alloc_size = 0;
        priv->blend_stride = 0;
        priv->blend_mode = ASS_BLEND_NORMAL;
        return false;
    }
    const uint8_t *source = priv->blend_rgb + source_start;
    for (int row = 0; row < h; row++)
        memcpy(buffer + (size_t) row * stride,
               source + (size_t) row * priv->blend_stride, row_bytes);
    free(priv->blend_rgb);
    priv->blend_rgb = buffer;
    priv->blend_alloc_size = size;
    priv->blend_stride = stride;
    return true;
}

void ass_rgba_images_set_owner(ASS_ImageRGBA *img, ASS_RGBAOwner owner,
                               const char *operation)
{
    while (img) {
#ifndef NDEBUG
        RgbaDebugAllocation *allocation;
        ASS_ImageRGBAPriv *rgba_priv = rgba_debug_validate_image(
            img, operation, &allocation);
        ASS_ImageRGBA *next = rgba_priv->result.next;
        rgba_debug_lock();
        rgba_priv->owner = owner;
        allocation->last_operation = operation;
        rgba_debug_unlock();
#else
        ASS_ImageRGBA *next = img->next;
        (void) owner;
        (void) operation;
#endif
        img = next;
    }
}

bool ass_rgba_image_clip_to_frame(ASS_Renderer *priv, ASS_ImageRGBA *img)
{
    if (!priv || !img)
        return false;
    if (!ass_rgba_image_view_valid(img, "clip to frame"))
        return false;

    int64_t x0 = img->dst_x;
    int64_t y0 = img->dst_y;
    int64_t x1 = x0 + img->w;
    int64_t y1 = y0 + img->h;
    if (x1 <= 0 || y1 <= 0 || x0 >= priv->width || y0 >= priv->height)
        return false;

    if (x0 < 0 || y0 < 0 || x1 > priv->width || y1 > priv->height) {
        int left = (int) FFMAX(0, x0), top = (int) FFMAX(0, y0);
        img->rgba += (size_t) (left - x0) * 4 + (size_t) (top - y0) * img->stride;
        img->w = (int) FFMIN(x1, priv->width) - left;
        img->h = (int) FFMIN(y1, priv->height) - top;
        img->dst_x = left;
        img->dst_y = top;
        if (!ass_rgba_image_view_valid(img, "clip result"))
            return false;
    }
    for (int y = 0; y < img->h; y++) {
        uint8_t *row = img->rgba + (size_t) y * img->stride;
        for (int x = 0; x < img->w; x++)
            if (row[4 * x + 3])
                return true;
    }

    return false;
}

static ASS_ImageRGBA *convert_images_to_rgba(ASS_Renderer *priv, ASS_Image *imgs)
{
    ASS_ImageRGBA *head = NULL;
    ASS_ImageRGBA **tail = &head;
    for (ASS_Image *cur = imgs; cur; cur = cur->next) {
        if (cur->w <= 0 || cur->h <= 0 || cur->stride <= 0 || !cur->bitmap)
            continue;
        ASS_ImageRGBA *node = ass_rgba_image_alloc(
            priv, cur->w, cur->h, cur->dst_x, cur->dst_y, cur->type,
            ASS_RGBA_OWNER_FRAME_RESULT, "legacy image conversion");
        if (!node)
            continue;
        int stride = node->stride;
        uint8_t *rgba = node->rgba;
        uint32_t color = cur->color;
        uint8_t base_alpha = 255 - _a(color);
        for (int y = 0; y < cur->h; y++) {
            const uint8_t *src = cur->bitmap + y * cur->stride;
            uint8_t *dst = rgba + y * stride;
            for (int x = 0; x < cur->w; x++) {
                uint8_t cov = src[x];
                uint8_t A = (uint8_t) ((cov * base_alpha + 127) / 255);
                dst[4 * x + 0] = (uint8_t) ((_r(color) * A + 127) / 255);
                dst[4 * x + 1] = (uint8_t) ((_g(color) * A + 127) / 255);
                dst[4 * x + 2] = (uint8_t) ((_b(color) * A + 127) / 255);
                dst[4 * x + 3] = A;
            }
        }
        if (!ass_rgba_image_clip_to_frame(priv, node)) {
            ass_rgba_image_free(priv, node);
            continue;
        }
        *tail = node;
        tail = &node->next;
    }
    return head;
}

/* With original transmittance T above this surface and common mask opacity
 * m, scale its premultiplied RGBA by m*T/(1-m+m*T). The resulting ordered
 * source-over stack equals masking the completed artwork once, rather than
 * making intersecting borders/shadows increasingly opaque. Q16 transmittance
 * avoids cumulative byte rounding; straight blend RGB remains untouched. */
static void positioned_alpha_scale_pixel(uint8_t pixel[4], unsigned opacity,
                                          unsigned transmittance)
{
    if (opacity == 255)
        return; // Including hidden pixels: an opaque mask is an exact identity.
    if (!opacity) {
        memset(pixel, 0, 4);
        return;
    }
    unsigned numerator = opacity * transmittance;
    unsigned denominator = 255u * 65535 - opacity * (65535 - transmittance);
    for (int c = 0; c < 4; c++)
        pixel[c] = (pixel[c] * numerator + denominator / 2) / denominator;
}

static void prepare_positioned_alpha_slide(const ASS_Renderer *renderer,
                                            const PositionedAlphaMask *mask,
                                            MangetsuGradientSlideSampler *sampler)
{
    GradientScriptMapping mapping = {
        .scale_x = (double) renderer->frame_content_width / renderer->track->PlayResX,
        .scale_y = (double) renderer->frame_content_height / renderer->track->PlayResY,
        .origin_x = renderer->settings.left_margin,
        .origin_y = renderer->settings.top_margin,
    };
    ass_gradient_slide_prepare(sampler, &mask->gradient, (GradientRect) {0}, mapping);
}

static uint8_t positioned_alpha_opacity(const PositionedAlphaMask *mask,
                                        const MangetsuGradientSlideSampler *slide,
                                        int x, int y)
{
    if (slide)
        return 255 - ass_gradient_slide_sample(slide, x + 0.5, y + 0.5, 0, 0, 0, true);
    uint8_t alpha;
    return ass_mangetsu_positioned_gradient_sample_alpha(&mask->gradient,
        x + 0.5, y + 0.5, &alpha) ? 255 - alpha : 255;
}

/* Allocation-free, front-to-back fallback: upper surfaces are still original.
 * It has the same coverage math, with extra tile searches only on OOM. */
static void positioned_alpha_apply_without_scratch(ASS_Renderer *renderer,
                                                   ASS_ImageRGBA *images)
{
    for (ASS_ImageRGBA *img = images; img; img = img->next) {
        PositionedAlphaMask *mask = ((ASS_ImageRGBAPriv *) img)->positioned_alpha_mask;
        if (!mask || !ass_rgba_image_view_valid(img, "positioned alpha fallback"))
            continue;
        int x0 = FFMAX(img->dst_x, 0), y0 = FFMAX(img->dst_y, 0);
        int x1 = FFMIN((int64_t) img->dst_x + img->w, renderer->width);
        int y1 = FFMIN((int64_t) img->dst_y + img->h, renderer->height);
        MangetsuGradientSlideSampler sampler;
        bool slide = mask->gradient.slide != NULL;
        if (slide)
            prepare_positioned_alpha_slide(renderer, mask, &sampler);
        for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
            uint8_t opacity = positioned_alpha_opacity(mask, slide ? &sampler : NULL, x, y);
            if (opacity == 255)
                continue;
            unsigned transmittance = 65535;
            for (ASS_ImageRGBA *above = img->next; above; above = above->next) {
                if (((ASS_ImageRGBAPriv *) above)->positioned_alpha_mask != mask ||
                        x < above->dst_x || y < above->dst_y ||
                        (int64_t) x >= (int64_t) above->dst_x + above->w ||
                        (int64_t) y >= (int64_t) above->dst_y + above->h)
                    continue;
                const uint8_t *p = above->rgba + (size_t) (y - above->dst_y) * above->stride +
                    (size_t) (x - above->dst_x) * 4;
                transmittance = (transmittance * (255 - p[3]) + 127) / 255;
            }
            uint8_t *p = img->rgba + (size_t) (y - img->dst_y) * img->stride +
                (size_t) (x - img->dst_x) * 4;
            positioned_alpha_scale_pixel(p, opacity, transmittance);
        }
    }
}

static uint64_t positioned_alpha_hash_value(uint64_t hash, uint64_t value)
{
    return (hash ^ value) * UINT64_C(1099511628211);
}

static uint64_t positioned_alpha_hash_double(uint64_t hash, double value)
{
    uint64_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return positioned_alpha_hash_value(hash, bits);
}

static uint64_t positioned_alpha_hash_paint(uint64_t hash, const MangetsuGradientLayer *g)
{
    const double values[] = {g->angle, g->script_x1, g->script_y1,
        g->script_x2, g->script_y2, g->positioned_rect.left, g->positioned_rect.top,
        g->positioned_rect.right, g->positioned_rect.bottom};
    for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); i++)
        hash = positioned_alpha_hash_double(hash, values[i]);
    hash = positioned_alpha_hash_value(hash, g->n_stops);
    for (int stop = 0; stop < g->n_stops; stop++) {
        hash = positioned_alpha_hash_double(hash, g->stops[stop].offset);
        hash = positioned_alpha_hash_value(hash, g->stops[stop].color);
    }
    return hash;
}

/* ASS_Image change detection cannot see this independent RGBA-only effect.
 * Hash its numeric snapshot and surface assignment, never pointers/padding. */
static uint64_t positioned_alpha_fingerprint(ASS_ImageRGBA *images)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    for (ASS_ImageRGBA *img = images; img; img = img->next) {
        PositionedAlphaMask *mask = ((ASS_ImageRGBAPriv *) img)->positioned_alpha_mask;
        if (!mask)
            continue;
        const MangetsuGradientLayer *g = &mask->gradient;
        for (const MangetsuGradientSlide *slide = g->slide; slide; slide = g->slide) {
            hash = positioned_alpha_hash_double(hash, slide->width);
            hash = positioned_alpha_hash_double(hash, slide->progress);
            if (slide->direction.set) {
                hash = positioned_alpha_hash_value(hash, 1);
                hash = positioned_alpha_hash_double(hash, slide->direction.angle);
            }
            hash = positioned_alpha_hash_paint(hash, &slide->target);
            g = &slide->source;
        }
        hash = positioned_alpha_hash_paint(hash, g);
        const int geometry[] = {img->dst_x, img->dst_y, img->w, img->h, img->type};
        for (unsigned i = 0; i < sizeof(geometry) / sizeof(geometry[0]); i++)
            hash = positioned_alpha_hash_value(hash, (uint32_t) geometry[i]);
    }
    return hash ? hash : 1;
}

uint64_t ass_rgba_apply_positioned_alpha(ASS_Renderer *renderer, ASS_ImageRGBA *images)
{
    size_t count = 0;
    for (ASS_ImageRGBA *img = images; img; img = img->next)
        if (((ASS_ImageRGBAPriv *) img)->positioned_alpha_mask)
            count++;
    if (!count)
        return 0;
    uint64_t fingerprint = positioned_alpha_fingerprint(images);
    ASS_ImageRGBA **tiles = ass_realloc_array(NULL, count, sizeof(*tiles));
    unsigned *transmittance = ass_realloc_array(NULL, renderer->width, sizeof(*transmittance));
    uint8_t *opacities = malloc(renderer->width);
    if (!tiles || !transmittance || !opacities) {
        free(tiles); free(transmittance); free(opacities);
        positioned_alpha_apply_without_scratch(renderer, images);
        goto release;
    }
    size_t n = 0;
    for (ASS_ImageRGBA *img = images; img; img = img->next)
        if (((ASS_ImageRGBAPriv *) img)->positioned_alpha_mask &&
                ass_rgba_image_view_valid(img, "positioned alpha surface"))
            tiles[n++] = img;
    for (size_t group = 0; group < n; group++) {
        PositionedAlphaMask *mask = ((ASS_ImageRGBAPriv *) tiles[group])->positioned_alpha_mask;
        bool seen = false;
        for (size_t i = 0; i < group; i++)
            seen |= ((ASS_ImageRGBAPriv *) tiles[i])->positioned_alpha_mask == mask;
        bool slide = mask->gradient.slide != NULL;
        if (seen || (!slide && !mask->gradient.positioned_rect.valid))
            continue;
        bool opaque = true;
        for (int stop = 0; stop < mask->gradient.n_stops; stop++)
            opaque &= mask->gradient.stops[stop].color == 0;
        if (!slide && opaque)
            continue;
        MangetsuGradientSlideSampler sampler;
        if (slide)
            prepare_positioned_alpha_slide(renderer, mask, &sampler);
        const MangetsuGradientPositionedRect *rect = &mask->gradient.positioned_rect;
        int x0 = renderer->width, x1 = 0, y0 = renderer->height, y1 = 0;
        for (size_t i = group; i < n; i++) {
            ASS_ImageRGBA *img = tiles[i];
            if (((ASS_ImageRGBAPriv *) img)->positioned_alpha_mask != mask)
                continue;
            x0 = FFMIN(x0, FFMAX(img->dst_x, 0));
            y0 = FFMIN(y0, FFMAX(img->dst_y, 0));
            x1 = FFMAX(x1, FFMIN((int64_t) img->dst_x + img->w, renderer->width));
            y1 = FFMAX(y1, FFMIN((int64_t) img->dst_y + img->h, renderer->height));
        }
        // Match positioned color inclusion at pixel centers, without casting huge coordinates.
        if (!slide) {
            x0 = FFMAX(x0, (int) fmin(renderer->width, fmax(0, ceil(rect->left - 0.5))));
            y0 = FFMAX(y0, (int) fmin(renderer->height, fmax(0, ceil(rect->top - 0.5))));
            x1 = FFMIN(x1, (int) fmin(renderer->width, fmax(0, floor(rect->right - 0.5) + 1)));
            y1 = FFMIN(y1, (int) fmin(renderer->height, fmax(0, floor(rect->bottom - 0.5) + 1)));
        }
        for (int y = y0; y < y1; y++) {
            for (int x = x0; x < x1; x++) {
                transmittance[x] = 65535;
                opacities[x] = positioned_alpha_opacity(mask, slide ? &sampler : NULL, x, y);
            }
            for (size_t i = n; i-- > group;) {
                ASS_ImageRGBA *img = tiles[i];
                if (((ASS_ImageRGBAPriv *) img)->positioned_alpha_mask != mask ||
                        y < img->dst_y || (int64_t) y >= (int64_t) img->dst_y + img->h)
                    continue;
                int left = FFMAX(x0, img->dst_x);
                int right = FFMIN(x1, (int64_t) img->dst_x + img->w);
                uint8_t *row = img->rgba + (size_t) (y - img->dst_y) * img->stride;
                for (int x = left; x < right; x++) {
                    uint8_t *p = row + (size_t) (x - img->dst_x) * 4;
                    unsigned alpha = p[3];
                    positioned_alpha_scale_pixel(p, opacities[x], transmittance[x]);
                    transmittance[x] = (transmittance[x] * (255 - alpha) + 127) / 255;
                }
            }
        }
    }
    free(tiles); free(transmittance); free(opacities);
release:
    // Returned hardware-compatible tiles own no mutable mask state. Also makes
    // accidental repeat calls identities and avoids references crossing frames.
    for (ASS_ImageRGBA *img = images; img; img = img->next)
        ass_rgba_image_set_positioned_alpha(img, NULL);
    return fingerprint;
}

static ASS_ImageRGBA *render_frame_rgba(ASS_Renderer *priv, ASS_Track *track,
                                       long long now, int *detect_change,
                                       bool automatic)
{
    ASS_ImageRGBA *rgba_root = NULL;
    ASS_ImageRGBA **rgba_tail = &rgba_root;

    if (!ass_start_frame(priv, track, now)) {
        if (detect_change)
            *detect_change = 2;
        return NULL;
    }

    priv->defer_rgba = automatic;
    int cnt = ass_render_frame_events(priv, true);

    if (cnt > 0)
        qsort(priv->eimg, cnt, sizeof(EventImages), ass_cmp_event_layer);

    EventImages *last = priv->eimg;
    for (int i = 1; i < cnt; i++)
        if (last->event->Layer != priv->eimg[i].event->Layer) {
            ass_fix_collisions(priv, last, priv->eimg + i - last);
            last = priv->eimg + i;
        }
    if (cnt > 0)
        ass_fix_collisions(priv, last, priv->eimg + cnt - last);

    ASS_Image **tail = &priv->images_root;
    priv->n_rendered_events = cnt;
    uint64_t alpha_fingerprint = 0;
    bool has_gradient_slide = false;
    for (int i = 0; i < cnt; i++) {
        has_gradient_slide |= priv->eimg[i].has_gradient_slide;
        ASS_Image *cur = priv->eimg[i].imgs;
        while (cur) {
            *tail = cur;
            tail = &cur->next;
            cur = cur->next;
        }
        if (priv->eimg[i].has_positioned_alpha) {
            uint64_t fingerprint = ass_rgba_apply_positioned_alpha(priv, priv->eimg[i].imgs_rgba);
            if (fingerprint)
                alpha_fingerprint = positioned_alpha_hash_value(alpha_fingerprint, fingerprint);
        }
        ASS_ImageRGBA *rcur = priv->eimg[i].imgs_rgba;
        /* Transfer the entire event-local list before exposing any node in
         * the frame result. This prevents two list heads owning one node. */
        priv->eimg[i].imgs_rgba = NULL;
        while (rcur) {
            ASS_ImageRGBA *next = rcur->next;
            rcur->next = NULL;
            if (ass_rgba_image_clip_to_frame(priv, rcur)) {
                ass_rgba_images_set_owner(rcur, ASS_RGBA_OWNER_FRAME_RESULT,
                                          "event-to-frame transfer");
                *rgba_tail = rcur;
                rgba_tail = &rcur->next;
            } else {
                ass_rgba_image_free(priv, rcur);
            }
            rcur = next;
        }
    }

    ass_frame_ref(priv->images_root);

    if (detect_change) {
        *detect_change = ass_detect_change(priv);
        if (alpha_fingerprint != priv->positioned_alpha_fingerprint ||
                has_gradient_slide || priv->frame_has_gradient_slide)
            *detect_change = 2;
    }
    priv->positioned_alpha_fingerprint = alpha_fingerprint;
    priv->frame_has_gradient_slide = has_gradient_slide;

    ass_frame_unref(priv->prev_images_root);
    priv->prev_images_root = NULL;

    if (!automatic && !rgba_root && priv->images_root && !priv->frame_needs_rgba)
        rgba_root = convert_images_to_rgba(priv, priv->images_root);

    if (track->parser_priv->prune_delay >= 0)
        ass_prune_events(track, now - track->parser_priv->prune_delay);

    ass_rgba_images_set_owner(rgba_root, ASS_RGBA_OWNER_CALLER,
                              "frame result return");
    return rgba_root;
}

ASS_ImageRGBA *ass_render_frame_rgba(ASS_Renderer *priv, ASS_Track *track,
                                     long long now, int *detect_change)
{
    return render_frame_rgba(priv, track, now, detect_change, false);
}

ASS_RenderResult ass_render_frame_auto(ASS_Renderer *priv, ASS_Track *track,
                                       long long now, int *detect_change)
{
    ASS_ImageRGBA *rgba = render_frame_rgba(priv, track, now, detect_change, true);
    ASS_RenderResult result = {0};
    result.imgs = priv ? priv->images_root : NULL;
    if (priv && priv->frame_needs_rgba) {
        result.use_rgba = 1;
        result.imgs_rgba = rgba;
    } else {
        ass_free_images_rgba(rgba);
    }
    return result;
}

void ass_free_images_rgba(ASS_ImageRGBA *img)
{
    while (img) {
#ifndef NDEBUG
        ASS_ImageRGBAPriv *rgba_priv = rgba_debug_validate_image(
            img, "frame result cleanup", NULL);
        ASS_ImageRGBA *next = rgba_priv->result.next;
#else
        ASS_ImageRGBA *next = img->next;
#endif
        ass_rgba_image_free(NULL, img);
        img = next;
    }
}

static void compose_normal_row(const uint8_t *src, uint8_t *out,
                               int width, uint8_t alpha_mask)
{
    for (int x = 0; x < width; x++, src += 4, out += 4) {
        unsigned inv_alpha = 255 - src[3];
        out[0] = (uint8_t) (src[2] + out[0] * inv_alpha / 255);
        out[1] = (uint8_t) (src[1] + out[1] * inv_alpha / 255);
        out[2] = (uint8_t) (src[0] + out[2] * inv_alpha / 255);
        out[3] &= alpha_mask;
    }
}

#if defined(COMPOSE_BGRA_SSE2) || defined(COMPOSE_BGRA_NEON)
static bool overlapping_row(const uint8_t *src, const uint8_t *out, int width)
{
    uintptr_t s = (uintptr_t) src, d = (uintptr_t) out;
    return (s < d ? d - s : s - d) < (size_t) width * 4;
}
#endif

#ifdef COMPOSE_BGRA_SSE2
static inline __m128i compose_words_sse2(__m128i src, __m128i dst)
{
    __m128i mask = _mm_set1_epi16(255), one = _mm_set1_epi16(1);
    __m128i alpha = _mm_shufflelo_epi16(src, 0xff);
    alpha = _mm_shufflehi_epi16(alpha, 0xff);
    __m128i product = _mm_mullo_epi16(dst, _mm_sub_epi16(mask, alpha));
    // All products are <= 65025. This is floor(product / 255).
    product = _mm_add_epi16(product, one);
    product = _mm_srli_epi16(_mm_add_epi16(product, _mm_srli_epi16(product, 8)), 8);
    return _mm_and_si128(_mm_add_epi16(src, product), mask);
}

static void compose_normal_row_sse2(const uint8_t *src, uint8_t *out,
                                    int width, uint8_t alpha_mask)
{
    if (!overlapping_row(src, out, width)) {
        __m128i zero = _mm_setzero_si128();
        __m128i red_blue = _mm_set1_epi32(0x00ff00ff);
        __m128i rgb = _mm_set1_epi32(0x00ffffff);
        __m128i alpha = _mm_set1_epi32((int) ((uint32_t) alpha_mask << 24));
        for (; width >= 4; width -= 4, src += 16, out += 16) {
            __m128i color = _mm_loadu_si128((const __m128i *) src);
            __m128i dst = _mm_loadu_si128((const __m128i *) out);
            __m128i rb = _mm_and_si128(color, red_blue);
            color = _mm_or_si128(_mm_andnot_si128(red_blue, color),
                _mm_or_si128(_mm_slli_epi32(rb, 16), _mm_srli_epi32(rb, 16)));
            __m128i lo = compose_words_sse2(_mm_unpacklo_epi8(color, zero),
                                            _mm_unpacklo_epi8(dst, zero));
            __m128i hi = compose_words_sse2(_mm_unpackhi_epi8(color, zero),
                                            _mm_unpackhi_epi8(dst, zero));
            __m128i blended = _mm_packus_epi16(lo, hi);
            _mm_storeu_si128((__m128i *) out,
                _mm_or_si128(_mm_and_si128(blended, rgb), _mm_and_si128(dst, alpha)));
        }
    }
    compose_normal_row(src, out, width, alpha_mask);
}
#endif

#ifdef COMPOSE_BGRA_NEON
static inline uint8x8_t compose_bytes_neon(uint8x8_t src, uint8x8_t dst, uint8x8_t inv_alpha)
{
    uint16x8_t product = vaddq_u16(vmull_u8(dst, inv_alpha), vdupq_n_u16(1));
    uint8x8_t scaled = vshrn_n_u16(vaddq_u16(product, vshrq_n_u16(product, 8)), 8);
    return vadd_u8(src, scaled);
}

static void compose_normal_row_neon(const uint8_t *src, uint8_t *out,
                                    int width, uint8_t alpha_mask)
{
    if (!overlapping_row(src, out, width)) {
        const uint8x16_t bgra = {2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15};
        const uint8x16_t replicate_a = {3, 3, 3, 3, 7, 7, 7, 7, 11, 11, 11, 11, 15, 15, 15, 15};
        const uint8x16_t rgb = {255, 255, 255, 0, 255, 255, 255, 0,
                                255, 255, 255, 0, 255, 255, 255, 0};
        uint8x16_t alpha = vandq_u8(vmvnq_u8(rgb), vdupq_n_u8(alpha_mask));
        for (; width >= 4; width -= 4, src += 16, out += 16) {
            uint8x16_t color = vld1q_u8(src), dst = vld1q_u8(out);
            uint8x16_t inv = vmvnq_u8(vqtbl1q_u8(color, replicate_a));
            color = vqtbl1q_u8(color, bgra);
            uint8x16_t blended = vcombine_u8(
                compose_bytes_neon(vget_low_u8(color), vget_low_u8(dst), vget_low_u8(inv)),
                compose_bytes_neon(vget_high_u8(color), vget_high_u8(dst), vget_high_u8(inv)));
            vst1q_u8(out, vorrq_u8(vandq_u8(blended, rgb), vandq_u8(dst, alpha)));
        }
    }
    compose_normal_row(src, out, width, alpha_mask);
}
#endif

ComposeNormalRowFunc *ass_select_compose_normal_row(unsigned flags)
{
#ifdef COMPOSE_BGRA_SSE2
    if (flags & ASS_CPU_FLAG_X86_SSE2)
        return compose_normal_row_sse2;
#elif defined(COMPOSE_BGRA_NEON)
    if (flags & ASS_CPU_FLAG_ARM_NEON)
        return compose_normal_row_neon;
#endif
    (void) flags;
    return NULL;
}

static int composite_images_bgra(ASS_ImageRGBA *img, uint8_t *dst,
                                 int width, int height, int stride,
                                 uint8_t alpha_mask)
{
    int64_t stride_abs = stride < 0 ? -(int64_t) stride : stride;
    if (!dst || width <= 0 || height <= 0 || !stride ||
            (int64_t) width * 4 > stride_abs)
        return -1;

    /* Validate the complete list before modifying dst so callers may safely
     * fall back to their normal compositor on error. */
    for (ASS_ImageRGBA *cur = img; cur; cur = cur->next)
        if (!ass_rgba_image_view_valid(cur, "BGRA composition preflight"))
            return -1;

    for (ASS_ImageRGBA *cur = img; cur; cur = cur->next) {
        ASS_ImageRGBAPriv *priv = ass_rgba_image_private(cur, "BGRA composition");

        int64_t tile_left = cur->dst_x;
        int64_t tile_top = cur->dst_y;
        int x0 = tile_left <= 0 ? 0 :
            tile_left >= width ? width : (int) tile_left;
        int y0 = tile_top <= 0 ? 0 :
            tile_top >= height ? height : (int) tile_top;
        int64_t tile_right = tile_left + cur->w;
        int64_t tile_bottom = tile_top + cur->h;
        int x1 = tile_right <= 0 ? 0 :
            tile_right >= width ? width : (int) tile_right;
        int y1 = tile_bottom <= 0 ? 0 :
            tile_bottom >= height ? height : (int) tile_bottom;
        if (x0 >= x1 || y0 >= y1)
            continue;
        int source_x = x0 - cur->dst_x;
        int source_y = y0 - cur->dst_y;
        const uint8_t *rgba = cur->rgba + (size_t) source_y * cur->stride +
            (size_t) source_x * 4;

        const uint8_t *blend_rgb = NULL;
        ASS_BlendMode mode = priv->blend_mode;
        if (mode < ASS_BLEND_NORMAL || mode > ASS_BLEND_SUBSTRACT_INVERSE)
            mode = ASS_BLEND_NORMAL;
        if (mode != ASS_BLEND_NORMAL && priv->blend_rgb) {
            size_t offset = (size_t) (cur->rgba - priv->buffer);
            size_t blend_y = offset / (size_t) cur->stride + (size_t) source_y;
            size_t blend_x = offset % (size_t) cur->stride +
                (size_t) source_x * 4;
            size_t row_bytes = (size_t) (x1 - x0) * 4;
            bool blend_valid = blend_x + row_bytes <=
                (size_t) priv->blend_stride &&
                blend_y <= SIZE_MAX / (size_t) priv->blend_stride;
            size_t blend_start = blend_valid ?
                blend_y * (size_t) priv->blend_stride : 0;
            blend_valid = blend_valid && blend_start <= SIZE_MAX - blend_x;
            blend_start += blend_valid ? blend_x : 0;
            size_t last_row = (size_t) (y1 - y0 - 1) *
                (size_t) priv->blend_stride;
            blend_valid = blend_valid &&
                blend_start <= priv->blend_alloc_size &&
                last_row <= priv->blend_alloc_size - blend_start &&
                row_bytes <= priv->blend_alloc_size - blend_start - last_row;
            if (blend_valid)
                blend_rgb = priv->blend_rgb + blend_start;
            else
                mode = ASS_BLEND_NORMAL;
        } else {
            mode = ASS_BLEND_NORMAL;
        }

        if (mode == ASS_BLEND_NORMAL) {
            ComposeNormalRowFunc *compose_row = priv->compose_normal_row;
            if (!compose_row || x1 - x0 < 16)
                compose_row = compose_normal_row;
            for (int y = y0; y < y1; y++)
                compose_row(rgba + (size_t) (y - y0) * cur->stride,
                    dst + (ptrdiff_t) y * stride + (size_t) x0 * 4, x1 - x0, alpha_mask);
            continue;
        }
        for (int y = y0; y < y1; y++) {
            const uint8_t *src = rgba + (size_t) (y - y0) * cur->stride;
            const uint8_t *straight = blend_rgb + (size_t) (y - y0) * priv->blend_stride;
            uint8_t *out = dst + (ptrdiff_t) y * stride + (size_t) x0 * 4;
            for (int x = 0; x < x1 - x0; x++) {
                unsigned alpha = src[4 * x + 3];
                if (alpha) {
                    for (int c = 0; c < 3; c++) {
                        int source_channel = 2 - c;
                        out[4 * x + c] = ass_blend_compose_channel(
                            mode, straight[4 * x + source_channel],
                            out[4 * x + c], (uint8_t) alpha);
                    }
                }
                out[4 * x + 3] &= alpha_mask;
            }
        }
    }
    return 0;
}

int ass_composite_images_bgra(ASS_ImageRGBA *img, uint8_t *dst,
                              int width, int height, int stride)
{
    return composite_images_bgra(img, dst, width, height, stride, 0);
}

int ass_composite_images_bgra_preserve_alpha(ASS_ImageRGBA *img, uint8_t *dst,
                                             int width, int height, int stride)
{
    return composite_images_bgra(img, dst, width, height, stride, UINT8_MAX);
}
