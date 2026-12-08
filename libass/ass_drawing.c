/*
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

#include "config.h"
#include "ass_compat.h"

#include <math.h>
#include <stdbool.h>
#include <limits.h>
#include <setjmp.h>

#include "ass_utils.h"
#include "ass_drawing.h"
#include "ass_font.h"
#include "tess/Include/tesselator.h"
#include "tess/Source/tess_alignment.h"

#define DRAWING_INITIAL_POINTS 100
#define DRAWING_INITIAL_SEGMENTS 100

/*
 * \brief Free a list of tokens
 */
static void drawing_free_tokens(ASS_DrawingToken *token)
{
    while (token) {
        ASS_DrawingToken *at = token;
        token = token->next;
        free(at);
    }
}

static inline bool add_node(ASS_DrawingToken **tail, ASS_TokenType type, ASS_Vector point)
{
    assert(tail && *tail);

    ASS_DrawingToken *new_tail = malloc(sizeof(**tail));
    if (!new_tail)
        return false;
    (*tail)->next = new_tail;
    new_tail->prev = *tail;
    new_tail->next = NULL;
    new_tail->type = type;
    new_tail->point = point;
    *tail = new_tail;
    return true;
}

static inline bool get_point(const char **str, ASS_Vector *point)
{
    double x, y;
    if (!mystrtod((char **) str, &x) || !mystrtod((char **) str, &y))
        return false;
    if (ass_isnan(x) || ass_isnan(y))
        return false;

    const double min_d6 = (double) INT32_MIN / 64.0;
    const double max_d6 = (double) INT32_MAX / 64.0;
    if (x < min_d6 || x > max_d6 || y < min_d6 || y > max_d6)
        return false;

    *point = (ASS_Vector) {double_to_d6(x), double_to_d6(y)};
    return true;
}


/**
 * Parses and advances the string for exactly 3 points.
 * If the string contains fewer than 3 points,
 * any initial matching coordinates are still consumed.
 * If an allocation fails, error will be set to true.
 * \return whether three valid points were added
 */
static bool add_3_points(const char **str, ASS_DrawingToken **tail, ASS_TokenType type, bool *error)
{
    ASS_Vector buf[3];

    if (!*str)
        return false;

    bool valid = get_point(str, buf + 0);
    valid = valid && get_point(str, buf + 1);
    valid = valid && get_point(str, buf + 2);

    if (!valid)
        return false;

    valid = add_node(tail, type, buf[0]);
    valid = valid && add_node(tail, type, buf[1]);
    valid = valid && add_node(tail, type, buf[2]);
    if (!valid) {
        *error = true;
        return false;
    }

    return true;
}

/*
 * Parses and advances the string while it matches points.
 * Each set of batch_size points will be turned into tokens and appended to tail.
 * Partial matches (i.e. an insufficient amount of coordinates) are still consumed.
 * If an allocation fails, error will be set to true.
 * \return count of added points
 */
static size_t add_many_points(const char **str, ASS_DrawingToken **tail,
                              ASS_TokenType type, size_t batch_size, bool *error)
{
    ASS_Vector buf[3];
    assert(batch_size <= (sizeof(buf) / sizeof(*buf)));

    if (!*str)
        return 0;

    size_t count_total = 0;
    size_t count_batch = 0;
    while (**str) {
        ASS_Vector point;
        if (!get_point(str, &point))
            break;
        buf[count_batch] = point;
        count_total++;
        count_batch++;

        if (count_batch != batch_size)
            continue;

        for (size_t i = 0; i < count_batch; i++)
            if (!add_node(tail, type, buf[i])) {
                *error = true;
                return count_total - count_batch + i;
            }
        count_batch = 0;
    }

    return count_total - count_batch;
}

static inline bool add_root_node(ASS_DrawingToken **root, ASS_DrawingToken **tail,
                                 size_t *points, ASS_Vector point, ASS_TokenType type)
{
    *root = *tail = calloc(1, sizeof(ASS_DrawingToken));
    if (!*root)
        return false;
    (*root)->point = point;
    (*root)->type = type;
    *points = 1;
    return true;
}

/*
 * \brief Tokenize a drawing string into a list of ASS_DrawingToken
 * This also expands points for closing b-splines
 */
