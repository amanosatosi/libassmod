/*
 * Copyright (C) 2006 Evgeniy Stepanov <eugeni.stepanov@gmail.com>
 * Copyright (C) 2009 Grigori Goronzy <greg@geekmind.org>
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

#ifndef LIBASS_RENDER_H
#define LIBASS_RENDER_H

#include <inttypes.h>
#include <stdbool.h>
#include <string.h>
#include <fribidi.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_GLYPH_H
#include FT_SYNTHESIS_H
#include <hb.h>

#include "ass.h"
#include "ass_font.h"
#include "ass_bitmap.h"
#include "ass_cache.h"
#include "ass_utils.h"
#include "ass_fontselect.h"
#include "ass_library.h"
#include "ass_drawing.h"
#include "ass_curved_text.h"
#include "ass_scroll.h"
#include "ass_chat.h"
#include "ass_distort.h"
#include "ass_bitmap.h"
#include "ass_rasterizer.h"
#include "gradient.h"
#include "ass_expression.h"

#define cmp_event_layer ass_cmp_event_layer
#define fix_collisions ass_fix_collisions


#define GLYPH_CACHE_MAX 10000
#define MEGABYTE (1024 * 1024)
#define BITMAP_CACHE_MAX_SIZE (128 * MEGABYTE)
#define COMPOSITE_CACHE_RATIO 2
#define COMPOSITE_CACHE_MAX_SIZE (BITMAP_CACHE_MAX_SIZE / COMPOSITE_CACHE_RATIO)
#define RGBA_OUTPUT_MAX_SIZE BITMAP_CACHE_MAX_SIZE

#define PARSED_FADE (1<<0)
#define PARSED_A    (1<<1)
#define PARSED_BORDER_STYLE (1<<2)
#define PARSED_TAN  (1<<3)

typedef struct {
    ASS_Image result;
    CompositeHashValue *source;
    unsigned char *buffer;
    size_t ref_count;
} ASS_ImagePriv;

typedef enum {
    ASS_RGBA_OWNER_NEW = 0,
    ASS_RGBA_OWNER_EVENT,
    ASS_RGBA_OWNER_FRAME_RESULT,
    ASS_RGBA_OWNER_CALLER,
    ASS_RGBA_OWNER_FREED,
} ASS_RGBAOwner;

typedef enum {
    ASS_BLEND_NORMAL = 0,
    ASS_BLEND_OVERLAY,
    ASS_BLEND_ADD,
    ASS_BLEND_SUBSTRACT,
    ASS_BLEND_MULTIPLY,
    ASS_BLEND_SCREEN,
    ASS_BLEND_DIFFERENCE,
    /* Undocumented, but accepted by the VSFilterMod parser. */
    ASS_BLEND_SUBSTRACT_REVERSE,
    ASS_BLEND_SUBSTRACT_INVERSE,
} ASS_BlendMode;

static inline uint8_t ass_blend_div255(unsigned value)
{
    return (uint8_t) ((value + 1 + ((value + 1) >> 8)) >> 8);
}

static inline uint8_t ass_blend_channel(ASS_BlendMode mode,
                                        uint8_t source, uint8_t destination)
{
    switch (mode) {
    case ASS_BLEND_OVERLAY:
        return destination < 128 ?
            2 * ass_blend_div255(source * destination) :
            255 - 2 * ass_blend_div255((255 - source) * (255 - destination));
    case ASS_BLEND_ADD:
        return source > 255 - destination ? 255 : source + destination;
    case ASS_BLEND_SUBSTRACT:
        return source > destination ? source - destination : 0;
    case ASS_BLEND_MULTIPLY:
        return ass_blend_div255(source * destination);
    case ASS_BLEND_SCREEN:
        return 255 - ass_blend_div255((255 - source) * (255 - destination));
    case ASS_BLEND_DIFFERENCE:
        return source > destination ? source - destination : destination - source;
    case ASS_BLEND_SUBSTRACT_REVERSE:
        return source > destination ? source - destination : 0;
    case ASS_BLEND_SUBSTRACT_INVERSE: {
        uint8_t inverted = 255 - destination;
        return source > inverted ? source - inverted : 0;
    }
    case ASS_BLEND_NORMAL:
    default:
        return source;
    }
}

static inline uint8_t ass_blend_compose_channel(ASS_BlendMode mode,
                                                 uint8_t source,
                                                 uint8_t destination,
                                                 uint8_t alpha)
{
    uint8_t blended = ass_blend_channel(mode, source, destination);
    return (uint8_t) ((destination * (256 - alpha) +
                       blended * (alpha + 1)) >> 8);
}

/* One immutable override snapshot shared by glyphs, never by dialogue events.
 * Context owns the pool; rendered tiles hold references until final masking. */
typedef struct PositionedAlphaMask {
    MangetsuGradientLayer gradient;
    unsigned references;
    struct PositionedAlphaMask *next;
} PositionedAlphaMask;

enum { STYLE_PAINT_BORDER = 5, STYLE_PAINT_BOX = 15,
       STYLE_PAINT_WAITING = 25, STYLE_PAINT_GLOBAL = 26,
       STYLE_PAINT_TARGETS = 27 };

typedef struct {
    double global;
    double target[STYLE_PAINT_TARGETS][2];
    GradientSlideDirection direction;
} GradientSlideSettings;

typedef struct ass_image_rgba_priv {
    ASS_ImageRGBA result;
    /* Always the exact base returned by ass_aligned_alloc(), never a view. */
    uint8_t *buffer;
    size_t alloc_size;
    /* Exact straight source RGB, allocated only for non-normal blend tiles. */
    uint8_t *blend_rgb;
    size_t blend_alloc_size;
    int blend_stride;
    ASS_BlendMode blend_mode;
    PositionedAlphaMask *positioned_alpha_mask;
#ifndef NDEBUG
    uint64_t magic;
    uint64_t allocation_id;
    ASS_RGBAOwner owner;
    bool alive;
#endif
} ASS_ImageRGBAPriv;

