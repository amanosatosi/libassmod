#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ass_vertical.h"

typedef struct {
    RenderContext state;
    GlyphInfo glyphs[32];
    FriBidiChar text[32];
    LineInfo lines[2];
    OutlineHashValue outline;
} Fixture;

static void init(Fixture *f, const uint32_t *symbols, int length,
                 int profile, int direction)
{
    memset(f, 0, sizeof(*f));
    f->outline.outline[0].n_points = 1;
    f->state.native_vertical = true;
    f->state.vertical_profile = profile;
    f->state.vertical_direction = direction;
    f->state.alignment = VALIGN_CENTER | HALIGN_CENTER;
    f->state.text_alignment = f->state.alignment;
    f->state.object_scale = 1;
    f->state.screen_scale_x = 1;
    f->state.screen_scale_y = 1;
    f->state.text_info.glyphs = f->glyphs;
    f->state.text_info.event_text = f->text;
    f->state.text_info.lines = f->lines;
    f->state.text_info.length = length;
    for (int i = 0; i < length; i++) {
        GlyphInfo *g = &f->glyphs[i];
        g->symbol = symbols[i];
        g->outline = &f->outline;
        g->font_size = 40;
        g->scale_x = g->scale_y = 1;
        g->advance.x = g->cluster_advance.x = 24 * 64;
        g->fill_bbox = (ASS_Rect) {0, -30 * 64, 24 * 64, 0};
    }
    ass_vertical_prepare(&f->state);
}

static bool expect(bool ok, const char *message)
{
    if (!ok)
        fprintf(stderr, "%s\n", message);
    return ok;
}

static double center_y(const GlyphInfo *g)
{
    return d6_to_double(g->pos.y) +
        d6_to_double(g->fill_bbox.y_min + g->fill_bbox.y_max) * 0.5;
}

static double ink_left(const GlyphInfo *g)
{
    return d6_to_double(g->pos.x + g->fill_bbox.x_min);
}

static double ink_right(const GlyphInfo *g)
{
    return d6_to_double(g->pos.x + g->fill_bbox.x_max);
}

static double ink_top(const GlyphInfo *g)
{
    return d6_to_double(g->pos.y + g->fill_bbox.y_min);
}

static double ink_bottom(const GlyphInfo *g)
{
    return d6_to_double(g->pos.y + g->fill_bbox.y_max);
}