static ASS_DrawingToken *drawing_tokenize(const char *str)
{
    const char *p = str;
    ASS_DrawingToken *root = NULL, *tail = NULL, *spline_start = NULL;
    size_t points = 0;
    bool m_seen = false;
    bool error = false;

    while (p && *p) {
        char cmd = *p;
        p++;
        /* VSFilter compat:
         * In guliverkli(2) VSFilter all drawings
         * whose first known (but potentially invalid) command isn't m are rejected.
         * xy-VSF and MPC-HC ISR later relaxed this (possibly inadvertenly),
         * such that all known commands but n are ignored if there was no prior node yet.
         * If an invalid m preceded n, the latter becomes the root node, otherwise
         * if n comes before any other not-ignored command the entire drawing is rejected.
         * 'p' is further restricted and ignored unless there are already >= 3 nodes.
         * This relaxation was a byproduct of a fix for crashing on drawings
         * containing commands with fewer preceding nodes than expected.
         */
        switch (cmd) {
        case 'm':
            m_seen = true;
            if (!root) {
                ASS_Vector point;
                if (!get_point(&p, &point))
                    continue;
                if (!add_root_node(&root, &tail, &points, point, TOKEN_MOVE))
                    return NULL;
            }
            points += add_many_points(&p, &tail, TOKEN_MOVE, 1, &error);
            break;
        case 'n':
            if (!root) {
                ASS_Vector point;
                if (!get_point(&p, &point))
                    continue;
                if (!m_seen)
                    return NULL;
                if (!add_root_node(&root, &tail, &points, point, TOKEN_MOVE_NC))
                    return NULL;
            }
            points += add_many_points(&p, &tail, TOKEN_MOVE_NC, 1, &error);
            break;
        case 'l':
            if (!root)
                continue;
            points += add_many_points(&p, &tail, TOKEN_LINE, 1, &error);
            break;
        case 'b':
            if (!root)
                continue;
            points += add_many_points(&p, &tail, TOKEN_CUBIC_BEZIER, 3, &error);
            break;
        case 's':
            if (!root)
                continue;
            // Only the initial 3 points are TOKEN_B_SPLINE,
            // all following ones are TOKEN_EXTEND_SPLINE
            spline_start = tail;
            if (!add_3_points(&p, &tail, TOKEN_B_SPLINE, &error)) {
                spline_start = NULL;
                break;
            }
            points += 3;
            //-fallthrough
        case 'p':
            if (points < 3)
                continue;
            points += add_many_points(&p, &tail, TOKEN_EXTEND_SPLINE, 1, &error);
            break;
        case 'c':
            if (!spline_start)
                continue;
            // Close b-splines: add the first three points of the b-spline back to the end
            for (int i = 0; i < 3; i++) {
                if (!add_node(&tail, TOKEN_EXTEND_SPLINE, spline_start->point)) {
                    error = true;
                    break;
                }
                spline_start = spline_start->next;
            }
            spline_start = NULL;
            break;
        default:
            // Ignore, just search for next valid command
            break;
        }
        if (error)
            goto fail;
    }

    return root;

fail:
    drawing_free_tokens(root);
    return NULL;
}

static void spline_to_cubic(ASS_Vector p[4])
{
    int x01 = (p[1].x - p[0].x) / 3;
    int y01 = (p[1].y - p[0].y) / 3;
    int x12 = (p[2].x - p[1].x) / 3;
    int y12 = (p[2].y - p[1].y) / 3;
    int x23 = (p[3].x - p[2].x) / 3;
    int y23 = (p[3].y - p[2].y) / 3;

    p[0].x = p[1].x + ((x12 - x01) >> 1);
    p[0].y = p[1].y + ((y12 - y01) >> 1);
    p[3].x = p[2].x + ((x23 - x12) >> 1);
    p[3].y = p[2].y + ((y23 - y12) >> 1);
    p[1].x += x12;
    p[1].y += y12;
    p[2].x -= x12;
    p[2].y -= y12;
}

/*
 * \brief Add curve to drawing
 */
static bool drawing_add_curve(ASS_Outline *outline, ASS_Rect *cbox,
                              ASS_DrawingToken *token, bool spline, int started)
{
    ASS_Vector p[4];
    for (int i = 0; i < 4; ++i) {
        p[i] = token->point;
        rectangle_update(cbox, p[i].x, p[i].y, p[i].x, p[i].y);
        token = token->next;
    }

    if (spline)
        spline_to_cubic(p);

    return (started || ass_outline_add_point(outline, p[0], 0)) &&
        ass_outline_add_point(outline, p[1], 0) &&
        ass_outline_add_point(outline, p[2], 0) &&
        ass_outline_add_point(outline, p[3], OUTLINE_CUBIC_SPLINE);
}

/*
 * Anything produced by our tokenizer is already supposed to fulfill these requirements
 * where relevant, but let's check with an assert in builds without NDEBUG
 */
static inline void assert_3_forward(ASS_DrawingToken *token)
{
    assert(token && token->prev && token->next && token->next->next);
}

static inline void assert_4_back(ASS_DrawingToken *token)
{
    assert(token && token->prev && token->prev->prev && token->prev->prev->prev);
}

/*
 * \brief Convert token list to outline.  Calls the line and curve evaluators.
 */