typedef struct {
    int frame_width;
    int frame_height;
    int storage_width;          // video width before any rescaling
    int storage_height;         // video height before any rescaling
    double font_size_coeff;     // font size multiplier
    double line_spacing;        // additional line spacing (in frame pixels)
    double line_position;       // vertical position for subtitles, 0-100 (0 = no change)
    int top_margin;             // height of top margin. Video frame is shifted down by top_margin.
    int bottom_margin;          // height of bottom margin. (frame_height - top_margin - bottom_margin) is original video height.
    int left_margin;
    int right_margin;
    int use_margins;            // 0 - place all subtitles inside original frame
    // 1 - place subtitles (incl. toptitles) in full display frame incl. margins
    double par;                 // user defined pixel aspect ratio (0 = unset)
    ASS_Hinting hinting;
    ASS_ShapingLevel shaper;
    int selective_style_overrides; // ASS_OVERRIDE_* flags

    char *default_font;
    char *default_family;
} ASS_Settings;

// a rendered event
typedef struct {
    ASS_Image *imgs;
    ASS_ImageRGBA *imgs_rgba;
    int top, height, left, width;
    int detect_collisions;
    int shift_direction;
    ASS_Event *event;
    bool needs_rgba;
    bool has_positioned_alpha;
    bool has_gradient_slide;
    unsigned column_mask;
    ASS_DRect perspective_rect;
    ASS_DVector perspective_corners[4];
} EventImages;

typedef enum {
    EF_NONE = 0,
    EF_KARAOKE,
    EF_KARAOKE_KF,
    EF_KARAOKE_KO,
    EF_KARAOKE_REVEAL
} Effect;

typedef struct {
    int64_t start;
    int64_t end;
    Effect effect_type;
} KaraokeSegment;

typedef struct {
    int x0, x1;
} ASS_ChatClip;

typedef struct {
    bool enabled;
    ASS_StringView path;
    int32_t xoffset;
    int32_t yoffset;
} ImageFillLayer;

typedef enum {
    KARAOKE_OUTLINE_UNSET = 0,
    KARAOKE_OUTLINE_SOLID,
    KARAOKE_OUTLINE_VECTOR,
    KARAOKE_OUTLINE_GRADIENT,
} KaraokeOutlinePaintType;

/* Explicit waiting paint for the ordinary layer-1 outline.  Alpha continues
 * to come from the active outline state, just as \3c/\3vc/\3grd only replace
 * the active colour source. */
typedef struct {
    KaraokeOutlinePaintType type;
    uint32_t color;
    GradientValues vector;
    MangetsuGradientLayer gradient;
} KaraokeOutlinePaint;

/* Flat waiting colors share active layer alpha. No per-layer gradients. */
typedef struct {
    uint32_t set;
    uint32_t color[ASS_BORDER_LAYERS_MAX];
} KaraokeBorderColors;

static inline void copy_karaoke_border_colors(KaraokeBorderColors *dst,
                                              const KaraokeBorderColors *src)
{
    dst->set = src->set;
    if (src->set)
        memcpy(dst->color, src->color, sizeof(dst->color));
}

typedef struct {
    bool active;
    uint32_t color;
    double amount;
} FadeColorState;

#define ASS_CYCLE_COLORS_MAX 32
typedef struct cycle_palette {
    struct cycle_palette *next; // event-owned list for cleanup
    uint8_t count;
    uint32_t colors[];
} CyclePalette;

typedef struct {
    uint8_t mode;                // 1 = shaped cluster, 2 = output glyph
    uint32_t serial;             // new tags restart this layer's palette
    const CyclePalette *palette;
} CyclePaint;

typedef struct {
    bool explicit_layer;
    bool has_color;
    bool has_size;
    bool has_spacing;
    uint32_t color;
    double size;
    double spacing;              // zero means default: 2.5 * size
} PolkaPaint;

typedef struct {
    CyclePaint cycle_face[3];   // primary, secondary, ASS outline
    CyclePaint cycle_border[ASS_BORDER_LAYERS_MAX];
    PolkaPaint polka_face[3];
    PolkaPaint polka_border[ASS_BORDER_LAYERS_MAX];
    bool has_cycle;
    bool propagate_polka;
} TextPatternPaint;

typedef struct {
    ImageFillLayer layer[4];
} ImageFillState;

typedef struct {
    bool enabled;
    bool has_color;
    bool has_alpha;
    bool has_blur;
    bool has_be;
    double size_x;
    double size_y;
    double blur;
    int be;
    uint32_t color;
    GradientValues gradient;
} BorderLayerState;

typedef struct {
    double left, right, top, bottom;
} BoxPadding;

/* Event-box paint is shared by glyphs from the same override state. Keeping
 * these large stop tables out of GlyphInfo avoids ten more gradients per glyph. */
typedef struct bs4_paint {
    struct bs4_paint *next;
    BoxPadding padding;
    double radius, shadow_x, shadow_y;
    BorderLayerState borders[ASS_BORDER_LAYERS_MAX];
    MangetsuGradientLayer color[ASS_BORDER_LAYERS_MAX];
    MangetsuGradientLayer alpha[ASS_BORDER_LAYERS_MAX];
} BS4Paint;

typedef struct {
    uint32_t fill;             // chat \3c/\3a and \bubc/\buba
    uint32_t border;           // rounded bubble stroke color and alpha
    double border_size;        // script-space stroke thickness
} ChatBubbleStyle;

typedef struct {
    uint32_t text;             // explicit \msgtitlec or \2c (opaque RGB)
    uint32_t background;       // explicit \msgtitlegbc (opaque RGB)
    bool has_text;
    bool has_background;
} ChatTitleStyle;

typedef struct {
    bool enabled;
    uint32_t c[3];             // body, speaker name, text outline, including alpha
    ChatBubbleStyle bubble;
    double outline_size;
} ChatSideStyle;

typedef struct ass_tag_image_entry {
    char *key;
    ASS_TagImageFormat format;
    int width;
    int height;
    int stride;
    uint8_t *rgba;
    struct ass_tag_image_entry *next;
} ASS_TagImageEntry;