int main(void)
{
    bool ok = true;
    Fixture *f = calloc(1, sizeof(*f));
    if (!f)
        return 1;
    static const uint32_t cjk[] = {0x4e00, 0x3002, 0x53e3};
    init(f, cjk, 3, 0, 0);
    f->glyphs[1].fill_bbox = (ASS_Rect) {0, -8 * 64, 8 * 64, 0};
    ok &= expect(f->state.vertical_profile == 0 &&
                 f->state.vertical_direction == 1, "CJK auto profile/direction");
    ok &= expect(ass_vertical_layout(&f->state, 300), "CJK layout allocation");
    ok &= expect(fabs(center_y(&f->glyphs[1]) - center_y(&f->glyphs[0]) - 40) < 1 &&
                 fabs(center_y(&f->glyphs[2]) - center_y(&f->glyphs[1]) - 40) < 1,
                 "small CJK punctuation changed full-em rhythm");
    init(f, cjk, 3, 1, 0);
    f->state.vertical_spacing = 5;
    ok &= expect(ass_vertical_layout(&f->state, 300) &&
                 fabs(center_y(&f->glyphs[1]) - center_y(&f->glyphs[0]) - 45) < 1,
                 "vsp did not add spacing between units");

    static const uint32_t latin[] = {'i', 'l', 'm', 'g'};
    init(f, latin, 4, 0, 0);
    f->glyphs[0].fill_bbox = (ASS_Rect) {0, -18 * 64, 5 * 64, 0};
    f->glyphs[1].fill_bbox = (ASS_Rect) {0, -28 * 64, 5 * 64, 0};
    f->glyphs[3].fill_bbox = (ASS_Rect) {0, -18 * 64, 22 * 64, 8 * 64};
    ok &= expect(f->state.vertical_profile == 0 &&
                 f->state.vertical_direction == 2, "Latin auto profile/direction");
    ok &= expect(ass_vertical_layout(&f->state, 300), "Latin layout allocation");
    ok &= expect(d6_to_double(f->glyphs[0].cluster_advance.y) > 14 &&
                 d6_to_double(f->glyphs[0].cluster_advance.y) < 40 &&
                 d6_to_double(f->glyphs[3].cluster_advance.y) >
                 d6_to_double(f->glyphs[0].cluster_advance.y),
                 "Latin optical advance did not follow fill height");

    static const uint32_t myanmar[] =
        {0x1019, 0x103c, 0x1014, 0x103a, 0x1019, 0x102c};
    init(f, myanmar, 6, 0, 0);
    ok &= expect(f->state.vertical_profile == 0 &&
                 f->state.vertical_direction == 2, "Myanmar auto profile/direction");
    ok &= expect(ass_vertical_layout(&f->state, 300), "Myanmar layout allocation");
    ok &= expect(f->glyphs[0].pos.y == f->glyphs[1].pos.y &&
                 f->glyphs[1].pos.y == f->glyphs[3].pos.y &&
                 f->glyphs[4].pos.y > f->glyphs[3].pos.y &&
                 f->glyphs[4].pos.y == f->glyphs[5].pos.y,
                 "Myanmar codepoints were split inside layout syllables");

    static const uint32_t columns[] = {0x65e5, '\n', 0x672c};
    init(f, columns, 3, 1, 0);
    ok &= expect(ass_vertical_layout(&f->state, 300), "left column layout");
    ok &= expect(f->glyphs[0].pos.x > f->glyphs[2].pos.x,
                 "CJK default column did not progress left");
    init(f, columns, 3, 1, 2);
    ok &= expect(ass_vertical_layout(&f->state, 300), "right column layout");
    ok &= expect(f->glyphs[0].pos.x < f->glyphs[2].pos.x,
                 "vdir2 did not progress right");
    double base_column_gap = d6_to_double(f->glyphs[2].pos.x - f->glyphs[0].pos.x);
    init(f, columns, 3, 1, 2);
    f->state.vertical_column_spacing = 9;
    ok &= expect(ass_vertical_layout(&f->state, 300) &&
                 d6_to_double(f->glyphs[2].pos.x - f->glyphs[0].pos.x) >
                     base_column_gap + 8,
                 "vcolsp did not add column spacing");
    static const uint32_t latin_columns[] = {'A', '\n', 'B'};
    init(f, latin_columns, 3, 2, 0);
    ok &= expect(ass_vertical_layout(&f->state, 300) &&
                 f->glyphs[2].pos.x > f->glyphs[0].pos.x,
                 "Latin N did not progress right");
    static const uint32_t myanmar_columns[] = {0x1019, '\n', 0x1014};
    init(f, myanmar_columns, 3, 3, 0);
    ok &= expect(ass_vertical_layout(&f->state, 300) &&
                 f->glyphs[2].pos.x > f->glyphs[0].pos.x,
                 "Myanmar N did not progress right");

    static const uint32_t wrapped[] = {0x65e5, 0x672c, 0x8a9e, 0x6b21};
    init(f, wrapped, 4, 1, 0);
    ok &= expect(ass_vertical_layout(&f->state, 85), "automatic wrapping layout");
    ok &= expect(f->glyphs[0].pos.x == f->glyphs[1].pos.x &&
                 f->glyphs[2].pos.x < f->glyphs[1].pos.x &&
                 f->glyphs[2].pos.y == f->glyphs[0].pos.y,
                 "height overflow did not create a new CJK column");

    static const uint32_t mixed[] = {0x65e5, 'T', 'V', 0x30a2, 0x30cb, 0x30e1};
    init(f, mixed, 6, 0, 0);
    ok &= expect(f->state.vertical_profile == 0 &&
                 f->state.vertical_direction == 1,
                 "mixed text reversed CJK-dominant column direction");
    ok &= expect(ass_vertical_layout(&f->state, 300) &&
                 f->glyphs[0].curved_angle == 0 &&
                 f->glyphs[1].curved_angle == 0 &&
                 f->glyphs[3].curved_angle == 0 &&
                 f->glyphs[0].cluster_advance.y >
                     f->glyphs[1].cluster_advance.y,
                 "mixed CJK/Latin unit policy is wrong");
    init(f, mixed, 6, 2, 0);
    ok &= expect(f->state.vertical_profile == 2 &&
                 f->state.vertical_direction == 1,
                 "explicit vtype did not override strong CJK text");

    static const uint32_t jamo[] = {0x1100, 0x1161, 0x11ab, 0x4e00};
    init(f, jamo, 4, 1, 0);
    GlyphInfo extra = f->glyphs[0];
    extra.next = NULL;
    extra.offset.x = 4 * 64;
    f->glyphs[0].next = &extra;
    f->glyphs[1].skip = f->glyphs[2].skip = true;
    ok &= expect(ass_vertical_layout(&f->state, 300), "Jamo cluster layout");
    ok &= expect(extra.pos.y == f->glyphs[0].pos.y &&
                 f->glyphs[3].pos.y > f->glyphs[0].pos.y,
                 "shaped cluster chain was split");

    static const uint32_t empty_ink[] = {'A', ' ', 0x200b, 'B'};
    init(f, empty_ink, 4, 2, 0);
    f->glyphs[1].outline = NULL;
    f->glyphs[2].outline = NULL;
    ok &= expect(ass_vertical_layout(&f->state, 300), "zero-ink layout");
    ok &= expect(f->glyphs[1].cluster_advance.y > 0 &&
                 f->glyphs[2].cluster_advance.y > 0 &&
                 f->glyphs[3].pos.y > f->glyphs[0].pos.y,
                 "space or zero-width unit collapsed the cursor");

    init(f, latin, 4, 2, 0);
    ok &= expect(ass_vertical_layout(&f->state, 300), "base effect fixture");
    int32_t base_y = f->glyphs[2].pos.y;
    init(f, latin, 4, 2, 0);
    for (int i = 0; i < 4; i++) {
        f->glyphs[i].border_x = f->glyphs[i].border_y = 20;
        f->glyphs[i].shadow_x = f->glyphs[i].shadow_y = 20;
        f->glyphs[i].blur_x = f->glyphs[i].blur_y = 10;
    }
    ok &= expect(ass_vertical_layout(&f->state, 300) &&
                 f->glyphs[2].pos.y == base_y,
                 "paint effects changed base vertical positions");

    static const uint32_t mixed_scripts[] = {
        0x1019, 0x103c, 0x1014, 0x103a, 0x1019, 0x102c,
        0x65e5, 0x672c, 'n', 'g', 'a', 'r', ' ', 'h', 'a', 'r',
        0x1014, 0x102d, 0x102f, 0x1004, 0x103a, 0x1004, 0x1036,
    };
    init(f, mixed_scripts, 23, 0, 0);
    ok &= expect(ass_vertical_layout(&f->state, 900) &&
                 f->state.vertical_profile == 0 &&
                 f->state.vertical_direction == 2 &&
                 f->glyphs[0].pos.y == f->glyphs[3].pos.y &&
                 f->glyphs[4].pos.y > f->glyphs[3].pos.y &&
                 f->glyphs[6].cluster_advance.y == 40 * 64 &&
                 f->glyphs[8].cluster_advance.y < 40 * 64 &&
                 f->glyphs[16].pos.y == f->glyphs[19].pos.y &&
                 f->glyphs[21].pos.y > f->glyphs[19].pos.y,
                 "mixed scripts lost Myanmar groups or CJK/Latin policies");

    static const uint32_t optical[] = {'i', 'g', 'I'};
    init(f, optical, 3, 0, 0);
    f->glyphs[0].fill_bbox = (ASS_Rect) {0, -6 * 64, 8 * 64, 20 * 64};
    f->glyphs[1].fill_bbox = (ASS_Rect) {0, -35 * 64, 20 * 64, -25 * 64};
    f->glyphs[2].fill_bbox = (ASS_Rect) {0, 10 * 64, 8 * 64, 30 * 64};
    ok &= expect(ass_vertical_layout(&f->state, 300) &&
                 ink_top(&f->glyphs[1]) - ink_bottom(&f->glyphs[0]) > 5.5 &&
                 ink_top(&f->glyphs[2]) - ink_bottom(&f->glyphs[1]) > 5.5,
                 "Latin units with different bearings overlapped");
    static const uint32_t myanmar_optical[] = {0x1000, 0x1001};
    init(f, myanmar_optical, 2, 0, 0);
    f->glyphs[0].fill_bbox = (ASS_Rect) {0, -4 * 64, 25 * 64, 22 * 64};
    f->glyphs[1].fill_bbox = (ASS_Rect) {0, -33 * 64, 45 * 64, -23 * 64};
    ok &= expect(ass_vertical_layout(&f->state, 300) &&
                 ink_top(&f->glyphs[1]) - ink_bottom(&f->glyphs[0]) > 7.1,
                 "Myanmar units with different bearings overlapped");

    static const uint32_t wide_columns[] = {0x1000, '\n', 0x1001};
    init(f, wide_columns, 3, 0, 0);
    f->glyphs[0].fill_bbox.x_max = 90 * 64;
    f->glyphs[2].fill_bbox.x_max = 70 * 64;
    f->state.vertical_column_spacing = 7;
    ok &= expect(ass_vertical_layout(&f->state, 300) &&
                 ink_left(&f->glyphs[2]) - ink_right(&f->glyphs[0]) > 6.9,
                 "wide Myanmar units overlapped adjacent columns");

    static const uint32_t uneven_columns[] =
        {0x65e5, 0x672c, 0x8a9e, '\n', 0x6b21};
    const int vertical_alignments[] = {
        VALIGN_TOP | HALIGN_CENTER,
        VALIGN_CENTER | HALIGN_CENTER,
        VALIGN_SUB | HALIGN_CENTER,
    };
    for (int mode = 0; mode < 3; mode++) {
        init(f, uneven_columns, 5, 0, 0);
        LineAlignment selected[] = {
            {0, 4, vertical_alignments[mode]}, {4, 5, vertical_alignments[mode]},
        };
        f->state.line_alignments = selected;
        f->state.n_line_alignments = 2;
        ok &= expect(ass_vertical_layout(&f->state, 300) &&
                     fabs(d6_to_double(f->glyphs[4].pos.y -
                                      f->glyphs[0].pos.y) - 40 * mode) < 0.1,
                     "ta vertical alignment of short column is wrong");
    }

    const int horizontal_alignments[] = {
        VALIGN_CENTER | HALIGN_LEFT,
        VALIGN_CENTER | HALIGN_CENTER,
        VALIGN_CENTER | HALIGN_RIGHT,
    };
    // Independent explicit columns share one unchanged block bbox. The short
    // first column uses top alignment, the second center, and the long last
    // column bottom. No individual unit may choose a different alignment.
    static const uint32_t three_columns[] = {
        0x65e5, '\n', 0x65e5, '\n', 0x65e5, 0x672c, 0x8a9e, 0x65e5,
    };
    init(f, three_columns, 8, 1, 2);
    LineAlignment independent[] = {
        {0, 2, VALIGN_TOP | HALIGN_LEFT},
        {2, 4, VALIGN_CENTER | HALIGN_CENTER},
        {4, 8, VALIGN_SUB | HALIGN_RIGHT},
    };
    f->state.line_alignments = independent;
    f->state.n_line_alignments = 3;
    ok &= expect(ass_vertical_layout(&f->state, 300) &&
                 fabs(center_y(&f->glyphs[2]) - center_y(&f->glyphs[0]) - 60) < 0.1 &&
                 fabs(center_y(&f->glyphs[4]) - center_y(&f->glyphs[0])) < 0.1 &&
                 fabs(f->state.text_info.vertical_bbox.y_min) < 0.1 &&
                 fabs(f->state.text_info.vertical_bbox.y_max - 160) < 0.1,
                 "per-column ta changed the block anchor or leaked across columns");
    static const uint32_t wrapping_column[] = {0x65e5, 0x672c, 0x8a9e, 0x65e5};
    init(f, wrapping_column, 4, 1, 2);
    LineAlignment wrapped_alignment = {0, 4, VALIGN_SUB | HALIGN_CENTER};
    f->state.line_alignments = &wrapped_alignment;
    f->state.n_line_alignments = 1;
    ok &= expect(ass_vertical_layout(&f->state, 120) &&
                 fabs(center_y(&f->glyphs[3]) - center_y(&f->glyphs[0]) - 80) < 0.1,
                 "automatic native column wrap lost its logical-line ta");
    ASS_DRect reference_bbox = {0};
    for (int mode = 0; mode < 3; mode++) {
        init(f, myanmar_optical, 2, 0, 0);
        f->glyphs[0].fill_bbox.x_max = 35 * 64;
        f->glyphs[1].fill_bbox.x_max = 70 * 64;
        LineAlignment selected = {0, 2, horizontal_alignments[mode]};
        f->state.line_alignments = &selected;
        f->state.n_line_alignments = 1;
        ok &= expect(ass_vertical_layout(&f->state, 300),
                     "ta horizontal unit alignment layout");
        double first = mode == 0 ? ink_left(&f->glyphs[0]) :
            mode == 1 ? (ink_left(&f->glyphs[0]) + ink_right(&f->glyphs[0])) * 0.5 :
                        ink_right(&f->glyphs[0]);
        double second = mode == 0 ? ink_left(&f->glyphs[1]) :
            mode == 1 ? (ink_left(&f->glyphs[1]) + ink_right(&f->glyphs[1])) * 0.5 :
                        ink_right(&f->glyphs[1]);
        ok &= expect(fabs(first - second) < 0.1,
                     "ta horizontal alignment of unequal Myanmar units is wrong");
        if (!mode)
            reference_bbox = f->state.text_info.vertical_bbox;
        else
            ok &= expect(fabs(reference_bbox.x_min -
                              f->state.text_info.vertical_bbox.x_min) < 0.1 &&
                         fabs(reference_bbox.x_max -
                              f->state.text_info.vertical_bbox.x_max) < 0.1,
                         "ta changed completed block bounds");
    }

    /* Reading sidecars use the exact native cluster geometry without
     * applying event wrapping, vsp, ta or column progression to the reading. */
    static const uint32_t ruby[] = {0x304b, 0x3093, 0x3058};
    init(f, ruby, 3, 0, 1);
    f->glyphs[0].font_size = 20;
    f->glyphs[1].font_size = 30;
    f->glyphs[2].font_size = 15;
    f->glyphs[0].fill_bbox.y_min = -12 * 64;
    f->glyphs[1].fill_bbox.y_min = -24 * 64;
    f->glyphs[2].fill_bbox.y_min = -12 * 64;
    f->state.vertical_spacing = 100;
    FuriGroup reading = {.glyphs = f->glyphs, .event_text = f->text, .length = 3};
    ok &= expect(ass_vertical_layout_reading(&f->state, &reading),
                 "native reading layout allocation");
    ok &= expect(center_y(&f->glyphs[0]) < center_y(&f->glyphs[1]) &&
                 center_y(&f->glyphs[1]) < center_y(&f->glyphs[2]),
                 "native reading did not preserve top-to-bottom source order");
    ok &= expect(f->glyphs[0].cluster_advance.y != f->glyphs[1].cluster_advance.y &&
                 f->glyphs[0].cluster_advance.x == 0 &&
                 f->glyphs[2].vertical_column == 0,
                 "native reading assumed equal advances or inherited wrapping");
    ok &= expect(ink_top(&f->glyphs[1]) - ink_bottom(&f->glyphs[0]) < 10,
                 "native reading inherited event vsp");
    /* Two horizontal groups and an ordinary vertical glyph. */
    static const uint32_t stopped[] = {'A', 'B', 'C', 'D', 0x65e5};
    init(f, stopped, 5, 1, 1);
    f->glyphs[0].vertical_stop_group = f->glyphs[1].vertical_stop_group = 1;
    f->glyphs[2].vertical_stop_group = f->glyphs[3].vertical_stop_group = 3;
    ass_vertical_prepare(&f->state);
    ok &= expect(ass_vertical_layout(&f->state, 300) &&
                 f->glyphs[0].pos.y == f->glyphs[1].pos.y &&
                 f->glyphs[0].pos.x < f->glyphs[1].pos.x &&
                 f->glyphs[2].pos.y == f->glyphs[3].pos.y &&
                 f->glyphs[2].pos.y > f->glyphs[0].pos.y &&
                 f->glyphs[4].pos.y > f->glyphs[2].pos.y &&
                 f->glyphs[0].curved_angle == 0 &&
                 f->state.text_info.vertical_bbox.x_max -
                     f->state.text_info.vertical_bbox.x_min >= 48,
                 "VTS did not place horizontal groups as measured vertical units");
    init(f, stopped, 5, 1, 1);
    f->glyphs[0].vertical_stop_group = f->glyphs[1].vertical_stop_group = 1;
    f->glyphs[2].vertical_stop_group = f->glyphs[3].vertical_stop_group = 3;
    ok &= expect(ass_vertical_layout(&f->state, 45) &&
                 f->glyphs[0].vertical_column == f->glyphs[1].vertical_column &&
                 f->glyphs[2].vertical_column == f->glyphs[3].vertical_column &&
                 f->glyphs[0].vertical_column != f->glyphs[2].vertical_column,
                 "VTS group split across wrapped columns");
    init(f, cjk, 3, 1, 1);
    f->glyphs[0].vertical_stop_group = f->glyphs[1].vertical_stop_group = 1;
    ass_vertical_prepare(&f->state);
    ok &= expect(!f->glyphs[0].vertical_substitute &&
                 !f->glyphs[1].vertical_substitute &&
                 f->glyphs[2].vertical_substitute,
                 "VTS did not suppress vertical font substitutions locally");
    free(f);
    return ok ? 0 : 1;
}