bool ass_drawing_parse(ASS_Outline *outline, ASS_Rect *cbox,
                       const char *text, ASS_Library *lib)
{
    if (!ass_outline_alloc(outline, DRAWING_INITIAL_POINTS, DRAWING_INITIAL_SEGMENTS))
        return false;
    rectangle_reset(cbox);

    ASS_DrawingToken *tokens = drawing_tokenize(text);

    bool started = false;
    ASS_Vector pen = {0, 0};
    ASS_DrawingToken *token = tokens;
    while (token) {
        // Draw something according to current command
        switch (token->type) {
        case TOKEN_MOVE_NC:
            pen = token->point;
            rectangle_update(cbox, pen.x, pen.y, pen.x, pen.y);
            token = token->next;
            break;
        case TOKEN_MOVE:
            pen = token->point;
            rectangle_update(cbox, pen.x, pen.y, pen.x, pen.y);
            if (started) {
                if (!ass_outline_add_segment(outline, OUTLINE_LINE_SEGMENT))
                    goto error;
                ass_outline_close_contour(outline);
                started = false;
            }
            token = token->next;
            break;
        case TOKEN_LINE: {
            ASS_Vector to = token->point;
            rectangle_update(cbox, to.x, to.y, to.x, to.y);
            if (!started && !ass_outline_add_point(outline, pen, 0))
                goto error;
            if (!ass_outline_add_point(outline, to, OUTLINE_LINE_SEGMENT))
                goto error;
            started = true;
            token = token->next;
            break;
        }
        case TOKEN_CUBIC_BEZIER:
            assert_3_forward(token);
            if (!drawing_add_curve(outline, cbox, token->prev, false, started))
                goto error;
            token = token->next;
            token = token->next;
            token = token->next;
            started = true;
            break;
        case TOKEN_B_SPLINE:
            assert_3_forward(token);
            if (!drawing_add_curve(outline, cbox, token->prev, true, started))
                goto error;
            token = token->next;
            token = token->next;
            token = token->next;
            started = true;
            break;
        case TOKEN_EXTEND_SPLINE:
            assert_4_back(token);
            if (!drawing_add_curve(outline, cbox, token->prev->prev->prev, true, started))
                goto error;
            token = token->next;
            started = true;
            break;
        }
    }

    // Close the last contour
    if (started) {
        if (!ass_outline_add_segment(outline, OUTLINE_LINE_SEGMENT))
            goto error;
        ass_outline_close_contour(outline);
    }

    if (lib)
        ass_msg(lib, MSGL_V,
                "Parsed drawing with %zu points and %zu segments",
                outline->n_points, outline->n_segments);

    drawing_free_tokens(tokens);
    return true;

error:
    drawing_free_tokens(tokens);
    ass_outline_free(outline);
    return false;
}

enum { PATH_ADD, PATH_HOLE, PATH_KNOCKOUT, PATH_OPERATIONS };

/* Limits apply only to the extended syntax. Bound both source work and
 * expansion into curves before handing any coordinates to the stroker. */
#define PATH_MAX_POINTS 65536
#define PATH_COORD_LIMIT (OUTLINE_MAX / 4)

typedef struct {
    ASS_Outline outline[PATH_OPERATIONS];
    int operation;
    bool moved, started, spline;
    ASS_Vector pen, current, spline_first[3], spline_last[3];
    size_t points;
} DrawingPath;

static bool close_path(DrawingPath *path)
{
    if (!path->started)
        return true;
    ASS_Outline *outline = &path->outline[path->operation];
    if (!ass_outline_add_segment(outline, OUTLINE_LINE_SEGMENT))
        return false;
    ass_outline_close_contour(outline);
    path->started = false;
    return true;
}

/* points excludes the current point and includes the destination. */
static bool emit_path_segment(DrawingPath *path, const ASS_Vector *points, int order)
{
    ASS_Outline *outline = &path->outline[path->operation];
    path->points += order + !path->started;
    if (path->points > PATH_MAX_POINTS)
        return false;
    if (!outline->max_points && !ass_outline_alloc(outline, 16, 16))
        return false;
    if (!path->started &&
            !ass_outline_add_point(outline, path->pen, 0))
        return false;
    for (int i = 0; i < order; i++)
        if (!ass_outline_add_point(outline, points[i], i == order - 1 ? order : 0))
            return false;
    path->started = true;
    path->current = points[order - 1];
    path->pen = path->current;
    return true;
}

static bool spline_point(DrawingPath *path, ASS_Vector point)
{
    ASS_Vector cubic[4] = {
        path->spline_last[0], path->spline_last[1], path->spline_last[2], point
    };
    path->spline_last[0] = path->spline_last[1];
    path->spline_last[1] = path->spline_last[2];
    path->spline_last[2] = point;
    spline_to_cubic(cubic);
    if (!path->started)
        path->pen = cubic[0];
    return emit_path_segment(path, cubic + 1, 3);
}