// describes a combined bitmap
typedef struct {
    FilterDesc filter;
    int chat_part;              // 0 = header/normal, positive = message index + 1
    int scroll_id;              // 0 = fixed; positive = context index + 1
    uint32_t c[4];              // colors (with fade applied)
    Effect effect_type;
    bool karaoke_reverse;
    bool furi_base_karaoke;
    bool furi_base_reverse;
    int furi_group;
    // subpixel distances from this combined run's karaoke origin
    int32_t furi_base_start;
    int32_t furi_base_end;

    // During composition: distance from the karaoke origin in subpixels.
    // Afterwards: X (horizontal) or Y (native vertical) frontier in pixels;
    // curved karaoke retains the local inline distance and uses karaoke_wipe.
    int32_t effect_timing;

    // karaoke origin: screen coordinate of leftmost post-transform control point x in subpixels
    int32_t leftmost_x;
    int32_t karaoke_origin_y;
    bool native_vertical;
    bool curved_karaoke;
    // Screen-space half-plane: primary paint where ax + by + c < 0.
    double karaoke_wipe[3];

    size_t bitmap_count, max_bitmap_count;
    BitmapRef *bitmaps;

    bool has_distortion;
    CompositeHashValue *temp_image;
    /* Stack-local decoration glyphs can own rnd* bitmaps. Keep a moved copy
     * here until composition has consumed those sources. */
    CompositeHashValue *owned_source_image;
    int x, y;
    Bitmap *bm, *bm_o, *bm_s;   // glyphs, layer-1 outline, shadow bitmaps
    Bitmap *bm_border[ASS_BORDER_LAYERS_MAX - 1];
    CompositeHashValue *image;
    const BorderDepthMap *active_border_depth; // borrowed while painting a ring
    GradientState gradient;
    MangetsuGradientState mangetsu_gradient;
    PositionedAlphaMask *positioned_alpha_mask;
    GradientRect border_paint_bounds[ASS_BORDER_LAYERS_MAX];
    TextPatternPaint pattern;
    ImageFillState image_fill;
    KaraokeOutlinePaint secondary_outline;
    KaraokeBorderColors secondary_border;
    BorderLayerState border_layers[ASS_BORDER_LAYERS_MAX];
    uint32_t base_c[4];
    int fade;
    FadeColorState fade_color;
    int line;
    uint8_t draw_sub_x;
    uint8_t draw_sub_y;
    bool from_drawing;
    bool modern_drawing;
    int8_t decoration_plane; // 0 legacy, -1 behind text, +1 in front
    uint8_t decoration_clip_count;
    double decoration_clip[2][3];
    Bitmap *knockout;
    ASS_Vector knockout_pos;
    ASS_Rect knockout_rect;
    bool box_surface; // BS3 background/box shadow, exempt except character paint
    ASS_BlendMode blend_mode;
} CombinedBitmapInfo;

typedef struct {
    ASS_DVector scale, offset;
} ASS_Transform;

typedef struct {
    bool enabled;
    double left, right, up, down;
    double period;
    uint32_t seed;
    bool has_seed;
    bool has_period;
} JitterState;

static inline JitterState ass_jitter_default_state(void)
{
    return (JitterState) {
        .enabled = false,
        .left = 0.0,
        .right = 0.0,
        .up = 0.0,
        .down = 0.0,
        .period = 1.0,
        .seed = 0,
        .has_seed = false,
        .has_period = false,
    };
}

// describes a glyph
// GlyphInfo and TextInfo are used for text centering and word-wrapping operations
enum {
    DEC_THICKNESS, DEC_OFFSET, DEC_LEFT, DEC_RIGHT, DEC_RADIUS,
    DEC_BORDER, DEC_SHADOW, DEC_BLUR, DEC_NUMBERS,
    DEC_COLOR = DEC_NUMBERS, DEC_ALPHA, DEC_BORDER_COLOR, DEC_BORDER_ALPHA,
};

typedef struct {
    double value, inherited;
} DecorationNumber;

typedef struct {
    unsigned fields;
    DecorationNumber numbers[DEC_NUMBERS];
    uint32_t colors[4];
    MangetsuGradientLayer gradient, alpha_transition;
    uint8_t layer;
    bool separate;
} DecorationSpec;

typedef struct decoration_snapshot {
    struct decoration_snapshot *next;
    DecorationSpec spec[2];
} DecorationSnapshot;

typedef struct glyph_info {
    const BS4Paint *box_paint;
    unsigned symbol;
    int chat_part;
    int scroll_id;
    bool skip;                  // skip glyph when layouting text
    bool is_trimmed_whitespace;
    bool has_jitter;
    ASS_Font *font;
    int face_index;
    int glyph_index;
    hb_script_t script;
    double font_size;
    ASS_StringView drawing_text;
    int drawing_scale;
    int drawing_pbo;
    unsigned drawing_group;
    OutlineHashValue *outline;
    ASS_Transform transform;
    ASS_Rect bbox;
    ASS_Rect fill_bbox;         // original fill bounds for layout/paint
    bool vertical_substitute;   // use CJK OpenType vertical substitutions
    ASS_Vector pos;
    ASS_Vector offset;
    char linebreak;             // the first (leading) glyph of some line ?
    bool starts_new_run;
    uint32_t c[4];              // colors
    ChatBubbleStyle chat_bubble;
    GradientState gradient;
    MangetsuGradientState mangetsu_gradient;
    PositionedAlphaMask *positioned_alpha_mask;
    TextPatternPaint pattern;
    KaraokeOutlinePaint secondary_outline;
    KaraokeBorderColors secondary_border;
    ImageFillState image_fill;
    ASS_BlendMode blend_mode;
    int line;
    ASS_Vector advance;         // 26.6
    ASS_Vector cluster_advance;
    int32_t vshift;             // 26.6 vertical shift from \fsvp
    Effect effect_type;
    bool karaoke_reverse;
    int32_t effect_timing;          // time duration of current karaoke word
    int32_t curved_effect_timing;   // shaped inline frontier, before path placement
    // after ass_process_karaoke_effects: distance in subpixels from the karaoke origin.
    // part of the glyph to the left of it is displayed in a different color.
    int32_t effect_skip_timing;     // delay after the end of last karaoke word
    bool reset_effect;
    int asc, desc;              // font max ascender and descender
    int be;                     // blur edges
    double blur_x;              // gaussian blur horizontal radius
    double blur_y;              // gaussian blur vertical radius
    double shadow_x;
    double shadow_y;
    double frx, fry, frz;       // rotation
    double frs;                 // baseline rotation
    double curved_angle;        // local curved-baseline rotation, degrees
    bool curved_karaoke;        // successful path placement of progressive karaoke
    bool native_vertical;       // Mangetsu owns this glyph's vertical placement
    int vertical_column;        // layout column, separate from ASS metric line
    int vertical_stop_group;    // nonzero: horizontally shaped unit in native vertical layout
    double z;                   // 3D translation along camera Z
    bool ortho;                 // orthographic projection toggle
    double fax, fay;            // text shearing
    double scale_x, scale_y;
    double soft_scale;          // exclude \fsc from fixed BS4 padding/widths
    // amount of scale_x,y change due to fix_glyph_scaling
    // scale_fix = before / after
    double scale_fix;
    int border_style;
    double border_x, border_y;
    double hspacing;
    int hspacing_scaled;        // 26.6
    bool distort_enabled;
    bool distort_extended;     // eight-slot form, including an explicit zero P0
    ASS_DistortParams distort;
    int distort_style_run_id;  // style boundary before line-break run splitting
    ASS_DRect distort_bbox;    // shared source domain, d6; valid after outline warp
    OutlineHashValue *distorted_outline;
    Bitmap distort_bitmap, distort_bitmap_o;
    Bitmap distort_bitmap_border[ASS_BORDER_LAYERS_MAX - 1];
    bool has_distort_bitmap;
    bool has_distort_outline;
    unsigned italic;
    unsigned bold;
    int flags;
    int decoration_flags;
    bool has_custom_decoration;
    const DecorationSnapshot *advanced_decoration;
    uint8_t advanced_decoration_flags, shared_decoration_paint;
    uint8_t decoration_extension;
    int32_t decoration_pad_left, decoration_pad_right[2];
    uint32_t decoration_c[4];
    int fade;
    FadeColorState fade_color;

    int shape_run_id;

    ASS_Vector shift;
    Bitmap *bm, *bm_o;
    Bitmap *bm_border[ASS_BORDER_LAYERS_MAX - 1];
    ASS_Vector pos_border[ASS_BORDER_LAYERS_MAX - 1];
    BorderLayerState border_layers[ASS_BORDER_LAYERS_MAX];
    JitterState jitter;
    double jitter_dx;
    double jitter_dy;
    int32_t rnd_x, rnd_y, rnd_z; // signed VSFilterMod path amplitudes (tag * 8)
    int32_t rnd_seed;           // explicit hexadecimal rnds, default zero
    bool has_rnd;
    bool is_furi;
    bool is_furi_base;
    int furi_group;
    int karaoke_segment;
    bool karaoke_rtl;
    bool furi_base_karaoke;
    bool furi_base_reverse;
    int32_t furi_base_start;
    int32_t furi_base_end;

    // next glyph in this cluster
    struct glyph_info *next;
} GlyphInfo;

/* Internal testable primitive: apply one path frame to the complete shaped
 * cluster rooted at root.  GlyphInfo::next members are never sampled or
 * advanced independently. */
bool ass_curved_text_transform_cluster(GlyphInfo *root,
                                       ASS_DVector point,
                                       ASS_DVector tangent);

/* Release renderer-owned dynamic resources embedded in a glyph. The shaper
 * uses this before freeing temporary chain nodes, and renderer teardown uses
 * it for the persistent root nodes. */
void ass_free_glyph_render_resources(GlyphInfo *info);

/* Apply a mask to a completed source-over stack without flattening its
 * surfaces. T is the unmasked transmittance of all surfaces above this one. */
static inline void ass_scale_masked_surface(uint8_t *pixel, int channels,
                                             unsigned opacity, unsigned t)
{
    if (opacity == 255)
        return;
    if (!opacity) {
        for (int c = 0; c < channels; c++)
            pixel[c] = 0;
        return;
    }
    unsigned num = opacity * t;
    unsigned den = 255u * 65535 - opacity * (65535 - t);
    for (int c = 0; c < channels; c++)
        pixel[c] = (pixel[c] * num + den / 2) / den;
}

typedef struct {
    int segment;
    double start;
    double end;
    bool rtl;
} FuriKaraokeRegion;

typedef enum {
    FURI_POSITION_COMPACT = 0, // X-aware interline clearance, base anchor
    FURI_POSITION_BLOCK = 1,   // legacy ruby-aware block positioning
    FURI_POSITION_STRICT = 2,  // complete interline bands, base anchor
} FuriPositionMode;

/* Typed, immutable effective defaults. Render contexts borrow either the
 * native constant or the active track's compiled style extension. */
typedef struct {
    bool enabled;
    double scale_x, scale_y, hspacing;
    int style;
    double margin_x, margin_y;
    bool margin_set, auto_placement, place_auto;
    FuriPositionMode change_pos;
} ASS_FuriganaStyle;

typedef enum {
    FURI_OFFSET_MARGIN,
    FURI_OFFSET_MANUAL,
    FURI_OFFSET_LEGACY,
} FuriOffsetMode;

enum {
    STYLE_LAYOUT_WRAP = 1 << 0,
    STYLE_LAYOUT_VERTICAL = 1 << 1,
    STYLE_LAYOUT_PROFILE = 1 << 2,
    STYLE_LAYOUT_DIRECTION = 1 << 3,
    STYLE_LAYOUT_SPACING = 1 << 4,
    STYLE_LAYOUT_COLUMNS = 1 << 5,
    STYLE_LAYOUT_LINE_ALIGNMENT = 1 << 6,
};

typedef struct {
    unsigned fields;
    int wrap, profile, direction, line_alignment;
    bool vertical;
    double spacing, columns;
} ASS_StyleLayout;

typedef struct {
    int base_start;
    int base_len;
    int base_group;
    /* One sidecar per annotation, sharing the same base range. A gyaku
     * sidecar uses the ordinary shaping/style/bitmap path, on the other side.
     * Only the owning sidecar maps internal reading karaoke onto the base. */
    bool owns_base;
    bool opposite_side;
    bool place_auto;
    FuriPositionMode change_pos; // vertical reservation; always accommodate X
    bool below;
    bool geometry_valid;
    ASS_DRect base_bounds;
    ASS_DRect annotation_bounds;
    double placement_gap;
    GlyphInfo *glyphs;
    FriBidiChar *event_text;
    int length;
    int max_glyphs;
    int style;
    int32_t base_width;
    double scale_x;
    double scale_y;
    double hspacing;
    double offset_x;
    double offset_y;
    double offset_scale_x, offset_scale_y;
    double auto_gap;
    bool auto_placement;
    FuriOffsetMode offset_mode;
    bool has_internal_karaoke;
    FuriKaraokeRegion *karaoke_regions;
    int n_karaoke_regions;
} FuriGroup;