static bool quantize_path_point(ASS_Vector *point, double x, double y)
{
    if (!(fabs(x) <= OUTLINE_MAX && fabs(y) <= OUTLINE_MAX))
        return false;
    *point = (ASS_Vector) { ass_lrint(x), ass_lrint(y) };
    return true;
}

/* SVG endpoint-to-center conversion in d6, followed by cubic segments
 * spanning at most 45 degrees. Use the input endpoint for the final join. */
static bool arc_path(DrawingPath *path, const double v[7], ASS_Vector end)
{
    ASS_Vector start = path->started ? path->current : path->pen;
    if (start.x == end.x && start.y == end.y)
        return true;
    double rx = fabs(v[0]) * 64, ry = fabs(v[1]) * 64;
    if (!rx || !ry)
        return emit_path_segment(path, &end, 1);
    double angle = remainder(v[2], 360) * (ASS_PI / 180);
    double cs = cos(angle), sn = sin(angle);
    double dx = (start.x - (double) end.x) / 2;
    double dy = (start.y - (double) end.y) / 2;
    double axis = FFMAX(rx, ry);
    double ax = rx / axis, ay = ry / axis;
    if (!ax || !ay)
        return true;
    double lx = (cs * dx + sn * dy) / ax;
    double ly = (cs * dy - sn * dx) / ay;
    double required = hypot(lx, ly);
    if (!(required > 0) || !isfinite(required))
        return true;
    double corrected = FFMAX(axis, required);
    rx = ax * corrected;
    ry = ay * corrected;
    double x = lx / corrected, y = ly / corrected;
    double d = required / corrected;
    double side = v[3] == v[4] ? -1 : 1;
    double factor = side * sqrt(FFMAX(0, 1 - d * d));
    double cx = factor * y / d, cy = -factor * x / d;
    double a = atan2(y - cy, x - cx);
    double b = atan2(-y - cy, -x - cx);
    double sweep = b - a;
    if (v[4] && sweep < 0)
        sweep += 2 * ASS_PI;
    if (!v[4] && sweep > 0)
        sweep -= 2 * ASS_PI;
    int count = FFMAX(1, (int) ceil(fabs(sweep) / (ASS_PI / 4)));
    double step = sweep / count;
    double k = (4.0 / 3) * tan(step / 4);
    double ox = (start.x + (double) end.x) / 2;
    double oy = (start.y + (double) end.y) / 2;
    ASS_Vector curves[8][3];
    for (int i = 0; i < count; i++) {
        double s0 = sin(a), c0 = cos(a);
        a += step;
        double s1 = sin(a), c1 = cos(a);
        double xs[3] = { c0 - k * s0, c1 + k * s1, c1 };
        double ys[3] = { s0 + k * c0, s1 - k * c1, s1 };
        for (int j = 0; j < 3; j++) {
            double u = (cx + xs[j]) * rx, w = (cy + ys[j]) * ry;
            if (!quantize_path_point(&curves[i][j], ox + cs * u - sn * w,
                                     oy + sn * u + cs * w))
                return true; // out-of-range arc, leave the pen intact
        }
    }
    curves[count - 1][2] = end;
    for (int i = 0; i < count; i++)
        if (!emit_path_segment(path, curves[i], 3))
            return false;
    return true;
}

static bool path_letter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool path_command_end(char c)
{
    return !c || c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
           c == '+' || c == '-' || c == '.' || (c >= '0' && c <= '9');
}

bool ass_drawing_has_extended_curves(const char *text, size_t length)
{
    for (size_t i = 0; i < length; i++)
        if ((text[i] == 'q' || text[i] == 'a') &&
                (!i || !path_letter(text[i - 1])) &&
                (i + 1 == length || path_command_end(text[i + 1])))
            return true;
    return false;
}

static bool parse_path(DrawingPath *path, const char *text, bool prefixes)
{
    const char *p = text;
    while (*p) {
        if (!path_letter(*p)) {
            p++;
            continue;
        }
        const char *word = p++;
        while (path_letter(*p))
            p++;
        size_t length = p - word;
        int operation = PATH_ADD;
        if (length == 2 && prefixes && (*word == 'h' || *word == 'k')) {
            operation = *word++ == 'h' ? PATH_HOLE : PATH_KNOCKOUT;
            length--;
        }
        if (length != 1 || !path_command_end(*p))
            continue;
        char command = *word;
        bool move = command == 'm' || command == 'n';
        if (!move && (!path->moved || operation != path->operation))
            continue;
        if (command == 'c') {
            if (path->spline)
                for (int i = 0; i < 3; i++)
                    if (!spline_point(path, path->spline_first[i]))
                        return false;
            path->spline = false;
            continue;
        }
        int count;
        switch (command) {
        case 'm': case 'n': case 'l': case 'p': count = 2; break;
        case 'q': count = 4; break;
        case 'b': case 's': count = 6; break;
        case 'a': count = 7; break;
        default: continue;
        }
        if (command != 'p')
            path->spline = false;
        while (*p) {
            double v[7];
            int i;
            for (i = 0; i < count; i++)
                if (!mystrtod((char **) &p, &v[i]) ||
                        !(fabs(v[i]) <= PATH_COORD_LIMIT / 64.0))
                    break;
            if (i != count)
                break;
            int n = command == 'a' ? 1 : count / 2;
            ASS_Vector points[3];
            for (i = 0; i < n; i++) {
                int j = command == 'a' ? 5 : 2 * i;
                points[i] = (ASS_Vector) {
                    ass_lrint(v[j] * 64), ass_lrint(v[j + 1] * 64)
                };
            }
            if (move) {
                if ((command == 'm' || operation != path->operation) &&
                        !close_path(path))
                    return false;
                path->operation = operation;
                path->moved = true;
                path->pen = points[0];
            } else if (command == 'a') {
                if ((v[3] == 0 || v[3] == 1) && (v[4] == 0 || v[4] == 1) &&
                        !arc_path(path, v, points[0]))
                    return false;
            } else if (command == 's') {
                path->spline_first[0] = path->pen;
                path->spline_first[1] = points[0];
                path->spline_first[2] = points[1];
                memcpy(path->spline_last, path->spline_first, sizeof(path->spline_last));
                path->spline = true;
                if (!spline_point(path, points[2]))
                    return false;
                command = 'p';
                count = 2;
            } else if (command == 'p') {
                if (path->spline && !spline_point(path, points[0]))
                    return false;
            } else if (!emit_path_segment(path, points, n)) {
                return false;
            }
        }
    }
    return close_path(path);
}

/* Flatten only paths that enter a Boolean operation. Coordinates are d6;
 * halve with de Casteljau until the controls are within half a d6 unit of
 * the linear parameterization. This also handles cusps and reversals. */
#define BOOLEAN_MAX_POINTS 8192
#define BOOLEAN_MAX_BYTES (32 * 1024 * 1024)

typedef struct tess_block TessBlock;
struct tess_block {
    TessBlock *next, **previous;
    size_t size;
};

/* Both the metadata and the payload start at aligned offsets. */
enum { TESS_BLOCK_HEADER_SIZE = TESS_ALIGN_UP(sizeof(TessBlock), TESS_ALLOC_ALIGNMENT) };

typedef struct {
    jmp_buf oom;
    TessBlock *blocks;
    size_t bytes;
    int count, total;
    TESSreal points[BOOLEAN_MAX_POINTS][2];
} TessWorkspace;

TESS_STATIC_ASSERT(tess_block_alignment, TESS_ALLOC_ALIGNMENT >= TESS_ALIGNOF(TessBlock));
TESS_STATIC_ASSERT(tess_block_payload_alignment,
                   TESS_BLOCK_HEADER_SIZE % TESS_ALLOC_ALIGNMENT == 0);
TESS_STATIC_ASSERT(tess_workspace_alignment,
                   TESS_ALLOC_ALIGNMENT >= TESS_ALIGNOF(TessWorkspace));
TESS_STATIC_ASSERT(tess_workspace_jump_alignment,
                   offsetof(TessWorkspace, oom) % TESS_JUMP_ALIGNMENT == 0);

static void *path_tess_alloc(void *opaque, unsigned size)
{
    TessWorkspace *work = opaque;
    if (size > BOOLEAN_MAX_BYTES - TESS_BLOCK_HEADER_SIZE ||
            (size_t) size + TESS_BLOCK_HEADER_SIZE > BOOLEAN_MAX_BYTES - work->bytes)
        longjmp(work->oom, 1);
    size_t total = (size_t) size + TESS_BLOCK_HEADER_SIZE;
    TessBlock *block = ass_aligned_alloc(TESS_ALLOC_ALIGNMENT, total, false);
    if (!block)
        longjmp(work->oom, 1);
    void *payload = (char *) block + TESS_BLOCK_HEADER_SIZE;
    if (!TESS_IS_ALIGNED(block, TESS_ALLOC_ALIGNMENT) ||
            !TESS_IS_ALIGNED(payload, TESS_ALLOC_ALIGNMENT)) {
        ass_aligned_free(block);
        longjmp(work->oom, 1);
    }
    block->size = size;
    block->previous = &work->blocks;
    block->next = work->blocks;
    if (work->blocks)
        work->blocks->previous = &block->next;
    work->blocks = block;
    work->bytes += total;
    return payload;
}

static void free_path_tess_block(TessWorkspace *work, TessBlock *block)
{
    *block->previous = block->next;
    if (block->next)
        block->next->previous = block->previous;
    work->bytes -= block->size + TESS_BLOCK_HEADER_SIZE;
    ass_aligned_free(block);
}