typedef struct {
    double asc, desc;
    int offset, len;
    GlyphInfo *decoration_left, *decoration_right;
    int32_t decoration_min, decoration_max;
    ASS_Rect grad_char;
    ASS_Rect grad_outline;
    ASS_Rect grad_shadow;
    bool grad_char_valid;
    bool grad_outline_valid;
    bool grad_shadow_valid;
} LineInfo;

typedef struct {
    int row;
    int column;
    uint8_t group;
} ColumnGlyphInfo;

enum { MAX_COLUMN_GROUP = 10 };

enum {
    COLUMN_STYLE_FONT_NAME = 1u << 0,
    COLUMN_STYLE_FONT_SIZE = 1u << 1,
    COLUMN_STYLE_BOLD = 1u << 2,
    COLUMN_STYLE_ITALIC = 1u << 3,
    COLUMN_STYLE_UNDERLINE = 1u << 4,
    COLUMN_STYLE_STRIKEOUT = 1u << 5,
    COLUMN_STYLE_COLOR0 = 1u << 6,
    COLUMN_STYLE_COLOR1 = 1u << 7,
    COLUMN_STYLE_COLOR2 = 1u << 8,
    COLUMN_STYLE_COLOR3 = 1u << 9,
    COLUMN_STYLE_ALPHA0 = 1u << 10,
    COLUMN_STYLE_ALPHA1 = 1u << 11,
    COLUMN_STYLE_ALPHA2 = 1u << 12,
    COLUMN_STYLE_ALPHA3 = 1u << 13,
    COLUMN_STYLE_DECORATION_COLOR = 1u << 14,
    COLUMN_STYLE_DECORATION_ALPHA = 1u << 15,
    COLUMN_STYLE_BORDER_X = 1u << 16,
    COLUMN_STYLE_BORDER_Y = 1u << 17,
    COLUMN_STYLE_SHADOW_X = 1u << 18,
    COLUMN_STYLE_SHADOW_Y = 1u << 19,
    COLUMN_STYLE_BLUR = 1u << 20,
    COLUMN_STYLE_BE = 1u << 21,
    COLUMN_STYLE_ALIGN = 1u << 22,
    COLUMN_STYLE_ADVANCED_DECORATION = 1u << 23,
};

#define COLUMN_STYLE_COLOR_MASK(layer) (COLUMN_STYLE_COLOR0 << (layer))
#define COLUMN_STYLE_ALPHA_MASK(layer) (COLUMN_STYLE_ALPHA0 << (layer))
#define COLUMN_STYLE_ALL_COLORS \
    (COLUMN_STYLE_COLOR0 | COLUMN_STYLE_COLOR1 | \
     COLUMN_STYLE_COLOR2 | COLUMN_STYLE_COLOR3)
#define COLUMN_STYLE_ALL_ALPHAS \
    (COLUMN_STYLE_ALPHA0 | COLUMN_STYLE_ALPHA1 | \
     COLUMN_STYLE_ALPHA2 | COLUMN_STYLE_ALPHA3)
#define COLUMN_STYLE_ALL_FIELDS \
    (COLUMN_STYLE_FONT_NAME | COLUMN_STYLE_FONT_SIZE | \
     COLUMN_STYLE_BOLD | COLUMN_STYLE_ITALIC | \
     COLUMN_STYLE_UNDERLINE | COLUMN_STYLE_STRIKEOUT | \
     COLUMN_STYLE_ALL_COLORS | COLUMN_STYLE_ALL_ALPHAS | \
     COLUMN_STYLE_DECORATION_COLOR | COLUMN_STYLE_DECORATION_ALPHA | \
     COLUMN_STYLE_ADVANCED_DECORATION | \
     COLUMN_STYLE_BORDER_X | COLUMN_STYLE_BORDER_Y | \
     COLUMN_STYLE_SHADOW_X | COLUMN_STYLE_SHADOW_Y | \
     COLUMN_STYLE_BLUR | COLUMN_STYLE_BE)

typedef struct {
    unsigned mask;
    ASS_StringView family;
    unsigned bold;
    unsigned italic;
    double font_size;
    int flags;
    uint32_t c[4];
    GradientState gradient;
    MangetsuGradientState mangetsu_gradient;
    PositionedAlphaMask *positioned_alpha_mask;
    TextPatternPaint pattern;
    ImageFillState image_fill;
    ASS_BlendMode blend_mode;
    bool decoration_color_set;
    bool decoration_alpha_set;
    uint32_t decoration_color;
    uint32_t decoration_alpha;
    const DecorationSnapshot *advanced_decoration;
    double border_x;
    double border_y;
    BorderLayerState border_layers[ASS_BORDER_LAYERS_MAX];
    KaraokeBorderColors secondary_border;
    double shadow_x;
    double shadow_y;
    double blur_x;
    double blur_y;
    char be;
    double fshp;
    bool ortho;
    uint32_t secondary_outline_color;
} ColumnStyleState;

typedef struct {
    bool set;
    ColumnStyleState style;
} ColumnStyleDefault;

typedef struct {
    ColumnStyleDefault default_style;
    double width, spacing;
    int align;
} Column;

typedef struct {
    Column *columns;
    int capacity, rows, count;
} ColumnLayout;

typedef struct {
    double *widths;
    int capacity, count, events;
} ColumnGroupWidths;

typedef struct {
    GlyphInfo *glyphs;
    FriBidiChar *event_text;
    char *breaks;
    int length;
    LineInfo *lines;
    int n_lines;
    CombinedBitmapInfo *combined_bitmaps;
    unsigned n_bitmaps;
    double height;
    int border_top;
    int border_bottom;
    int border_x;
    int max_glyphs;
    int max_lines;
    unsigned max_bitmaps;
    FuriGroup *furi_groups;
    bool has_furi_displacement;
    int n_furi_groups;
    int max_furi_groups;
    ColumnGlyphInfo *column_glyphs;
    int max_column_glyphs;
    unsigned column_layout_mask;
    ColumnLayout column_layouts[MAX_COLUMN_GROUP];
    bool has_shared_column_bounds;
    double shared_column_left, shared_column_right;
    KaraokeSegment *karaoke_segments;
    int n_karaoke_segments;
    int max_karaoke_segments;
    bool native_vertical;
    ASS_DRect vertical_bbox;
} TextInfo;

typedef struct {
    bool active;
    bool animated;
    bool has_timing;
    double x1, y1, x2, y2;
    int32_t t1, t2;
} MoveVCState;

typedef enum {
    MOTION_NONE = 0,
    MOTION_POS,
    MOTION_MOVE,
    MOTION_MOVER,
    MOTION_MOVES3,
    MOTION_MOVES4,
} MotionType;

typedef struct {
    MotionType type;
    double x1, y1, x2, y2;
    double x3, y3, x4, y4;
    double angle1, angle2;
    double radius1, radius2;
    bool relative_x, relative_y; // MOTION_POS offsets from automatic placement
    bool has_timing;
    int32_t t1, t2;
} MotionState;

/*
 * Mangetsu animated \pos targets are kept separate from the legacy single
 * motion state.  They are evaluated together at active-set boundaries so
 * overlapping transforms compose as simultaneous motion intents.
 */
typedef struct {
    double x, y;              // absolute coordinates or converted screen-space deltas
    double accel;
    int32_t t1, t2;
    bool relative_x, relative_y;
    double target_x, target_y;  // resolved at the start boundary each evaluation
} PosTransformState;

#include "ass_shaper.h"

// Renderer state.
// Values like current font face, color, screen position, clipping and so on are stored here.
typedef struct {
    int start, end;             // logical glyph range, delimited only by \N
    int alignment;              // full ASS alignment for native columns too
} LineAlignment;

struct render_context {
    ASS_ExprBounds expression_bounds;
    bool expression_baseline;
    ASS_Renderer *renderer;
    TextInfo text_info;
    ASS_Shaper *shaper;
    ASS_Shaper *furi_shaper;
    RasterizerData rasterizer;

    ASS_Event *event;
    struct ass_override_text *override_buffers; // borrowed tag strings live through rendering
    ASS_Style *style;

    ASS_Font *font;
    double font_size;
    int parsed_tags;
    int flags;                  // decoration flags (underline/strike-through)
    uint8_t decoration_extension;
    bool has_decoration_extension;
    bool has_advanced_decoration;
    DecorationSpec advanced_decoration[2], default_decoration[2];
    DecorationSnapshot *decoration_snapshots;
    const DecorationSnapshot *decoration_snapshot;
    uint8_t default_decoration_extension;
    bool decoration_color_set;
    bool decoration_alpha_set;
    uint32_t decoration_color;
    uint32_t decoration_alpha;

    int alignment;              // object anchor; if zero, style value will be used
    int text_alignment;         // text horizontal alignment; vertical follows alignment
    LineAlignment *line_alignments; // sparse inherited \ta ranges
    int n_line_alignments, max_line_alignments;
    int logical_line_start;
    int inherited_line_alignment; // latest valid ta; event-local, zero until set
    bool logical_line_alignment_set; // first explicit choice on this line
    bool line_alignment_alloc_failed;
    int warp_text_alignment;    // explicit \wtan visual warped-block anchor; 0 = legacy
    int justify;                // justify instructions
    double frx, fry, frz;
    double frs;
    double fax, fay;            // text shearing
    double pos_x, pos_y;        // position
    double org_x, org_y;        // origin
    ASS_DVector pos_offset;     // ordinary relative \pos applied to the motion
    bool pos_override_x, pos_override_y; // mixed absolute axes in that operand
    double scale_x, scale_y;
    double object_scale;        // Mangetsu top-level local geometry scale
    double soft_scale;          // independent \fsc glyph multiplier; 1 = 100%
    double hspacing;            // distance between letters, in pixels
    double fsvp;                // per-glyph vertical shift, script pixels
    double fshp;                // extra vertical spacing between lines, script pixels
    bool furi_enabled;
    double furi_scale_x;
    double furi_scale_y;
    double furi_hspacing;
    int furi_style;
    double furi_offset_x;
    double furi_offset_y;
    double furi_margin_x, furi_margin_y;
    bool furi_margin_set;
    bool furi_auto_placement;
    FuriOffsetMode furi_offset_mode;
    bool furi_place_auto;
    FuriPositionMode furi_change_pos;
    const ASS_FuriganaStyle *furi_defaults;
    double border_x;            // outline width
    double border_y;
    BorderLayerState border_layers[ASS_BORDER_LAYERS_MAX];
    enum {
        EVENT_NORMAL = 0,       // "normal" top-, sub- or mid- title
        EVENT_POSITIONED = 1,   // happens after \pos or \move, margins are ignored
        EVENT_HSCROLL = 2,      // "Banner" transition effect, text_width is unlimited
        EVENT_VSCROLL = 4       // "Scroll up", "Scroll down" transition effects
    } evt_type;
    int border_style;
    bool line_border_style_set;
    int line_border_style;
    bool bs4_box_mode;
    BoxPadding box_padding;
    double box_corner_radius;
    BorderLayerState box_border_layers[ASS_BORDER_LAYERS_MAX];
    MangetsuGradientLayer box_border_color[ASS_BORDER_LAYERS_MAX];
    MangetsuGradientLayer box_border_alpha[ASS_BORDER_LAYERS_MAX];
    BS4Paint *box_paints, *current_box_paint;
    bool box_paint_dirty;
    uint32_t c[4];              // colors(Primary, Secondary, so on) in RGBA
    ChatBubbleStyle chat_bubble;
    ChatTitleStyle chat_title;
    ChatSideStyle chat_side[2];
    ASS_ChatReceipt chat_receipt;
    bool chat_side_only_parse; // collect leading presets before message overrides
    unsigned chat_reset_serial;
    GradientState gradient;
    MangetsuGradientState mangetsu_gradient;
    PositionedAlphaMask *positioned_alpha_mask;
    TextPatternPaint pattern;
    KaraokeOutlinePaint secondary_outline;
    KaraokeBorderColors secondary_border;
    PositionedAlphaMask *positioned_alpha_masks;
    int mangetsu_gradient_next_id;
    GradientSlideSettings gradient_slide;
    GradientSlideDirection default_slide_direction;
    MangetsuGradientSlide *gradient_slides;
    const struct ass_style_extension *extension_defaults;
    uint32_t pattern_cycle_serial;
    CyclePalette *cycle_palettes;
    bool event_has_cycle;
    ImageFillState image_fill;
    ASS_BlendMode blend_mode;
    bool needs_rgba;
    int clip_x0, clip_y0, clip_x1, clip_y1;
    ASS_DVector clip_pos;       // script-coordinate offset, applied after zoom
    double clip_scale;          // uniform percent of original clip geometry
    bool clip_rectangle_set;
    bool clip_transform_tags;   // opt in to replaceable active clip geometry
    char have_origin;           // origin is explicitly defined; if 0, get_base_point() is used
    char clip_mode;             // 1 = iclip
    bool chat_clip_active;       // internal viewport, composed after user clip
    bool scroll_clip_active;
    int scroll_clip_y0, scroll_clip_y1;
    int scroll_id, scroll_show_lines;
    int32_t scroll_duration;
    ASS_ScrollContext *scroll_contexts;
    int n_scroll_contexts, max_scroll_contexts;
    bool chat_enabled;
    int chat_clip_x0, chat_clip_x1;
    int chat_clip_y0, chat_clip_y1;
    int chat_visible;
    ASS_ChatClip *chat_clips;    // borrowed from the active chat render
    char detect_collisions;
    char be;                    // blur edges
    int fade;                   // alpha from \fad
    FadeColorState fade_color;  // RGB color pass from extended \fad
    double blur_x;              // gaussian blur horizontal radius
    double blur_y;              // gaussian blur vertical radius
    double shadow_x;
    double shadow_y;
    double pbo;                 // drawing baseline offset
    ASS_StringView clip_drawing_text;
    MoveVCState movevc;
    MotionState motion;
    PosTransformState *pos_transforms;
    int n_pos_transforms;
    int max_pos_transforms;
    bool pos_transform_context;
    int32_t pos_transform_t1;
    int32_t pos_transform_t2;
    double pos_transform_accel;
    JitterState jitter;
    double z;                   // 3D translation along camera Z
    bool ortho;                 // orthographic projection toggle
    int32_t rnd_x, rnd_y, rnd_z;
    int32_t rnd_seed;
    bool column_event;
    uint8_t column_group;
    unsigned column_mask;
    int column_row;
    int column_index;
    ColumnStyleState column_base_style;
    ColumnStyleState default_style;
    bool colorcode_parse;
    const struct ass_timed_colorcode *timed_colorcode;
    const ASS_ActorColorcode *global_colorcode;
    struct ass_style_extension_builder *style_extension_parse;