static void path_tess_free(void *opaque, void *ptr)
{
    if (ptr)
        free_path_tess_block(opaque, (TessBlock *) ((char *) ptr - TESS_BLOCK_HEADER_SIZE));
}

static void *path_tess_realloc(void *opaque, void *ptr, unsigned size)
{
    void *result = path_tess_alloc(opaque, size);
    if (ptr) {
        TessBlock *block = (TessBlock *) ((char *) ptr - TESS_BLOCK_HEADER_SIZE);
        memcpy(result, ptr, FFMIN(size, block->size));
        free_path_tess_block(opaque, block);
    }
    return result;
}

static TESStesselator *new_path_tess(TessWorkspace *work)
{
    TESSalloc allocator = {
        .memalloc = path_tess_alloc, .memrealloc = path_tess_realloc,
        .memfree = path_tess_free, .userData = work,
        .meshEdgeBucketSize = 32, .meshVertexBucketSize = 32,
        .meshFaceBucketSize = 32, .dictNodeBucketSize = 32,
        .regionBucketSize = 32,
    };
    TESStesselator *tess = tessNewTess(&allocator);
    if (!tess)
        longjmp(work->oom, 1);
    return tess;
}

static bool flatten_point(TessWorkspace *work, ASS_DVector p)
{
    if (work->total == BOOLEAN_MAX_POINTS)
        return false;
    /* Use script coordinates in tess2, whose input range is +/- 2^23. */
    work->points[work->count][0] = p.x / 64;
    work->points[work->count++][1] = p.y / 64;
    work->total++;
    return true;
}

static bool flatten_segment(TessWorkspace *work, const ASS_DVector *p, int order)
{
    bool flat = true;
    for (int i = 1; i < order; i++) {
        double t = (double) i / order;
        flat &= fabs(p[i].x - ((1 - t) * p[0].x + t * p[order].x)) <= 0.5 &&
                fabs(p[i].y - ((1 - t) * p[0].y + t * p[order].y)) <= 0.5;
    }
    if (flat)
        return flatten_point(work, p[order]);

    ASS_DVector left[4], right[4], split[4];
    memcpy(split, p, (order + 1) * sizeof(*p));
    left[0] = p[0];
    right[order] = p[order];
    for (int i = 1; i <= order; i++) {
        for (int j = 0; j <= order - i; j++)
            split[j] = (ASS_DVector) {
                (split[j].x + split[j + 1].x) * 0.5,
                (split[j].y + split[j + 1].y) * 0.5,
            };
        left[i] = split[0];
        right[order - i] = split[order - i];
    }
    return flatten_segment(work, left, order) && flatten_segment(work, right, order);
}

static bool tess_boundary(TESStesselator *tess, int winding)
{
    const TESSreal normal[3] = {0, 0, 1};
    return tessTesselate(tess, winding, TESS_BOUNDARY_CONTOURS, 0, 2, normal);
}

static bool transfer_boundary(TESStesselator *dst, TESStesselator *src, bool reverse)
{
    const TESSindex *contours = tessGetElements(src);
    const TESSreal *verts = tessGetVertices(src);
    if (tessGetVertexCount(src) > BOOLEAN_MAX_POINTS)
        return false;
    tessSetOption(dst, TESS_REVERSE_CONTOURS, reverse);
    for (int i = 0; i < tessGetElementCount(src); i++)
        tessAddContour(dst, 2, verts + 2 * contours[2 * i],
                       2 * sizeof(*verts), contours[2 * i + 1]);
    tessSetOption(dst, TESS_REVERSE_CONTOURS, 0);
    return true;
}

static bool tess_add_outline(TessWorkspace *work, TESStesselator *dst,
                             const ASS_Outline *outline, bool union_contours)
{
    const ASS_Vector *points = outline->points, *start = points;
    work->count = 0;
    for (size_t i = 0; i < outline->n_segments; i++) {
        int segment = outline->segments[i];
        int order = segment & OUTLINE_COUNT_MASK;
        bool close = segment & OUTLINE_CONTOUR_END;
        ASS_DVector p[4];
        for (int j = 0; j <= order; j++) {
            const ASS_Vector *v = close && j == order ? start : points + j;
            p[j] = (ASS_DVector) { v->x, v->y };
        }
        if (!work->count && !flatten_point(work, p[0]))
            return false;
        if (!flatten_segment(work, p, order))
            return false;
        points += order;
        if (!close)
            continue;
        if (work->count > 3) {
            if (union_contours) {
                /* Normalize each contour on its own, including contours
                 * with self-intersections and zero signed area. */
                TESStesselator *one = new_path_tess(work);
                tessAddContour(one, 2, work->points, sizeof(work->points[0]),
                               work->count - 1);
                bool ok = tess_boundary(one, TESS_WINDING_NONZERO) &&
                    transfer_boundary(dst, one, false);
                tessDeleteTess(one);
                if (!ok)
                    return false;
            } else {
                tessAddContour(dst, 2, work->points, sizeof(work->points[0]),
                               work->count - 1);
            }
        }
        start = points;
        work->count = 0;
    }
    return true;
}