    // used to store RenderContext.style when doing selective style overrides
    ASS_Style override_style_temp_storage;

    int drawing_scale;          // currently reading: regular text if 0, drawing otherwise
    unsigned drawing_group;
    unsigned next_drawing_group;
    GlyphInfo *drawing_tail;
    int clip_drawing_scale;
    int clip_drawing_mode;      // 0 = regular clip, 1 = inverse clip

    Effect effect_type;
    int32_t effect_timing;
    int32_t effect_skip_timing;
    bool reset_effect;
    int karaoke_segment;
    int64_t karaoke_cursor;
    Effect karaoke_effect_type;
    bool karaoke_timeline_enabled;
    bool karaoke_only_parse;
    bool karaoke_alloc_failed;
    unsigned karaoke_tag_serial;
    bool karaoke_clip_enabled;
    int karaoke_clip_x0;
    int karaoke_clip_x1;
    bool native_vertical;
    int vertical_stop_group;    // active VTS group, zero for ordinary vertical flow
    int vertical_profile;       // 0 mixed automatic, 1 CJK, 2 optical, 3 Myanmar
    int vertical_direction;     // 0 automatic, 1 left, 2 right
    double vertical_spacing;
    double vertical_column_spacing;
    bool distort_enabled;
    bool distort_extended;
    ASS_DistortParams distort;
    ASS_DVector perspective_pins[4];
    double perspective_matrix[3][3];
    size_t perspective_pixels_left;
    bool perspective_set, perspective_active, perspective_failed;
    OutlineHashValue *curved_path_outline; // cached ASS drawing, borrowed
    int curved_text_align;                 // 0 = inherit \an, 1..9 = path anchor
    double curved_text_x;                  // along-path offset, script units
    double curved_text_y;                  // normal offset, script units

    enum {
        SCROLL_LR,              // left-to-right
        SCROLL_RL,
        SCROLL_TB,              // top-to-bottom
        SCROLL_BT
    } scroll_direction;         // for EVENT_HSCROLL, EVENT_VSCROLL
    double scroll_shift;
    int scroll_y0, scroll_y1;

    // face properties
    ASS_StringView family;
    unsigned bold;
    unsigned italic;
    int treat_family_as_pattern;
    int wrap_style;
    int initial_wrap_style; // effective initial style; survives appearance resets
    int font_encoding;

    // combination of ASS_OVERRIDE_BIT_* flags that apply right now
    unsigned overrides;
    // whether to apply font_scale
    int apply_font_scale;
    // whether this is assumed to be explicitly positioned
    int explicit;

    double screen_scale_x;
    double screen_scale_y;
    double border_scale_x;
    double border_scale_y;
    double blur_scale_x;
    double blur_scale_y;
};

typedef struct render_context RenderContext;

// Resolve one logical glyph range to its line/column override or global fallback.
int ass_line_alignment(const RenderContext *state, int glyph_index);
void ass_select_line_alignment(RenderContext *state, int alignment);

typedef struct {
    Cache *font_cache;
    Cache *outline_cache;
    Cache *bitmap_cache;
    Cache *composite_cache;
    BorderBoundaryCache boundaries;
    Cache *face_size_metrics_cache;
    Cache *metrics_cache;
    size_t glyph_max;
    size_t bitmap_max_size;
    size_t composite_max_size;
} CacheStore;

struct ass_renderer {
    ASS_Library *library;
    FT_Library ftlibrary;
    ASS_FontSelector *fontselect;
    size_t num_emfonts;
    ASS_Settings settings;
    int render_id;
    bool frame_needs_rgba;
    bool frame_has_gradient_slide;
    uint64_t positioned_alpha_fingerprint;
    bool rgba_output_limit_hit;
    size_t rgba_output_size;
    size_t rgba_output_max_size;

    ASS_Image *images_root;     // rendering result is stored here
    ASS_Image *prev_images_root;
    ASS_TagImageEntry *tag_images;
    /* Renderer-owned syntax cache; never shared across renderer threads. */
    struct {
        char *source;
        struct ass_chat_scene *scene;
    } chat_cache[8];
    unsigned chat_cache_next;
    ASS_ScrollDefinition *scroll_cache;
    ASS_ExprCacheEntry *expression_cache; // fixed-size, allocated on first use
    struct ass_expr_layout_cache *expression_layout_cache;