static bool collinear_join(ASS_Vector a, ASS_Vector b, ASS_Vector c)
{
    int64_t dx = b.x - a.x, dy = b.y - a.y;
    int64_t ex = c.x - b.x, ey = c.y - b.y;
    return dx * ey == dy * ex && dx * ex + dy * ey >= 0;
}

/* The sweep can break a straight boundary at intersections. Remove those
 * extra vertices after quantization so the stroker and rasterizer see the
 * same edges regardless of how many subtractors covered the boundary. */
static bool add_boolean_contour(ASS_Outline *out, const TESSreal *points, int count)
{
    ASS_Vector *start = out->points + out->n_points;
    int n = 0;
    for (int i = 0; i < count; i++) {
        ASS_Vector pt;
        if (!quantize_path_point(&pt, 64 * points[2 * i], 64 * points[2 * i + 1]))
            return false;
        if (n && pt.x == start[n - 1].x && pt.y == start[n - 1].y)
            continue;
        while (n >= 2 && collinear_join(start[n - 2], start[n - 1], pt))
            n--;
        start[n++] = pt;
    }
    int first = 0;
    while (n - first >= 3) {
        if (collinear_join(start[n - 2], start[n - 1], start[first]))
            n--;
        else if (collinear_join(start[n - 1], start[first], start[first + 1]))
            first++;
        else
            break;
    }
    n -= first;
    if (n < 3)
        return true;
    if (first)
        memmove(start, start + first, n * sizeof(*start));
    memset(out->segments + out->n_segments, OUTLINE_LINE_SEGMENT, n);
    out->n_points += n;
    out->n_segments += n;
    ass_outline_close_contour(out);
    return true;
}

static bool drawing_boolean(TessWorkspace *work, ASS_Outline *out,
                            const ASS_Outline *add, const ASS_Outline *subtract)
{
    if (setjmp(work->oom))
        return false;
    TESStesselator *result = new_path_tess(work);
    if (add) {
        TESStesselator *base = new_path_tess(work);
        TESStesselator *holes = new_path_tess(work);
        if (!tess_add_outline(work, base, add, false) ||
                !tess_boundary(base, TESS_WINDING_NONZERO) ||
                !transfer_boundary(result, base, false) ||
                !tess_add_outline(work, holes, subtract, true) ||
                !tess_boundary(holes, TESS_WINDING_POSITIVE) ||
                !transfer_boundary(result, holes, true))
            return false;
    } else if (!tess_add_outline(work, result, subtract, true)) {
        return false;
    }
    if (!tess_boundary(result, TESS_WINDING_POSITIVE))
        return false;
    int n = tessGetVertexCount(result);
    if (!n)
        return true;
    if (n > BOOLEAN_MAX_POINTS || !ass_outline_alloc(out, n, n))
        return false;
    const TESSindex *contours = tessGetElements(result);
    const TESSreal *points = tessGetVertices(result);
    for (int i = 0; i < tessGetElementCount(result); i++) {
        int first = contours[2 * i], count = contours[2 * i + 1];
        if (!add_boolean_contour(out, points + 2 * first, count))
            return false;
    }
    return true;
}

static void curve_extrema(double p[4], int order, int32_t *min, int32_t *max)
{
    double a = order == 3 ? p[3] - 3 * p[2] + 3 * p[1] - p[0] : 0;
    double b = (order == 3 ? 2 : 1) * (p[2] - 2 * p[1] + p[0]);
    double c = p[1] - p[0];
    double roots[2];
    int n = 0;
    if (a) {
        double discriminant = b * b - 4 * a * c;
        if (discriminant >= 0) {
            double q = -0.5 * (b + copysign(sqrt(discriminant), b));
            roots[n++] = q / a;
            if (q)
                roots[n++] = c / q;
        }
    } else if (b) {
        roots[n++] = -c / b;
    }
    for (int i = 0; i < n; i++) {
        double t = roots[i], u = 1 - t;
        if (t <= 0 || t >= 1)
            continue;
        double v = order == 2 ? u * u * p[0] + 2 * u * t * p[1] + t * t * p[2] :
            u * u * u * p[0] + 3 * u * u * t * p[1] + 3 * u * t * t * p[2] + t * t * t * p[3];
        *min = FFMIN(*min, ass_lrint(v));
        *max = FFMAX(*max, ass_lrint(v));
    }
}