    EventImages *eimg;          // temporary buffer for sorting rendered events
    int eimg_size;              // allocated buffer size
    int n_rendered_events;
    unsigned shared_column_mask;
    bool measuring_column_groups;
    ColumnGroupWidths column_groups[MAX_COLUMN_GROUP];

    // frame-global data
    int width, height;          // screen dimensions (the whole frame from ass_set_frame_size)
    int frame_content_height;   // content frame height ( = screen height - API margins )
    int frame_content_width;    // content frame width ( = screen width - API margins )
    double fit_height;          // content frame height without zoom & pan (fit to screen & letterboxed)
    double fit_width;           // content frame width without zoom & pan (fit to screen & letterboxed)
    ASS_Track *track;
    long long time;             // frame's timestamp, ms
    double par_scale_x;        // x scale applied to all glyphs to preserve text aspect ratio
    MangetsuGradientDebugState mangetsu_gradient_debug;

    RenderContext state;
    CacheStore cache;

    BitmapEngine engine;

    ASS_Style user_override_style;
    bool debug_fail_next_owned_image_allocation;
    /* Private, frame-local diagnostics and reference-path controls. */
    struct repeated_event_geometry *repeated_geometry;
    bool debug_disable_event_reuse;
    bool debug_keep_transparent_images;
    struct {
        uint64_t shapes, geometry, glyph_bitmap_requests, composite_lookups;
        uint64_t bitmap_constructions, composite_constructions;
        uint64_t reuse_hits, images, transparent_skips;
        size_t memo_bytes;
    } repeated_event_stats;
};

typedef struct render_priv {
    int top, height, left, width;
    int render_id;
    unsigned timed_colorcode_revision;
    long long timed_colorcode_from, timed_colorcode_until;
    const char *timed_colorcode_actor;
    const struct ass_timed_colorcode *timed_colorcode;
} RenderPriv;

typedef struct {
    int x0;
    int y0;
    int x1;
    int y1;
} Rect;

void ass_reset_render_context(RenderContext *state, ASS_Style *style);
bool ass_scroll_start(RenderContext *state, const char *start, const char *end);
void ass_reset_render_context_explicit(RenderContext *state, ASS_Style *style,
                                       bool explicit_style_reset);
void ass_column_set_group(RenderContext *state, int group);
void ass_column_set_align(RenderContext *state, int align);
double ass_column_spacing(const RenderContext *state);
void ass_column_set_spacing(RenderContext *state, double spacing);
void ass_column_update_default(RenderContext *state, unsigned fields);
void ass_frame_ref(ASS_Image *img);
void ass_frame_unref(ASS_Image *img);
ASS_ImageRGBA *ass_rgba_image_alloc(ASS_Renderer *priv, int w, int h,
                                    int dst_x, int dst_y, int type,
                                    ASS_RGBAOwner owner,
                                    const char *allocation_site);
/* The returned pointer is an owned aligned-allocation base. On failure NULL is
 * returned and no caller-owned allocation is consumed. */
uint8_t *ass_rgba_alloc_buffer(ASS_Renderer *priv, int w, int h,
                               size_t replace_size, int *stride,
                               size_t *alloc_size,
                               const char *allocation_site);
uint8_t *ass_rgba_alloc_buffer_stride(ASS_Renderer *priv, int stride, int h,
                                      size_t replace_size,
                                      size_t *alloc_size,
                                      const char *allocation_site);
/* buffer must be an exact base returned by one of the allocation helpers.
 * On success its ownership transfers to img; callers must not free it. */
void ass_rgba_image_replace_buffer(ASS_ImageRGBA *img, uint8_t *buffer,
                                   size_t alloc_size, int w, int h,
                                   int stride);
void ass_rgba_image_free(ASS_Renderer *priv, ASS_ImageRGBA *img);
void ass_positioned_alpha_mask_set(RenderContext *state,
                                    const MangetsuGradientLayer *gradient);
void ass_positioned_alpha_masks_clear(RenderContext *state);
void ass_rgba_image_set_positioned_alpha(ASS_ImageRGBA *image,
                                         PositionedAlphaMask *mask);
uint64_t ass_rgba_apply_positioned_alpha(ASS_Renderer *renderer, ASS_ImageRGBA *images);

ASS_ImageRGBAPriv *ass_rgba_image_private(ASS_ImageRGBA *img,
                                           const char *operation);
bool ass_rgba_image_view_valid(ASS_ImageRGBA *img, const char *operation);
bool ass_rgba_image_alloc_blend_rgb(ASS_ImageRGBA *img,
                                    ASS_BlendMode blend_mode);
bool ass_rgba_image_crop_blend_rgb(ASS_ImageRGBA *img, int x, int y,
                                   int w, int h, int stride);
void ass_rgba_images_set_owner(ASS_ImageRGBA *img, ASS_RGBAOwner owner,
                               const char *operation);
bool ass_rgba_image_clip_to_frame(ASS_Renderer *priv, ASS_ImageRGBA *img);
size_t ass_rgba_debug_live_allocation_count(void);
void ass_rgba_debug_allocation_stats(size_t *live_allocations,
                                     uint64_t *registry_scans,
                                     uint64_t *registry_scan_steps);
ASS_Vector ass_layout_res(ASS_Renderer *render_priv);
int ass_render_frame_events(ASS_Renderer *renderer, bool rgba);
bool ass_start_frame(ASS_Renderer *render_priv, ASS_Track *track, long long now);
int ass_cmp_event_layer(const void *p1, const void *p2);
void ass_fix_collisions(ASS_Renderer *render_priv, EventImages *imgs, int cnt);
int ass_detect_change(ASS_Renderer *priv);
const ASS_TagImageEntry *ass_lookup_tag_image(ASS_Renderer *priv,
                                              ASS_Track *track,
                                              ASS_StringView path);
void ass_clear_tag_images_internal(ASS_Renderer *priv);
void ass_debug_fail_next_owned_image_allocation(ASS_Renderer *priv);
void ass_clear_repeated_geometry(ASS_Renderer *priv);

// XXX: this is actually in ass.c, includes should be fixed later on
void ass_lazy_track_init(ASS_Library *lib, ASS_Track *track);

#endif /* LIBASS_RENDER_H */