static void path_bounds(const ASS_Outline *outline, ASS_Rect *bounds)
{
    rectangle_reset(bounds);
    const ASS_Vector *pt = outline->points, *start = pt;
    for (size_t i = 0; i < outline->n_segments; i++) {
        int seg = outline->segments[i], order = seg & OUTLINE_COUNT_MASK;
        const ASS_Vector *end = seg & OUTLINE_CONTOUR_END ? start : pt + order;
        rectangle_update(bounds, pt->x, pt->y, pt->x, pt->y);
        if (order > 1) {
            double x[4] = { pt[0].x, pt[1].x, end->x, end->x };
            double y[4] = { pt[0].y, pt[1].y, end->y, end->y };
            if (order == 3) {
                x[2] = pt[2].x;
                y[2] = pt[2].y;
            }
            curve_extrema(x, order, &bounds->x_min, &bounds->x_max);
            curve_extrema(y, order, &bounds->y_min, &bounds->y_max);
        }
        pt += order;
        if (seg & OUTLINE_CONTOUR_END)
            start = pt;
    }
    if (!outline->n_segments)
        *bounds = (ASS_Rect) {0};
}

static bool path_is_single_contour(const ASS_Outline *outline)
{
    for (size_t i = 1; i < outline->n_segments; i++)
        if (outline->segments[i - 1] & OUTLINE_CONTOUR_END)
            return false;
    return true;
}

bool ass_drawing_outline_rectangle(const ASS_Outline *outline, ASS_Rect *bounds)
{
    if (outline->n_points != 4 || outline->n_segments != 4 ||
            !path_is_single_contour(outline))
        return false;
    const ASS_Vector *p = outline->points;
    for (int i = 0; i < 4; i++) {
        ASS_Vector a = p[i], b = p[(i + 1) % 4];
        if ((a.x == b.x) == (a.y == b.y))
            return false;
    }
    if ((p[0].x == p[1].x) == (p[1].x == p[2].x) ||
            p[0].x == p[2].x || p[0].y == p[2].y)
        return false;
    *bounds = (ASS_Rect) {
        FFMIN(p[0].x, p[2].x), FFMIN(p[0].y, p[2].y),
        FFMAX(p[0].x, p[2].x), FFMAX(p[0].y, p[2].y),
    };
    return true;
}

static void take_path_outline(ASS_Outline *dst, ASS_Outline *src)
{
    *dst = *src;
    ass_outline_clear(src);
}

bool ass_drawing_parse_extended(ASS_Outline *outline, ASS_Rect *bounds,
                                const char *text, ASS_DrawingMode mode)
{
    if (strlen(text) > ASS_EXTENDED_DRAWING_MAX_BYTES)
        return false;
    DrawingPath path = {0};
    bool ok = parse_path(&path, text, mode != DRAWING_CLIP);
    ASS_Outline *add = &path.outline[PATH_ADD];
    ASS_Outline *sub = &path.outline[mode == DRAWING_KNOCKOUT ? PATH_KNOCKOUT : PATH_HOLE];
    ass_outline_clear(outline);
    ASS_Rect outer, inner;
    if (!ok) {
        // Discard all partial outlines below.
    } else if (mode == DRAWING_KNOCKOUT && path_is_single_contour(sub)) {
        // Nonzero rasterization already normalizes the winding of a single
        // knockout contour. Keep its curves and exact subpixel geometry.
        take_path_outline(outline, sub);
    } else if (mode != DRAWING_KNOCKOUT && (!sub->n_segments || !add->n_segments)) {
        take_path_outline(outline, add);
    } else if (mode == DRAWING_MODERN && ass_drawing_outline_rectangle(add, &outer) &&
            ass_drawing_outline_rectangle(sub, &inner) &&
            outer.x_min < inner.x_min && outer.y_min < inner.y_min &&
            outer.x_max > inner.x_max && outer.y_max > inner.y_max) {
        // An entirely enclosed rectangle has no intersections to resolve.
        ok = ass_outline_alloc(outline, 8, 8);
        if (ok) {
            ass_outline_add_rect(outline, outer.x_min, outer.y_min, outer.x_max, outer.y_max);
            ass_outline_add_rect(outline, inner.x_min, inner.y_max, inner.x_max, inner.y_min);
        }
    } else {
        TessWorkspace *work = ass_aligned_alloc(TESS_ALLOC_ALIGNMENT, sizeof(*work), true);
        ok = false;
        if (work) {
            if (TESS_IS_ALIGNED(work, TESS_ALLOC_ALIGNMENT)) {
                ok = drawing_boolean(work, outline, mode == DRAWING_KNOCKOUT ? NULL : add, sub);
                while (work->blocks)
                    free_path_tess_block(work, work->blocks);
            }
            ass_aligned_free(work);
        }
    }
    for (int i = 0; i < PATH_OPERATIONS; i++)
        ass_outline_free(&path.outline[i]);
    if (!ok) {
        ass_outline_free(outline);
        return false;
    }
    path_bounds(outline, bounds);
    return true;
}
