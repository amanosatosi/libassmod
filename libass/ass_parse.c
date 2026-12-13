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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <ctype.h>
#include <stddef.h>

#include "ass_library.h"
#include "ass_render.h"
#include "ass_parse.h"
#include "ass_string.h"
#include "ass_rnd.h"
#include "ass_priv.h"

#define MAX_VALID_NARGS 33
#define CURVED_TEXT_MAX_PATH_BYTES 65536
#define MAX_BE 127
#define NBSP 0xa0   // unicode non-breaking space character

bool ass_prepare_override_block(char **start, char **end, ASS_OverrideText **storage)
{
    *storage = NULL;
    char *first = *start;
    while (first < *end && *first != '[' &&
            !(*first == '\\' && first + 1 < *end && first[1] == 'N'))
        first++;
    if (first == *end)
        return true;

    // Numeric parsers and stored string views require contiguous characters.
    // Allocate only for annotated blocks, without modifying the ASS source.
    size_t length = *end - *start;
    if (length > SIZE_MAX - sizeof(ASS_OverrideText) - 2)
        return false;
    ASS_OverrideText *buffer = malloc(sizeof(*buffer) + length + 2);
    if (!buffer)
        return false;
    buffer->next = NULL;
    size_t prefix = first - *start;
    memcpy(buffer->text, *start, prefix);
    char *out = buffer->text + prefix;
    for (char *p = first; p < *end;) {
        if (*p == '[') {
            char *close = memchr(p + 1, ']', *end - (p + 1));
            p = close ? close + 1 : *end;
        } else if (*p == '\\' && p + 1 < *end && p[1] == 'N') {
            p += 2;
        } else {
            *out++ = *p++;
        }
    }
    // Preserve the parser's end sentinel as well as a terminating NUL.
    out[0] = **end;
    out[1] = '\0';
    *start = buffer->text;
    *end = out;
    *storage = buffer;
    return true;
}

struct arg {
    char *start, *end;
};

typedef struct colorcode_tag {
    struct colorcode_tag *next;
    char *name, *name_end, *end;
    int nargs, empty_args;
    bool has_backslash_arg, balanced_args;
    struct arg args[];
} ColorcodeTag;

typedef struct colorcode_block {
    struct colorcode_block *next;
    ColorcodeTag *tags;
    size_t length;
    char text[];
} ColorcodeBlock;

static char *parse_tags(RenderContext *state, char *p, char *end, double pwr,
                        bool nested, ColorcodeTag ***tail, const ColorcodeBlock *replay);

struct ass_colorcode_program {
    ColorcodeBlock *first;
    bool expression_geometry;
};

void ass_free_colorcode_program(ASS_ColorcodeProgram *program)
{
    if (!program)
        return;
    while (program->first) {
        ColorcodeBlock *block = program->first;
        program->first = block->next;
        while (block->tags) {
            ColorcodeTag *tag = block->tags;
            block->tags = tag->next;
            free(tag);
        }
        free(block);
    }
    free(program);
}

ASS_ColorcodeProgram *ass_compile_colorcode(const char *text)
{
    ASS_ColorcodeProgram *program = calloc(1, sizeof(*program));
    if (!program)
        return NULL;

    ColorcodeBlock **tail = &program->first;
    for (const char *p = text; *p;) {
        const char *start, *end;
        bool braced = *p == '{';
        if (braced) {
            start = p + 1;
            end = strchr(start, '}');
            if (!end)
                break;
            p = end + 1;
        } else if (*p == '\\') {
            start = p;
            end = strchr(start, '{');
            if (!end)
                end = start + strlen(start);
            p = end;
        } else {
            p++;
            continue;
        }
        if (start == end)
            continue;

        char *begin = (char *) start, *stop = (char *) end;
        ASS_OverrideText *storage = NULL;
        if (braced &&
                !ass_prepare_override_block(&begin, &stop, &storage))
            goto fail;

        size_t length = stop - begin;
        ColorcodeBlock *block = malloc(sizeof(*block) + length + 2);
        if (!block) {
            free(storage);
            goto fail;
        }
        block->next = NULL;
        block->tags = NULL;
        block->length = length;
        memcpy(block->text, begin, length);
        // The parser can inspect the end sentinel.
        block->text[length] = *stop;
        block->text[length + 1] = 0;
        program->expression_geometry |= ass_expr_uses_geometry(block->text,
                                                               block->text + length);
        free(storage);
        *tail = block;
        tail = &block->next;
        ColorcodeTag **tags = &block->tags;
        if (!parse_tags(NULL, block->text, block->text + length, 1.0, false, &tags, NULL))
            goto fail;
    }
    return program;

fail:
    ass_free_colorcode_program(program);
    return NULL;
}

bool ass_colorcode_uses_geometry(const ASS_ColorcodeProgram *program)
{
    return program->expression_geometry;
}

void ass_apply_colorcode_program(RenderContext *state, const ASS_ColorcodeProgram *program)
{
    bool old_mode = state->colorcode_parse;
    state->colorcode_parse = true;
    for (const ColorcodeBlock *block = program->first; block; block = block->next)
        parse_tags(state, block->text, block->text + block->length, 1.0, false, NULL, block);
    state->colorcode_parse = old_mode;
}

void ass_free_override_buffers(RenderContext *state)
{
    while (state->override_buffers) {
        ASS_OverrideText *buffer = state->override_buffers;
        state->override_buffers = buffer->next;
        free(buffer);
    }
}

static bool parse_int32_arg_strict(struct arg arg, int32_t *out);
static bool parse_double_arg_strict(struct arg arg, double *out);
static inline int32_t dtoi32(double val);

static inline int32_t argtoi32(struct arg arg)
{
    int32_t value;
    mystrtoi32(&arg.start, 10, &value);
    return value;
}

static inline double argtod(struct arg arg)
{
    double value;
    mystrtod(&arg.start, &value);
    return value;
}

#define EXPR_CACHE_SIZE 128

static bool evaluate_expression(RenderContext *state, struct arg arg,
                                bool percent, double *out)
{
    size_t length = arg.end - arg.start;
    if (!state || state->expression_baseline || !state->event ||
            length > ASS_EXPR_MAX_LENGTH)
        return false;
    ASS_Renderer *renderer = state->renderer;
    if (!renderer->expression_cache)
        renderer->expression_cache = calloc(EXPR_CACHE_SIZE, sizeof(*renderer->expression_cache));
    ASS_Expression local;
    const ASS_Expression *expr;
    if (renderer->expression_cache) {
        unsigned hash = 2166136261u ^ percent;
        for (size_t i = 0; i < length; i++)
            hash = (hash ^ (uint8_t) arg.start[i]) * 16777619u;
        ASS_ExprCacheEntry *entry = &renderer->expression_cache[hash % EXPR_CACHE_SIZE];
        if (entry->length != length || entry->percent != percent ||
                memcmp(entry->text, arg.start, length)) {
            entry->length = length;
            entry->percent = percent;
            memcpy(entry->text, arg.start, length);
            entry->valid = ass_expr_compile(arg.start, arg.end, percent, &entry->expr);
        }
        if (!entry->valid)
            return false;
        expr = &entry->expr;
    } else {
        if (!ass_expr_compile(arg.start, arg.end, percent, &local))
            return false;
        expr = &local;
    }
    return ass_expr_eval(expr, state->event->Duration, &state->expression_bounds, out);
}

static bool dynamic_number(RenderContext *state, struct arg arg, double *out)
{
    // Leave headroom for D6 coordinates, scaling and subsequent arithmetic.
    return evaluate_expression(state, arg, false, out) && fabs(*out) <= 1000000;
}

static bool expression_number(RenderContext *state, struct arg arg, double *out)
{
    return ass_expr_candidate(arg.start, arg.end, false) ?
        dynamic_number(state, arg, out) : parse_double_arg_strict(arg, out);
}

/* Each tag still chooses how to read a literal. An expression must fit the
 * existing integer representation and is truncated toward zero. */
static bool time_arg(RenderContext *state, struct arg arg, bool transform,
                     bool integer_literal, int32_t *out)
{
    if (!ass_expr_candidate(arg.start, arg.end, transform)) {
        if (!transform && memchr(arg.start, '%', arg.end - arg.start))
            return false;
        *out = integer_literal ? argtoi32(arg) : dtoi32(argtod(arg));
        return true;
    }
    double value;
    if (!evaluate_expression(state, arg, transform, &value) ||
            value < INT32_MIN || value > INT32_MAX)
        return false;
    *out = (int32_t) value;
    return true;
}

typedef enum {
    NUM_SIGNED,       // bare signs are absolute; relative values require ~
    NUM_NONNEGATIVE,  // bare signs also introduce relative values
} NumericDomain;

typedef struct {
    double value;
    bool relative;
} NumericOperand;

/* Keep absolute parsing at each tag's existing strictness. Only the new
 * relative spelling requires a complete, finite signed operand. Resolution
 * happens in script units, before the tag's own conversion and validation. */
static bool parse_numeric_operand(RenderContext *state, struct arg arg, NumericDomain domain,
                                  bool strict, NumericOperand *out)
{
    char *ptr = arg.start;
    skip_spaces(&ptr);
    bool explicit_relative = ptr < arg.end && *ptr == '~';
    if (explicit_relative)
        ptr++;
    bool sign = ptr < arg.end && (*ptr == '+' || *ptr == '-');
    if (explicit_relative && !sign)
        return false;
    out->relative = explicit_relative || (domain == NUM_NONNEGATIVE && sign);
    if (ass_expr_candidate(ptr, arg.end, false)) {
        /* A unary sign belongs to an expression. Tilde remains an explicit
         * relative prefix, including its required sign. */
        out->relative = explicit_relative;
        return dynamic_number(state, (struct arg) {ptr, arg.end}, &out->value) &&
               (explicit_relative || domain == NUM_SIGNED || out->value >= 0);
    }
    if (out->relative) {
        if (!mystrtod(&ptr, &out->value) || !isfinite(out->value))
            return false;
        while (ptr < arg.end && (*ptr == ' ' || *ptr == '\t'))
            ptr++;
        if (ptr != arg.end)
            return false;
    } else if (strict) {
        if (!parse_double_arg_strict(arg, &out->value))
            return false;
    } else {
        out->value = argtod(arg);
    }
    return true;
}

static double resolve_numeric_operand(NumericOperand operand, double current)
{
    return operand.relative ? current + operand.value : operand.value;
}

typedef enum {
    POSITION_X,
    POSITION_Y,
} PositionAxis;

/* Relative position operands are author-facing directional shorthand:
 * +X means right and +Y means up. Absolute ASS screen Y increases downward.
 * Convert only relative positional Y to a screen-space delta; raw coordinates
 * and signed scalar properties must keep numeric increase/decrease semantics.
 * Deferred position transforms store this delta but still resolve their base
 * at the existing start boundary, after automatic placement is available. */
static NumericOperand position_operand_to_screen(NumericOperand operand,
                                                 PositionAxis axis)
{
    if (operand.relative && axis == POSITION_Y)
        operand.value = -operand.value;
    return operand;
}

static double resolve_position_operand(NumericOperand operand, double current,
                                       PositionAxis axis)
{
    return resolve_numeric_operand(position_operand_to_screen(operand, axis), current);
}

static double position_argtod(RenderContext *state, struct arg arg, double current, PositionAxis axis)
{
    NumericOperand operand;
    if (!parse_numeric_operand(state, arg, NUM_SIGNED, false, &operand))
        return current;
    return resolve_position_operand(operand, current, axis);
}

static bool position_arg_strict(RenderContext *state, struct arg arg, double current,
                                PositionAxis axis, double *value)
{
    NumericOperand operand;
    if (!parse_numeric_operand(state, arg, NUM_SIGNED, true, &operand))
        return false;
    *value = resolve_position_operand(operand, current, axis);
    return isfinite(*value);
}

static bool move_coordinate(RenderContext *state, struct arg arg,
                            double current, PositionAxis axis, double *out)
{
    if (ass_expr_candidate(arg.start, arg.end, false))
        return position_arg_strict(state, arg, current, axis, out);
    *out = position_argtod(state, arg, current, axis);
    return true;
}

static double numeric_argtod(RenderContext *state, struct arg arg, double current, NumericDomain domain)
{
    NumericOperand operand;
    if (!parse_numeric_operand(state, arg, domain, false, &operand))
        return current;
    return resolve_numeric_operand(operand, current);
}

static void numeric_argtod_pair(RenderContext *state, struct arg arg, double current_x, double current_y,
                                NumericDomain domain, double *x, double *y)
{
    NumericOperand operand;
    if (!parse_numeric_operand(state, arg, domain, false, &operand)) {
        *x = current_x;
        *y = current_y;
        return;
    }
    *x = resolve_numeric_operand(operand, current_x);
    *y = resolve_numeric_operand(operand, current_y);
}

static bool numeric_arg_strict(RenderContext *state, struct arg arg, double current,
                               NumericDomain domain, double *value)
{
    NumericOperand operand;
    if (!parse_numeric_operand(state, arg, domain, true, &operand))
        return false;
    *value = resolve_numeric_operand(operand, current);
    return isfinite(*value);
}

static inline void push_arg(struct arg *args, int *nargs, char *start, char *end)
{
    if (*nargs <= MAX_VALID_NARGS) {
        rskip_spaces(&end, start);
        if (end > start) {
            args[*nargs] = (struct arg) {start, end};
            ++*nargs;
        }
    }
}

/* Padding updates are atomic: no side changes until every operand resolves.
 * Scalar tags preserve their relative-number behavior; tuples use L,R,T,B. */
static bool parse_box_padding(RenderContext *state, const BoxPadding *current, int axis,
                              char *name_end, char *tag_end,
                              struct arg *args, int nargs, BoxPadding *result)
{
    bool tuple = *name_end == '(';
    int first = axis == 2 ? 2 : 0;
    int count = axis ? 2 : 4;
    if (tuple) {
        if (nargs != count || tag_end <= name_end + 1 || tag_end[-1] != ')')
            return false;
        int commas = 0;
        for (char *p = name_end + 1; p < tag_end - 1; p++)
            commas += *p == ',';
        if (commas != count - 1)
            return false;
    } else if (nargs != 1) {
        return false;
    }
    NumericOperand scalar;
    if (!tuple && !parse_numeric_operand(state, args[0], NUM_NONNEGATIVE, true, &scalar))
        return false;
    *result = *current;
    double *sides[] = {&result->left, &result->right, &result->top, &result->bottom};
    for (int i = 0; i < count; i++) {
        double value;
        if (tuple) {
            if (!numeric_arg_strict(state, args[i], *sides[first + i], NUM_NONNEGATIVE, &value))
                return false;
        } else {
            value = resolve_numeric_operand(scalar, *sides[first + i]);
            if (!isfinite(value))
                return false;
        }
        *sides[first + i] = FFMAX(value, 0.0);
    }
    return true;
}

/**
 * \brief Check if starting part of (*p) matches sample.
 * If true, shift p to the first symbol after the matching part.
 */
static inline int mystrcmp(char **p, const char *sample)
{
    char *p2;
    for (p2 = *p; *sample != 0 && *p2 == *sample; p2++, sample++)
        ;
    if (*sample == 0) {
        *p = p2;
        return 1;
    }
    return 0;
}

/**
 * \brief Change current font, using setting from render_priv->state.
 */
void ass_update_font(RenderContext *state)
{
    unsigned val;
    ASS_FontDesc desc;

    desc.family = state->family;
    if (!desc.family.str)
        return;
    if (desc.family.len && desc.family.str[0] == '@') {
        desc.vertical = !state->native_vertical;
        desc.family.str++;
        desc.family.len--;
    } else {
        desc.vertical = 0;
    }

    val = state->bold;
    // 0 = normal, 1 = bold, >1 = exact weight
    if (val == 1 || val == -1)
        val = 700;               // bold
    else if (val <= 0)
        val = 400;               // normal
    desc.bold = val;

    val = state->italic;
    if (val == 1)
        val = 100;              // italic
    else if (val <= 0)
        val = 0;                // normal
    desc.italic = val;

    state->font = ass_font_new(state->renderer, &desc);
}

/**
 * \brief Convert double to int32_t without UB
 * on out-of-range values; match x86 behavior
 */
static inline int32_t dtoi32(double val)
{
    if (ass_isnan(val) || val <= INT32_MIN || val >= INT32_MAX + 1LL)
        return INT32_MIN;
    return val;
}

static double calc_anim(double new, double old, double pwr)
{
   return (1 - pwr) * old + new * pwr;
}

static int32_t parse_rnd_amplitude(struct arg arg, int32_t current, double pwr)
{
    skip_spaces(&arg.start);
    rskip_spaces(&arg.end, arg.start);
    if (arg.start >= arg.end)
        return 0;
    /* Resolve Mangetsu's explicit relative syntax in tag units, then animate
     * from the integer path state. Bare signs retain VSFilterMod semantics. */
    double destination = numeric_argtod(NULL, arg, current / 8.0, NUM_SIGNED) * 8;
    // CalcAnimation skips interpolation for a nearly identical destination.
    double value = fabs(destination - current) < 0.0001 ? destination :
        calc_anim(destination, current, pwr);
    return ass_rnd_truncate(value);
}

static void apply_curved_text_path(RenderContext *state, struct arg arg)
{
    if (state->curved_path_outline || arg.end <= arg.start)
        return;
    size_t length = arg.end - arg.start;
    if (length > CURVED_TEXT_MAX_PATH_BYTES)
        return;

    OutlineHashKey key = {0};
    key.type = OUTLINE_DRAWING;
    key.u.drawing.text = (ASS_StringView) {
        .str = arg.start,
        .len = arg.end - arg.start,
    };
    OutlineHashValue *outline = ass_cache_get(
        state->renderer->cache.outline_cache, &key, state->renderer);
    if (!outline || !outline->valid ||
            !ass_curved_outline_usable(&outline->outline[0]))
        return;
    state->curved_path_outline = outline;
}

static int32_t numeric_argtoi32(RenderContext *state, struct arg arg, double current, NumericDomain domain)
{
    char *ptr = arg.start;
    skip_spaces(&ptr);
    // Keep the common absolute path on the original integer parser alone.
    if (!ass_expr_candidate(ptr, arg.end, false) &&
            (ptr >= arg.end || (*ptr != '~' &&
            (domain == NUM_SIGNED || (*ptr != '+' && *ptr != '-')))))
        return argtoi32(arg);
    NumericOperand operand;
    if (!parse_numeric_operand(state, arg, domain, false, &operand))
        return dtoi32(current);
    // Preserve legacy integer tokenization (including numeric prefixes).
    return operand.relative || ass_expr_candidate(ptr, arg.end, false) ?
                              dtoi32(resolve_numeric_operand(operand, current)) :
                              argtoi32(arg);
}

static int32_t calc_anim_int32(uint32_t new, uint32_t old, double pwr)
{
    return dtoi32(calc_anim(new, old, pwr));
}

static void apply_motion(RenderContext *state, MotionState motion,
                         double pwr, bool allow_override)
{
    if (motion.type == MOTION_NONE || pwr <= 0)
        return;

    if (((state->evt_type & EVENT_POSITIONED) ||
            state->motion.type != MOTION_NONE) && !allow_override)
        return;

    MotionState *dst = &state->motion;
    MotionState old = *dst;

    dst->type = motion.type;
    dst->relative_x = motion.relative_x;
    dst->relative_y = motion.relative_y;
    dst->x1 = calc_anim(motion.x1, old.x1, pwr);
    dst->y1 = calc_anim(motion.y1, old.y1, pwr);
    dst->x2 = calc_anim(motion.x2, old.x2, pwr);
    dst->y2 = calc_anim(motion.y2, old.y2, pwr);
    dst->x3 = calc_anim(motion.x3, old.x3, pwr);
    dst->y3 = calc_anim(motion.y3, old.y3, pwr);
    dst->x4 = calc_anim(motion.x4, old.x4, pwr);
    dst->y4 = calc_anim(motion.y4, old.y4, pwr);
    dst->angle1 = calc_anim(motion.angle1, old.angle1, pwr);
    dst->angle2 = calc_anim(motion.angle2, old.angle2, pwr);
    dst->radius1 = calc_anim(motion.radius1, old.radius1, pwr);
    dst->radius2 = calc_anim(motion.radius2, old.radius2, pwr);
    dst->has_timing = motion.has_timing;
    dst->t1 = dtoi32(calc_anim(motion.t1, old.t1, pwr));
    dst->t2 = dtoi32(calc_anim(motion.t2, old.t2, pwr));

    if (!(state->evt_type & EVENT_POSITIONED)) {
        state->evt_type |= EVENT_POSITIONED;
        state->detect_collisions = 0;
    }
}

static void apply_jitter(RenderContext *state, JitterState jitter, double pwr)
{
    if (pwr <= 0)
        return;

    JitterState *dst = &state->jitter;

    if (!jitter.enabled) {
        if (pwr >= 1)
            *dst = ass_jitter_default_state();
        return;
    }

    dst->left = calc_anim(jitter.left, dst->left, pwr);
    dst->right = calc_anim(jitter.right, dst->right, pwr);
    dst->up = calc_anim(jitter.up, dst->up, pwr);
    dst->down = calc_anim(jitter.down, dst->down, pwr);
    dst->enabled = true;

    if (jitter.has_period) {
        dst->period = calc_anim(jitter.period, dst->period, pwr);
        dst->has_period = true;
    }

    if (jitter.has_seed && (pwr >= 1 || !dst->has_seed)) {
        dst->seed = jitter.seed;
        dst->has_seed = true;
    }
}

static double jitter_extent_from_arg(RenderContext *state, struct arg arg, double current)
{
    int32_t raw = numeric_argtoi32(state, arg, current / 8.0, NUM_NONNEGATIVE);
    int64_t extent = raw;
    if (extent < 0)
        extent = -extent;
    if (extent > INT32_MAX / 8)
        extent = INT32_MAX / 8;
    return (double) extent * 8.0;
}

static void normalize_motion_timing(MotionState *motion)
{
    if (motion->has_timing && motion->t1 > motion->t2) {
        int32_t tmp = motion->t2;
        motion->t2 = motion->t1;
        motion->t1 = tmp;
    }
}

/* Translate the already parsed position timeline, including absolute targets.
 * Relative targets stay deltas. This applies an ordinary operand to the current
 * animated position without evaluating (and then applying) the animation twice.
 * A mixed absolute axis replaces that axis throughout the preceding timeline.
 */
static void apply_relative_position(RenderContext *state,
                                    NumericOperand x, NumericOperand y)
{
    if (state->motion.type == MOTION_NONE) {
        state->motion = (MotionState) {
            .type = MOTION_POS, .relative_x = true, .relative_y = true,
        };
    }
    state->pos_offset.x = resolve_position_operand(x, state->pos_offset.x, POSITION_X);
    state->pos_offset.y = resolve_position_operand(y, state->pos_offset.y, POSITION_Y);
    state->pos_override_x |= !x.relative;
    state->pos_override_y |= !y.relative;
    for (int i = 0; i < state->n_pos_transforms; i++) {
        PosTransformState *tr = &state->pos_transforms[i];
        if (!x.relative || !tr->relative_x)
            tr->x = resolve_position_operand(x, tr->x, POSITION_X);
        if (!y.relative || !tr->relative_y)
            tr->y = resolve_position_operand(y, tr->y, POSITION_Y);
        tr->relative_x &= x.relative;
        tr->relative_y &= y.relative;
    }
    if ((state->motion.relative_x && !state->pos_override_x) ||
            (state->motion.relative_y && !state->pos_override_y))
        state->evt_type &= ~EVENT_POSITIONED;
    else
        state->evt_type |= EVENT_POSITIONED;
    state->detect_collisions = 0;
}

static bool append_pos_transform(RenderContext *state, NumericOperand x, NumericOperand y)
{
    if (!state->pos_transform_context)
        return false;

    int32_t t1 = state->pos_transform_t1;
    int32_t t2 = state->pos_transform_t2;
    double accel = state->pos_transform_accel;
    if (t2 <= t1)
        return false;
    if (!isfinite(x.value) || !isfinite(y.value) || !isfinite(accel) || accel <= 0.0)
        return false;

    if (state->n_pos_transforms >= state->max_pos_transforms) {
        int old_max = state->max_pos_transforms;
        if (old_max > INT_MAX / 2)
            return false;
        int new_max = old_max ? 2 * old_max : 8;
        if (new_max <= old_max ||
                !ASS_REALLOC_ARRAY(state->pos_transforms, new_max))
            return false;
        state->max_pos_transforms = new_max;
    }

    state->pos_transforms[state->n_pos_transforms++] = (PosTransformState) {
        .x = position_operand_to_screen(x, POSITION_X).value,
        .y = position_operand_to_screen(y, POSITION_Y).value,
        .relative_x = x.relative,
        .relative_y = y.relative,
        .accel = accel,
        .t1 = t1,
        .t2 = t2,
    };
    return true;
}
/**
 * \brief Calculate a weighted average of two colors
 * calculates c1*(1-a) + c2*a, but separately for each component except alpha
 */
static void change_color(uint32_t *var, uint32_t new, double pwr)
{
    uint32_t co = ass_bswap32(*var);
    uint32_t cn = ass_bswap32(new);

    uint32_t cc = (calc_anim_int32(cn & 0xff0000, co & 0xff0000, pwr) & 0xff0000) |
                  (calc_anim_int32(cn & 0x00ff00, co & 0x00ff00, pwr) & 0x00ff00) |
                  (calc_anim_int32(cn & 0x0000ff, co & 0x0000ff, pwr) & 0x0000ff);

    (*var) = (ass_bswap32(cc & 0xffffff)) | _a(*var);
}

// like change_color, but for alpha component only
static inline void change_alpha(uint32_t *var, int32_t new, double pwr)
{
    *var = (*var & 0xFFFFFF00) | (uint8_t)calc_anim_int32(new, _a(*var), pwr);
}

void ass_apply_fade(uint32_t *clr, int fade)
{
    // VSFilter compatibility: apply fade only when it's positive
    if (fade > 0)
        change_alpha(clr, mult_alpha(_a(*clr), fade), 1);
}

void ass_apply_fade_color(uint32_t *clr, FadeColorState fade_color)
{
    if (!fade_color.active || fade_color.amount <= 0)
        return;

    if (fade_color.amount >= 1) {
        *clr = (fade_color.color & 0xFFFFFF00u) | _a(*clr);
        return;
    }

    uint32_t out = *clr;
    change_color(&out, fade_color.color, fade_color.amount);
    *clr = out;
}

void ass_apply_fades(uint32_t *clr, int fade, FadeColorState fade_color)
{
    ass_apply_fade(clr, fade);
    ass_apply_fade_color(clr, fade_color);
}

static void disable_image_fill_layer(RenderContext *state, int layer)
{
    if (layer < 0 || layer > 3)
        return;
    state->image_fill.layer[layer].enabled = false;
    state->image_fill.layer[layer].path = (ASS_StringView) {NULL, 0};
    state->image_fill.layer[layer].xoffset = 0;
    state->image_fill.layer[layer].yoffset = 0;
}

static void replace_cycle_base_paint(RenderContext *state, int face,
                                     int border, double pwr);
static void replace_cycle_border_paint(RenderContext *state, int border,
                                       double pwr);

static inline bool ass_inline_isspace(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
           c == '\f' || c == '\v';
}

static inline void trim_arg_inline(struct arg *arg)
{
    while (arg->start < arg->end && ass_inline_isspace(*arg->start))
        arg->start++;
    while (arg->end > arg->start && ass_inline_isspace(arg->end[-1]))
        arg->end--;
}

static bool split_img_inline_args(struct arg raw, struct arg *path_arg,
                                  struct arg *x_arg, struct arg *y_arg)
{
    *path_arg = raw;
    x_arg->start = x_arg->end = NULL;
    y_arg->start = y_arg->end = NULL;
    trim_arg_inline(path_arg);
    if (path_arg->end <= path_arg->start)
        return false;

    char *start = path_arg->start;
    char *end = path_arg->end;

    if (*start == '"' || *start == '\'') {
        char quote = *start;
        char *q = start + 1;
        while (q < end && *q != quote)
            q++;
        if (q < end) {
            path_arg->start = start + 1;
            path_arg->end = q;
            trim_arg_inline(path_arg);

            char *rest = q + 1;
            while (rest < end && ass_inline_isspace(*rest))
                rest++;
            if (rest < end && *rest == ',') {
                rest++;
                char *mid = rest;
                while (mid < end && *mid != ',')
                    mid++;
                x_arg->start = rest;
                x_arg->end = mid;
                trim_arg_inline(x_arg);
                if (mid < end && *mid == ',') {
                    y_arg->start = mid + 1;
                    y_arg->end = end;
                    trim_arg_inline(y_arg);
                    return y_arg->end > y_arg->start;
                }
            }
            return false;
        }
    }

    char *comma = start;
    while (comma < end && *comma != ',')
        comma++;
    path_arg->start = start;
    path_arg->end = comma;
    trim_arg_inline(path_arg);

    if (comma < end && *comma == ',') {
        char *mid = comma + 1;
        while (mid < end && *mid != ',')
            mid++;
        x_arg->start = comma + 1;
        x_arg->end = mid;
        trim_arg_inline(x_arg);
        if (mid < end && *mid == ',') {
            y_arg->start = mid + 1;
            y_arg->end = end;
            trim_arg_inline(y_arg);
            return y_arg->end > y_arg->start;
        }
    }

    return false;
}

static void apply_img_tag(RenderContext *state, int layer,
                          const struct arg *args, int nargs, double pwr)
{
    if (layer < 0 || layer > 3 || nargs < 1)
        return;

    struct arg path_arg = args[0];
    struct arg x_arg = {NULL, NULL};
    struct arg y_arg = {NULL, NULL};
    bool have_offsets = false;

    if (nargs >= 3) {
        x_arg = args[1];
        y_arg = args[2];
        trim_arg_inline(&path_arg);
        trim_arg_inline(&x_arg);
        trim_arg_inline(&y_arg);
        if (path_arg.end - path_arg.start >= 2) {
            char first = path_arg.start[0];
            char last = path_arg.end[-1];
            if ((first == '"' && last == '"') || (first == '\'' && last == '\'')) {
                path_arg.start++;
                path_arg.end--;
            }
        }
        have_offsets = true;
    } else {
        have_offsets = split_img_inline_args(args[0], &path_arg, &x_arg, &y_arg);
    }

    if (path_arg.end > path_arg.start)
        state->renderer->track->has_rgba = 1;

    double old_x = state->image_fill.layer[layer].xoffset;
    double old_y = state->image_fill.layer[layer].yoffset;
    if (pwr >= 1.0 && path_arg.end > path_arg.start) {
        state->image_fill.layer[layer].enabled = true;
        state->image_fill.layer[layer].path.str = path_arg.start;
        state->image_fill.layer[layer].path.len = path_arg.end - path_arg.start;
        state->image_fill.layer[layer].xoffset = 0;
        state->image_fill.layer[layer].yoffset = 0;
        /* Preserve existing attached-image behavior, but replace positioned
         * paint on this target even when the host cannot resolve the image. */
        MangetsuGradientLayer *gradient = layer == 2 ?
            &state->mangetsu_gradient.border[0] :
            &state->mangetsu_gradient.layer[layer];
        if (layer == 0 || gradient->coordinate_mode ==
                MANGETSU_GRADIENT_POSITIONED_RECT)
            ass_mangetsu_gradient_layer_reset(gradient);
        replace_cycle_base_paint(state, layer, -1, pwr);
        state->needs_rgba = true;
    }

    if (have_offsets) {
        state->image_fill.layer[layer].xoffset =
            dtoi32(calc_anim(numeric_argtoi32(state, x_arg, old_x, NUM_SIGNED),
                             state->image_fill.layer[layer].xoffset, pwr));
        state->image_fill.layer[layer].yoffset =
            dtoi32(calc_anim(numeric_argtoi32(state, y_arg, old_y, NUM_SIGNED),
                             state->image_fill.layer[layer].yoffset, pwr));
    }
}

/**
 * \brief Calculate alpha value by piecewise linear function
 * Used for \fad, \fade implementation.
 */
static int
interpolate_alpha(long long now, int32_t t1, int32_t t2, int32_t t3,
                  int32_t t4, int a1, int a2, int a3)
{
    int a;
    double cf;

    if (now < t1) {
        a = a1;
    } else if (now < t2) {
        cf = ((double) (int32_t) ((uint32_t) now - t1)) /
                (int32_t) ((uint32_t) t2 - t1);
        a = a1 * (1 - cf) + a2 * cf;
    } else if (now < t3) {
        a = a2;
    } else if (now < t4) {
        cf = ((double) (int32_t) ((uint32_t) now - t3)) /
                (int32_t) ((uint32_t) t4 - t3);
        a = a2 * (1 - cf) + a3 * cf;
    } else {                    // now >= t4
        a = a3;
    }

    return a;
}

static double interpolate_fad_color_amount(long long now, int32_t t1,
                                           int32_t t2, int32_t t3,
                                           int32_t t4, bool *fade_in)
{
    if (now < t1) {
        *fade_in = true;
        return 1.0;
    } else if (now < t2) {
        double cf = ((double) (int32_t) ((uint32_t) now - t1)) /
                    (int32_t) ((uint32_t) t2 - t1);
        *fade_in = true;
        return 1.0 - cf;
    } else if (now < t3) {
        *fade_in = false;
        return 0.0;
    } else if (now < t4) {
        double cf = ((double) (int32_t) ((uint32_t) now - t3)) /
                    (int32_t) ((uint32_t) t4 - t3);
        *fade_in = false;
        return cf;
    } else {
        *fade_in = false;
        return 1.0;
    }
}

enum ClipType {
    CLIP_INVALID = 0,
    CLIP_RECTANGLE,
    CLIP_VECTOR,
};

typedef struct ClipParseResult {
    enum ClipType type;
    int32_t x0, y0, x1, y1;
    int scale;
    struct arg drawing;
    const char *reason;
} ClipParseResult;

#define MAX_CLIP_TOKENS 8

static int split_clip_args(char *start, char *end,
                           struct arg *tokens, bool *has_empty)
{
    int count = 0;
    *has_empty = false;

    if (!start || !end || start > end)
        return 0;

    for (char *cursor = start; cursor <= end;) {
        char *next = memchr(cursor, ',', end - cursor);
        char *tok_start = cursor;
        char *tok_end = next ? next : end;

        skip_spaces(&tok_start);
        rskip_spaces(&tok_end, tok_start);

        if (tok_end > tok_start) {
            if (count < MAX_CLIP_TOKENS)
                tokens[count] = (struct arg) { tok_start, tok_end };
        } else {
            *has_empty = true;
        }

        ++count;
        if (!next)
            break;
        cursor = next + 1;
    }

    return count;
}

static bool parse_clip_rectangle_coord(RenderContext *state, struct arg token,
                                       int idx, int32_t *value)
{
    const double current[] = {state->clip_x0, state->clip_y0,
                              state->clip_x1, state->clip_y1};
    double parsed;

    char *ptr = token.start;
    bool valid = (ptr < token.end && *ptr == '~') ||
            ass_expr_candidate(token.start, token.end, false) ?
        numeric_arg_strict(state, token, current[idx], NUM_SIGNED, &parsed) :
        mystrtod(&ptr, &parsed) && ptr == token.end;
    if (!valid) {
        ass_msg(state->renderer->library, MSGL_DBG2,
                "PARSE clip rectangle coord[%d] rejected: '%.*s'",
                idx, (int) (token.end - token.start), token.start);
        return false;
    }

    if (ass_isnan(parsed) || parsed < (double) INT32_MIN ||
            parsed > (double) INT32_MAX) {
        ass_msg(state->renderer->library, MSGL_DBG2,
                "PARSE clip rectangle coord[%d] rejected (range): %g",
                idx, parsed);
        return false;
    }

    // Decimal clip coordinates are converted by truncating toward zero.
    *value = (int32_t) parsed;
    return true;
}

static bool parse_clip_scale(RenderContext *state, struct arg token, int *scale)
{
    char *ptr = token.start;
    errno = 0;
    int32_t parsed;
    bool ok = mystrtoi32(&ptr, 10, &parsed);

    if (!ok || ptr != token.end || errno == ERANGE ||
            parsed < 1 || parsed > 31) {
        ass_msg(state->renderer->library, MSGL_DBG2,
                "PARSE clip vector scale rejected: '%.*s'",
                (int) (token.end - token.start), token.start);
        return false;
    }

    *scale = (int) parsed;
    return true;
}

static bool validate_clip_drawing_token(struct arg token)
{
    if (token.start >= token.end)
        return false;

    switch (*token.start) {
    case 'm':
    case 'n':
    case 'l':
    case 'b':
    case 's':
    case 'p':
    case 'c':
    case 'q':
    case 'a':
        return true;
    default:
        return false;
    }
}

static ClipParseResult parse_clip_tag(RenderContext *state, const char *tag_name,
                                      char *name_end, char *q, char *end)
{
    ClipParseResult result = {
        .type = CLIP_INVALID,
        .scale = 1,
        .reason = "invalid clip arguments",
    };

    if (name_end >= end || *name_end != '(') {
        result.reason = "missing parenthesized arguments";
        return result;
    }

    char *raw_start = name_end + 1;
    char *raw_end = q;
    if (raw_end > raw_start && raw_end[-1] == ')')
        --raw_end;
    if (raw_start > raw_end) {
        result.reason = "empty clip argument list";
        return result;
    }

    struct arg tokens[MAX_CLIP_TOKENS];
    for (int i = 0; i < MAX_CLIP_TOKENS; i++)
        tokens[i] = (struct arg) { NULL, NULL };

    bool has_empty = false;
    int count = split_clip_args(raw_start, raw_end, tokens, &has_empty);
    if (count <= 0 || has_empty) {
        result.reason = has_empty ? "empty clip argument token"
                                  : "missing clip arguments";
        return result;
    }

    if (count == 4) {
        if (!parse_clip_rectangle_coord(state, tokens[0], 0, &result.x0) ||
            !parse_clip_rectangle_coord(state, tokens[1], 1, &result.y0) ||
            !parse_clip_rectangle_coord(state, tokens[2], 2, &result.x1) ||
            !parse_clip_rectangle_coord(state, tokens[3], 3, &result.y1)) {
            result.reason = "invalid rectangle clip coordinate";
            return result;
        }
        result.type = CLIP_RECTANGLE;
        return result;
    }

    if (count == 1) {
        if (!validate_clip_drawing_token(tokens[0])) {
            result.reason = "invalid vector clip drawing data";
            return result;
        }
        result.type = CLIP_VECTOR;
        result.scale = 1;
        result.drawing = tokens[0];
        return result;
    }

    if (count == 2) {
        if (!parse_clip_scale(state, tokens[0], &result.scale)) {
            result.reason = "invalid vector clip scale";
            return result;
        }
        if (!validate_clip_drawing_token(tokens[1])) {
            result.reason = "invalid vector clip drawing data";
            return result;
        }
        result.type = CLIP_VECTOR;
        result.drawing = tokens[1];
        return result;
    }

    result.reason = "unsupported clip argument count";
    return result;
}

static void apply_clip_tag(RenderContext *state, const char *tag_name, bool inverse,
                           char *name_end, char *q, char *end, double pwr)
{
    ClipParseResult parsed = parse_clip_tag(state, tag_name, name_end, q, end);

    if (parsed.type == CLIP_RECTANGLE) {
        state->clip_rectangle_set = true;
        if (state->clip_transform_tags)
            state->clip_drawing_text = (ASS_StringView) {0};
        state->clip_x0 = state->clip_x0 * (1 - pwr) + parsed.x0 * pwr;
        state->clip_x1 = state->clip_x1 * (1 - pwr) + parsed.x1 * pwr;
        state->clip_y0 = state->clip_y0 * (1 - pwr) + parsed.y0 * pwr;
        state->clip_y1 = state->clip_y1 * (1 - pwr) + parsed.y1 * pwr;
        state->clip_mode = inverse ? 1 : 0;
        return;
    }

    if (parsed.type == CLIP_VECTOR) {
        if (state->clip_drawing_text.str && !state->clip_transform_tags) {
            return;
        }

        if (state->clip_transform_tags) {
            // Mangetsu transform events have one replaceable active shape.
            // Preserve ASS's first-vector-wins/composed clips otherwise.
            if (state->clip_rectangle_set) {
                state->clip_x0 = state->clip_y0 = 0;
                state->clip_x1 = state->renderer->track->PlayResX;
                state->clip_y1 = state->renderer->track->PlayResY;
                state->clip_mode = 0;
            }
            state->clip_rectangle_set = false;
        }

        state->clip_drawing_text.str = parsed.drawing.start;
        state->clip_drawing_text.len = parsed.drawing.end - parsed.drawing.start;
        state->clip_drawing_scale = parsed.scale;
        state->clip_drawing_mode = inverse ? 1 : 0;
        return;
    }

    ass_msg(state->renderer->library, MSGL_DBG2,
            "PARSE %s rejected: %s", tag_name, parsed.reason);
}

/* The new decimal spelling is always a complete, unsigned alpha byte.
 * Legacy hexadecimal callers keep their own range and tolerance contracts. */
static bool parse_decimal_alpha_arg(struct arg arg, uint32_t *out)
{
    trim_arg_inline(&arg);
    if (arg.start >= arg.end || *arg.start != '$')
        return false;
    char *ptr = arg.start + 1;
    uint32_t value = 0;
    bool have_digit = false;
    while (ptr < arg.end) {
        char *next = ptr;
        int digit = ass_unicode_decimal_value(ass_utf8_get_char(&next));
        if (next > arg.end || digit < 0 || value > (255u - digit) / 10)
            return false;
        value = value * 10 + digit;
        ptr = next;
        have_digit = true;
    }
    if (!have_digit)
        return false;
    *out = value;
    return true;
}

/* A cycle palette is a base color source, not an overlay. Paint-source tags
 * replace it only on their own layer; alpha and polka tags leave it intact. */
static void replace_cycle_base_paint(RenderContext *state, int face,
                                     int border, double pwr)
{
    if (pwr <= 0.0 || !state->pattern.has_cycle)
        return;
    if (border >= 0 && border < ASS_BORDER_LAYERS_MAX)
        state->pattern.cycle_border[border] = (CyclePaint) {0};
    else if (face >= 0 && face < 3)
        state->pattern.cycle_face[face] = (CyclePaint) {0};

    state->pattern.has_cycle = false;
    for (int i = 0; i < 3; i++)
        state->pattern.has_cycle |=
            state->pattern.cycle_face[i].palette != NULL;
    for (int i = 0; i < ASS_BORDER_LAYERS_MAX; i++)
        state->pattern.has_cycle |=
            state->pattern.cycle_border[i].palette != NULL;
}

static void replace_cycle_border_paint(RenderContext *state, int border,
                                       double pwr)
{
    replace_cycle_base_paint(state, border == 0 ? 2 : -1,
                             border == 0 ? -1 : border, pwr);
}

/* Standard ASS scalar parsing is intentionally tolerant and keeps the full
 * signed result of mystrtoi32. change_alpha truncates only AFTER animation
 * (libass PR #637); failed legacy conversions historically produce zero. */
static bool parse_alpha_tag(struct arg arg, uint32_t *out)
{
    char *str = arg.start;
    skip_spaces(&str);
    if (str < arg.end && *str == '$')
        return parse_decimal_alpha_arg(arg, out);

    str = arg.start;
    int32_t alpha = 0;
    while (*str == '&' || *str == 'H')
        ++str;
    mystrtoi32(&str, 16, &alpha);
    *out = alpha;
    return true;
}

static bool parse_named_ass_color_arg(struct arg arg, uint32_t *out)
{
    static const char *const white_names[] = { "white", "siro", "shiro" };
    static const char *const black_names[] = { "black", "kuro" };

    trim_arg_inline(&arg);
    if (arg.start == arg.end || *arg.start != '$')
        return false;
    arg.start++;
    for (int i = 0; i < (int) (sizeof(white_names) / sizeof(white_names[0])); i++) {
        size_t len = strlen(white_names[i]);
        if ((size_t) (arg.end - arg.start) == len &&
                !ass_strncasecmp(arg.start, white_names[i], len)) {
            *out = ass_bswap32(0xFFFFFF);
            return true;
        }
    }
    for (int i = 0; i < (int) (sizeof(black_names) / sizeof(black_names[0])); i++) {
        size_t len = strlen(black_names[i]);
        if ((size_t) (arg.end - arg.start) == len &&
                !ass_strncasecmp(arg.start, black_names[i], len)) {
            *out = 0;
            return true;
        }
    }
    return false;
}

static uint32_t parse_color_tag(struct arg arg)
{
    int32_t color = 0;
    uint32_t named_color;
    if (parse_named_ass_color_arg(arg, &named_color))
        return named_color;

    char *str = arg.start;

    while (*str == '&' || *str == 'H')
        ++str;

    mystrtoi32(&str, 16, &color);
    return ass_bswap32((uint32_t) color);
}

static bool parse_ass_color_arg(struct arg arg, uint32_t *out);
static bool parse_ass_alpha_arg(struct arg arg, uint32_t *out);

static bool parse_decoration_color_arg(struct arg arg, uint32_t *color)
{
    return parse_ass_color_arg(arg, color);
}

static bool parse_decoration_alpha_arg(struct arg arg, uint32_t *alpha)
{
    return parse_ass_alpha_arg(arg, alpha);
}

typedef struct {
    bool has_color;
    bool alpha_fade;
    uint32_t color;
} FadColorArg;

static bool split_fad_raw_args(char *start, char *end,
                               struct arg *args, int *nargs)
{
    *nargs = 0;
    char *arg_start = start;
    while (*nargs < 4) {
        char *arg_end = arg_start;
        while (arg_end < end && *arg_end != ',')
            arg_end++;
        args[*nargs] = (struct arg) { arg_start, arg_end };
        trim_arg_inline(&args[*nargs]);
        (*nargs)++;
        if (arg_end >= end)
            return true;
        arg_start = arg_end + 1;
    }

    return false;
}

static FadColorArg parse_fad_color_arg(struct arg arg)
{
    FadColorArg out = { .alpha_fade = true };
    trim_arg_inline(&arg);
    if (arg.start >= arg.end)
        return out;

    out.alpha_fade = false;
    if (arg.end - arg.start >= 2 &&
            arg.end[-2] == '+' &&
            (arg.end[-1] == 'a' || arg.end[-1] == 'A')) {
        out.alpha_fade = true;
        arg.end -= 2;
        trim_arg_inline(&arg);
    }

    if (parse_decoration_color_arg(arg, &out.color))
        out.has_color = true;
    else
        out.alpha_fade = true;
    return out;
}

static bool parse_extended_fad(char *start, char *end, int *fade_in,
                               int *fade_out, FadColorArg *start_color,
                               FadColorArg *end_color)
{
    struct arg raw[4];
    int raw_nargs = 0;
    if (!split_fad_raw_args(start, end, raw, &raw_nargs))
        return false;
    if (raw_nargs != 2 && raw_nargs != 4)
        return false;

    int32_t in, out;
    if (!parse_int32_arg_strict(raw[0], &in) ||
            !parse_int32_arg_strict(raw[1], &out))
        return false;

    *fade_in = in;
    *fade_out = out;
    *start_color = (FadColorArg) { .alpha_fade = true };
    *end_color = (FadColorArg) { .alpha_fade = true };
    if (raw_nargs == 4) {
        *start_color = parse_fad_color_arg(raw[2]);
        *end_color = parse_fad_color_arg(raw[3]);
    }
    return true;
}

typedef enum {
    BORDER_TAG_NONE,
    BORDER_TAG_IGNORE,
    BORDER_TAG_SIZE,
    BORDER_TAG_SIZE_X,
    BORDER_TAG_SIZE_Y,
    BORDER_TAG_BLUR,
    BORDER_TAG_BE,
    BORDER_TAG_COLOR,
    BORDER_TAG_SECONDARY_COLOR,
    BORDER_TAG_ALPHA,
    BORDER_TAG_COLOR_GRADIENT,
    BORDER_TAG_ALPHA_GRADIENT,
    BORDER_TAG_MANGETSU_GRADIENT,
    BORDER_TAG_POSITIONED_GRADIENT,
    BORDER_TAG_MANGETSU_ALPHA_GRADIENT,
    BORDER_TAG_BOX_SIZE,
    BORDER_TAG_BOX_COLOR,
    BORDER_TAG_BOX_ALPHA,
    BORDER_TAG_BOX_VCOLOR,
    BORDER_TAG_BOX_VALPHA,
    BORDER_TAG_BOX_GRADIENT,
    BORDER_TAG_BOX_ALPHA_GRADIENT,
} NumberedBorderTag;

static int read_decimal_digit(char **p, char *end)
{
    if (*p >= end)
        return -1;
    char *next = *p;
    int digit = ass_unicode_decimal_value(ass_utf8_get_char(&next));
    if (digit < 0 || next > end)
        return -1;
    *p = next;
    return digit;
}

static bool match_border_suffix(char *p, char *end, const char *suffix,
                                char **arg_start)
{
    char *q = p;
    while (*suffix && q < end && *q == *suffix) {
        q++;
        suffix++;
    }
    if (*suffix)
        return false;
    *arg_start = q;
    return true;
}

static NumberedBorderTag parse_numbered_border_tag(char *p, char *name_end,
                                                   int *layer,
                                                   struct arg *inline_arg)
{
    char *q = p;
    int digit = read_decimal_digit(&q, name_end);
    if (digit < 0)
        return BORDER_TAG_NONE;

    int raw_layer = digit;
    while ((digit = read_decimal_digit(&q, name_end)) >= 0) {
        if (raw_layer <= 100)
            raw_layer = raw_layer * 10 + digit;
    }

    if (q >= name_end || *q != 'b')
        return BORDER_TAG_NONE;

    NumberedBorderTag tag = BORDER_TAG_IGNORE;
    char *arg_start = q;
    if (match_border_suffix(q, name_end, "bbgrd", &arg_start))
        tag = BORDER_TAG_BOX_GRADIENT;
    else if (match_border_suffix(q, name_end, "bbga", &arg_start))
        tag = BORDER_TAG_BOX_ALPHA_GRADIENT;
    else if (match_border_suffix(q, name_end, "bbvc", &arg_start))
        tag = BORDER_TAG_BOX_VCOLOR;
    else if (match_border_suffix(q, name_end, "bbva", &arg_start))
        tag = BORDER_TAG_BOX_VALPHA;
    else if (match_border_suffix(q, name_end, "bbs", &arg_start))
        tag = BORDER_TAG_BOX_SIZE;
    else if (match_border_suffix(q, name_end, "bbc", &arg_start))
        tag = BORDER_TAG_BOX_COLOR;
    else if (match_border_suffix(q, name_end, "bba", &arg_start))
        tag = BORDER_TAG_BOX_ALPHA;
    else if (match_border_suffix(q, name_end, "bblur", &arg_start))
        tag = BORDER_TAG_BLUR;
    else if (match_border_suffix(q, name_end, "bbe", &arg_start))
        tag = BORDER_TAG_BE;
    else if (match_border_suffix(q, name_end, "bsc", &arg_start))
        tag = BORDER_TAG_SECONDARY_COLOR;
    else if (match_border_suffix(q, name_end, "bsx", &arg_start))
        tag = BORDER_TAG_SIZE_X;
    else if (match_border_suffix(q, name_end, "bsy", &arg_start))
        tag = BORDER_TAG_SIZE_Y;
    else if (match_border_suffix(q, name_end, "bs", &arg_start))
        tag = BORDER_TAG_SIZE;
    else if (match_border_suffix(q, name_end, "bpgrd", &arg_start))
        tag = arg_start == name_end ?
            BORDER_TAG_POSITIONED_GRADIENT : BORDER_TAG_IGNORE;
    else if (match_border_suffix(q, name_end, "bgrd", &arg_start))
        tag = BORDER_TAG_MANGETSU_GRADIENT;
    else if (match_border_suffix(q, name_end, "bga", &arg_start))
        tag = BORDER_TAG_MANGETSU_ALPHA_GRADIENT;
    else if (match_border_suffix(q, name_end, "bvc", &arg_start))
        tag = BORDER_TAG_COLOR_GRADIENT;
    else if (match_border_suffix(q, name_end, "bva", &arg_start))
        tag = BORDER_TAG_ALPHA_GRADIENT;
    else if (match_border_suffix(q, name_end, "bc", &arg_start))
        tag = BORDER_TAG_COLOR;
    else if (match_border_suffix(q, name_end, "ba", &arg_start))
        tag = BORDER_TAG_ALPHA;

    if (tag == BORDER_TAG_IGNORE || raw_layer < 1 ||
            raw_layer > ASS_BORDER_LAYERS_MAX)
        return BORDER_TAG_IGNORE;

    *layer = raw_layer - 1;
    inline_arg->start = arg_start;
    inline_arg->end = name_end;
    rskip_spaces(&inline_arg->end, inline_arg->start);
    return tag;
}

static bool tag_name_matches(char *p, char *name_end, const char *name)
{
    size_t len = strlen(name);
    if (len > (size_t) (name_end - p) || strncmp(p, name, len))
        return false;
    if (p + len < name_end && isalpha((unsigned char) p[len]) &&
            strcmp(name, "fn"))
        return false;
    return true;
}

/* Load-time compiled sparse patches. Offsets come only from this internal
 * allowlist, never from subtitle input. No strings, pointers or complete
 * rendering states survive compilation. RGB and alpha remain independent. */
typedef struct {
    size_t offset, size;
    uint32_t mask;
    unsigned char value[sizeof(GradientValues)];
} StyleExtensionValue;

/* Canonical paint domains: fill 0..4 (2 is border 1), extra borders
 * 6..14, box borders 15..24, waiting outline 25, global alpha 26. */
typedef struct {
    int target;
    bool alpha, vector;
    union {
        GradientValues corners;
        MangetsuGradientLayer gradient;
    } value;
} StylePaintDefault;

static void apply_style_paint(RenderContext *state, const StylePaintDefault *paint);
static bool restore_style_paint(RenderContext *state, int target, bool alpha);
static void style_paint_slots(RenderContext *state, int target, bool alpha,
                              GradientValues **vector, MangetsuGradientLayer **rich);
static int style_border_target(int layer) { return layer ? STYLE_PAINT_BORDER + layer : 2; }

/* Zero storage is inheritance, including after \r. A sharp wipe has its
 * own value so a specific setting can override a nonzero global width. */
enum { GRADIENT_SLIDE_SHARP = -1, GRADIENT_SLIDE_OFF = -2 };

static double gradient_slide_width(const RenderContext *state, int target, bool alpha)
{
    double value = state->gradient_slide.target[target][alpha];
    if (!value)
        value = state->gradient_slide.global;
    if (value == GRADIENT_SLIDE_SHARP)
        return 0;
    return value > 0 ? value : -1;
}

static double *gradient_slide_tag(RenderContext *state, char *p, char *end, char **arg)
{
    if (end - p < 3)
        return NULL;
    char *name = p;
    int channel = 0;
    if (*name >= '0' && *name <= '9') {
        channel = *name++ - '0';
    } else if ((unsigned char) *name >= 0x80) {
        int digit = read_decimal_digit(&name, end);
        if (digit < 0)
            return NULL;
        channel = digit;
    }
    if (!channel && name != p)
        return NULL;
    if (channel == 1 && name < end && *name == '0') {
        channel = 10;
        name++;
    }
    if (end - name < 3)
        return NULL;
    /* Reject ordinary border, position, scale, and shadow tags before
     * scanning a name or looking through the slide aliases. */
    switch (*name) {
    case 'b':
        if (name[1] != 'b' && name[1] != 'g' && name[1] != 'p' && name[1] != 'v')
            return NULL;
        break;
    case 'g':
    case 'p':
        if (name[1] != ('g' == *name ? 'r' : 'g'))
            return NULL;
        break;
    case 's':
        if (channel != 3 || (name[1] != 'g' && name[1] != 'v'))
            return NULL;
        break;
    case 'v':
        break;
    default:
        return NULL;
    }
    // Most override tags have no slide suffix. Restrict the table lookup to
    // the name (before a numeric argument, whitespace or "off").
    char *suffix = name + 2;
    while (suffix < end && *suffix >= 'a' && *suffix <= 'z' && *suffix != 's')
        suffix++;
    if (suffix == end || *suffix != 's')
        return NULL;
    if (!channel && end - name >= 5 && !memcmp(name, "grdsd", 5)) {
        *arg = name + 5;
        return &state->gradient_slide.direction.angle;
    }

    static const struct {
        const char *name;
        int first, last, target;
        bool alpha;
    } tags[] = {
        {"pgrdalphas", 0, 0, STYLE_PAINT_GLOBAL, true},
        {"sgrds", 3, 3, STYLE_PAINT_WAITING, false},
        {"svcs", 3, 3, STYLE_PAINT_WAITING, false},
        {"bbgrds", 0, 10, STYLE_PAINT_BOX, false},
        {"bbgas", 0, 10, STYLE_PAINT_BOX, true},
        {"bbvcs", 0, 10, STYLE_PAINT_BOX, false},
        {"bbvas", 0, 10, STYLE_PAINT_BOX, true},
        {"bpgrds", 1, 10, STYLE_PAINT_BORDER, false},
        {"bgrds", 1, 10, STYLE_PAINT_BORDER, false},
        {"bgas", 1, 10, STYLE_PAINT_BORDER, true},
        {"bvcs", 1, 10, STYLE_PAINT_BORDER, false},
        {"bvas", 1, 10, STYLE_PAINT_BORDER, true},
        {"pgrds", 0, 5, 0, false},
        {"grds", 0, 5, 0, false},
        {"gras", 1, 5, 0, true},
        {"vcs", 0, 4, 0, false},
        {"vas", 0, 4, 0, true},
    };
    for (size_t i = 0; i < sizeof(tags) / sizeof(*tags); i++) {
        if (channel < tags[i].first || channel > tags[i].last ||
                strlen(tags[i].name) != (size_t) (suffix + 1 - name) ||
                memcmp(name, tags[i].name, suffix + 1 - name))
            continue;
        int layer = channel > 0 ? channel - 1 : 0;
        int target = tags[i].target;
        if (target == STYLE_PAINT_BORDER)
            target = style_border_target(layer);
        else if (target < STYLE_PAINT_WAITING)
            target += layer;
        *arg = suffix + 1;
        return !channel && name[0] == 'g' ? &state->gradient_slide.global :
               &state->gradient_slide.target[target][tags[i].alpha];
    }
    return NULL;
}

struct ass_style_extension {
    int n_values;
    ASS_FuriganaStyle furigana;
    ASS_DVector legacy_furi_pos;
    bool has_legacy_furi_pos;
    ASS_StyleLayout layout;
    int n_paints;
    StylePaintDefault *paints;
    struct StyleSlideExpression *slide_expressions;
    int n_slide_expressions;
    DecorationSpec *decorations;
    StyleExtensionValue values[];
};

typedef struct StyleSlideExpression {
    size_t offset;
    ASS_Expression expression;
    uint8_t decoration; // 0 = slide width, 1 = underline, 2 = strikeout
    uint8_t property;
    bool percent;
} StyleSlideExpression;

#define EXT_VALUE(field, bits) {offsetof(RenderContext, field), \
    sizeof(((RenderContext *) 0)->field), bits, {0}}
#define EXT_FIELD(field) EXT_VALUE(field, 0)
#define EXT_RGB(field) EXT_VALUE(field, 0xFFFFFF00u)
#define EXT_ALPHA(field) EXT_VALUE(field, 0xFFu)
#define EXT_BORDER(field) \
    EXT_FIELD(field.enabled), EXT_FIELD(field.has_color), \
    EXT_FIELD(field.has_alpha), EXT_FIELD(field.has_blur), \
    EXT_FIELD(field.has_be), EXT_FIELD(field.size_x), EXT_FIELD(field.size_y), \
    EXT_FIELD(field.blur), EXT_FIELD(field.be), \
    EXT_RGB(field.color), EXT_ALPHA(field.color), EXT_FIELD(field.gradient)
#define EXT_LAYER(n) EXT_BORDER(border_layers[n]), EXT_BORDER(box_border_layers[n])
#define EXT_SECONDARY(n) EXT_VALUE(secondary_border.set, 1u << (n)), \
    EXT_RGB(secondary_border.color[n])
#define EXT_SLIDE(n) EXT_FIELD(gradient_slide.target[n][0]), \
    EXT_FIELD(gradient_slide.target[n][1])
static const StyleExtensionValue extension_fields[] = {
    EXT_FIELD(fshp), EXT_FIELD(ortho),
    EXT_FIELD(decoration_extension),
    EXT_FIELD(furi_enabled), EXT_FIELD(furi_scale_x), EXT_FIELD(furi_scale_y),
    EXT_FIELD(furi_hspacing), EXT_FIELD(furi_style), EXT_FIELD(furi_margin_x),
    EXT_FIELD(furi_margin_y), EXT_FIELD(furi_auto_placement),
    EXT_FIELD(furi_place_auto),
    EXT_FIELD(furi_change_pos), EXT_FIELD(bs4_box_mode),
    EXT_FIELD(box_padding.left), EXT_FIELD(box_padding.right),
    EXT_FIELD(box_padding.top), EXT_FIELD(box_padding.bottom), EXT_FIELD(box_corner_radius),
    EXT_FIELD(border_x), EXT_FIELD(border_y),
    EXT_LAYER(0), EXT_LAYER(1), EXT_LAYER(2), EXT_LAYER(3), EXT_LAYER(4),
    EXT_LAYER(5), EXT_LAYER(6), EXT_LAYER(7), EXT_LAYER(8), EXT_LAYER(9),
    EXT_RGB(c[2]), EXT_ALPHA(c[2]), EXT_FIELD(gradient.layer[2]),
    EXT_SECONDARY(0), EXT_SECONDARY(1), EXT_SECONDARY(2), EXT_SECONDARY(3),
    EXT_SECONDARY(4), EXT_SECONDARY(5), EXT_SECONDARY(6), EXT_SECONDARY(7),
    EXT_SECONDARY(8), EXT_SECONDARY(9),
    EXT_FIELD(secondary_outline.type), EXT_RGB(secondary_outline.color),
    EXT_FIELD(gradient_slide.global),
    EXT_FIELD(gradient_slide.direction),
    EXT_SLIDE(0), EXT_SLIDE(1), EXT_SLIDE(2), EXT_SLIDE(3), EXT_SLIDE(4),
    EXT_SLIDE(6), EXT_SLIDE(7), EXT_SLIDE(8), EXT_SLIDE(9), EXT_SLIDE(10),
    EXT_SLIDE(11), EXT_SLIDE(12), EXT_SLIDE(13), EXT_SLIDE(14), EXT_SLIDE(15),
    EXT_SLIDE(16), EXT_SLIDE(17), EXT_SLIDE(18), EXT_SLIDE(19), EXT_SLIDE(20),
    EXT_SLIDE(21), EXT_SLIDE(22), EXT_SLIDE(23), EXT_SLIDE(24),
    EXT_FIELD(gradient_slide.target[STYLE_PAINT_WAITING][0]),
    EXT_FIELD(gradient_slide.target[STYLE_PAINT_GLOBAL][1]),
};
#undef EXT_SLIDE
#undef EXT_SECONDARY
#undef EXT_LAYER
#undef EXT_BORDER
#undef EXT_ALPHA
#undef EXT_RGB
#undef EXT_FIELD
#undef EXT_VALUE

#define EXTENSION_FIELDS (sizeof(extension_fields) / sizeof(extension_fields[0]))
struct ass_style_extension_builder {
    bool selected[EXTENSION_FIELDS];
    unsigned layout_fields;
    int n_paints;
    StylePaintDefault paints[2 * STYLE_PAINT_TARGETS];
    int n_slide_expressions;
    StyleSlideExpression slide_expressions[1 + 2 * STYLE_PAINT_TARGETS + 2 * DEC_NUMBERS];
};

static void select_extension_field(RenderContext *state, size_t offset,
                                    uint32_t mask)
{
    static const struct {size_t offset; unsigned flag;} layout_fields[] = {
        {offsetof(RenderContext, wrap_style), STYLE_LAYOUT_WRAP},
        {offsetof(RenderContext, native_vertical), STYLE_LAYOUT_VERTICAL},
        {offsetof(RenderContext, vertical_profile), STYLE_LAYOUT_PROFILE},
        {offsetof(RenderContext, vertical_direction), STYLE_LAYOUT_DIRECTION},
        {offsetof(RenderContext, vertical_spacing), STYLE_LAYOUT_SPACING},
        {offsetof(RenderContext, vertical_column_spacing), STYLE_LAYOUT_COLUMNS},
        {offsetof(RenderContext, inherited_line_alignment), STYLE_LAYOUT_LINE_ALIGNMENT},
    };
    for (size_t i = 0; i < sizeof(layout_fields) / sizeof(*layout_fields); i++)
        if (offset == layout_fields[i].offset) {
            state->style_extension_parse->layout_fields |= layout_fields[i].flag;
            return;
        }
    for (size_t i = 0; i < EXTENSION_FIELDS; i++)
        if (extension_fields[i].offset == offset && extension_fields[i].mask == mask)
            state->style_extension_parse->selected[i] = true;
}

static void apply_gradient_slide_setting(RenderContext *state, double *setting,
                                         struct arg arg)
{
    trim_arg_inline(&arg);
    struct ass_style_extension_builder *builder = state->style_extension_parse;
    size_t offset = (unsigned char *) setting - (unsigned char *) state;
    int slot = 0;
    if (builder) {
        while (slot < builder->n_slide_expressions &&
                builder->slide_expressions[slot].offset != offset)
            slot++;
        if (ass_expr_candidate(arg.start, arg.end, false)) {
            ASS_Expression expr;
            if (ass_expr_compile(arg.start, arg.end, false, &expr)) {
                builder->slide_expressions[slot] = (StyleSlideExpression) {offset, expr};
                if (slot == builder->n_slide_expressions)
                    builder->n_slide_expressions++;
            }
            return;
        }
    }
    double value;
    if (arg.start == arg.end)
        value = 0;
    else if (arg.end - arg.start == 3 && !memcmp(arg.start, "off", 3))
        value = GRADIENT_SLIDE_OFF;
    else {
        if (!expression_number(state, arg, &value) || value < 0)
            return;
        if (!value)
            value = GRADIENT_SLIDE_SHARP;
    }
    *setting = value;
    if (builder) {
        if (slot < builder->n_slide_expressions)
            builder->slide_expressions[slot] =
                builder->slide_expressions[--builder->n_slide_expressions];
        select_extension_field(state, offset, 0);
    }
}

static GradientDirectionMode gradient_direction_keyword(struct arg arg)
{
    if (arg.end - arg.start == 3) {
        if (!memcmp(arg.start, "iso", 3))
            return GRADIENT_DIRECTION_INSIDE_OUT;
        if (!memcmp(arg.start, "osi", 3))
            return GRADIENT_DIRECTION_OUTSIDE_IN;
    }
    return GRADIENT_DIRECTION_ANGLE;
}

static bool border_paint_target(int target)
{
    return target == 2 || (target >= STYLE_PAINT_BORDER && target < STYLE_PAINT_GLOBAL);
}

static void apply_gradient_slide_direction(RenderContext *state, struct arg arg)
{
    trim_arg_inline(&arg);
    GradientSlideDirection direction = state->default_slide_direction;
    if (arg.start != arg.end) {
        GradientDirectionMode mode = gradient_direction_keyword(arg);
        if (mode != GRADIENT_DIRECTION_ANGLE) {
            /* Preserve the numeric override for non-border channels. */
            direction = state->gradient_slide.direction;
            direction.mode = mode;
        } else {
            double angle;
            if (!parse_double_arg_strict(arg, &angle))
                return;
            angle = fmod(angle, 360);
            if (angle < 0)
                angle += 360;
            direction = (GradientSlideDirection) {
                .angle = angle > 0 && angle < 360 ? angle : 0, .set = true,
            };
        }
    }
    state->gradient_slide.direction = direction;
    if (state->style_extension_parse)
        select_extension_field(state, offsetof(RenderContext, gradient_slide.direction), 0);
}

static bool style_geometry_slide(const struct ass_style_extension *patch)
{
    if (patch)
        for (int i = 0; i < patch->n_slide_expressions; i++)
            if (patch->slide_expressions[i].expression.geometry)
                return true;
    return false;
}

bool ass_style_has_expression_geometry(const ASS_Track *track, int sid)
{
    const struct parser_priv *parser = track->parser_priv;
    return parser && sid >= 0 && sid < parser->n_style_extensions &&
           style_geometry_slide(parser->style_extensions[sid]);
}

static void apply_extension_values(RenderContext *state,
                                    const struct ass_style_extension *patch)
{
    if (!patch)
        return;
    for (int i = 0; i < patch->n_values; i++) {
        const StyleExtensionValue *v = &patch->values[i];
        unsigned char *dst = (unsigned char *) state + v->offset;
        if (v->mask) {
            uint32_t old, value;
            memcpy(&old, dst, sizeof(old));
            memcpy(&value, v->value, sizeof(value));
            value = (old & ~v->mask) | (value & v->mask);
            memcpy(dst, &value, sizeof(value));
        } else {
            memcpy(dst, v->value, v->size);
        }
    }
    state->furi_defaults = &patch->furigana;
    state->furi_margin_set = patch->furigana.margin_set;
    if (patch->has_legacy_furi_pos) {
        state->furi_offset_x = patch->legacy_furi_pos.x;
        state->furi_offset_y = patch->legacy_furi_pos.y;
        state->furi_offset_mode = FURI_OFFSET_LEGACY;
    }
    state->extension_defaults = patch;
    if (patch->decorations)
        memcpy(state->advanced_decoration, patch->decorations, sizeof(state->advanced_decoration));
    if (state->event && !state->expression_baseline) {
        for (int i = 0; i < patch->n_slide_expressions; i++) {
            const StyleSlideExpression *slide = &patch->slide_expressions[i];
            double value;
            if (!ass_expr_eval(&slide->expression, state->event->Duration,
                               &state->expression_bounds, &value) || fabs(value) > 1000000)
                continue;
            if (slide->decoration) {
                int property = slide->property;
                if (value < 0 && property != DEC_OFFSET && property != DEC_LEFT &&
                        property != DEC_RIGHT && property != DEC_SHADOW)
                    continue;
                DecorationSpec *spec = &state->advanced_decoration[slide->decoration - 1];
                spec->fields |= 1u << property;
                spec->numbers[property] = slide->percent ?
                    (DecorationNumber) {0, value / 100} : (DecorationNumber) {value, 0};
            } else if (value >= 0) {
                double *setting = (double *) ((unsigned char *) state + slide->offset);
                *setting = value ? value : GRADIENT_SLIDE_SHARP;
            }
        }
    }
    for (int i = 0; i < patch->n_paints; i++)
        apply_style_paint(state, &patch->paints[i]);
}

void ass_apply_style_extension(RenderContext *state, int sid)
{
    struct parser_priv *parser = state->renderer->track->parser_priv;
    if (parser && sid >= 0 && sid < parser->n_style_extensions)
        apply_extension_values(state, parser->style_extensions[sid]);
}

static void apply_style_layout(RenderContext *state, const ASS_StyleLayout *layout)
{
    if (layout->fields & STYLE_LAYOUT_WRAP) state->wrap_style = layout->wrap;
    if (layout->fields & STYLE_LAYOUT_VERTICAL) state->native_vertical = layout->vertical;
    if (layout->fields & STYLE_LAYOUT_PROFILE) state->vertical_profile = layout->profile;
    if (layout->fields & STYLE_LAYOUT_DIRECTION) state->vertical_direction = layout->direction;
    if (layout->fields & STYLE_LAYOUT_SPACING) state->vertical_spacing = layout->spacing;
    if (layout->fields & STYLE_LAYOUT_COLUMNS) state->vertical_column_spacing = layout->columns;
    if (layout->fields & STYLE_LAYOUT_LINE_ALIGNMENT)
        state->inherited_line_alignment = layout->line_alignment;
}

void ass_apply_style_layout(RenderContext *state, int sid)
{
    struct parser_priv *parser = state->renderer->track->parser_priv;
    if (parser && sid >= 0 && sid < parser->n_style_extensions &&
            parser->style_extensions[sid])
        apply_style_layout(state, &parser->style_extensions[sid]->layout);
}

void ass_free_style_extension(ASS_Track *track, int sid)
{
    struct parser_priv *parser = track->parser_priv;
    if (parser && sid >= 0 && sid < parser->n_style_extensions) {
        if (parser->style_extensions[sid]) {
            free(parser->style_extensions[sid]->paints);
            free(parser->style_extensions[sid]->slide_expressions);
            free(parser->style_extensions[sid]->decorations);
        }
        free(parser->style_extensions[sid]);
        parser->style_extensions[sid] = NULL;
    }
}

int ass_parse_style_extension(ASS_Track *track, int sid, char *text)
{
    struct parser_priv *parser = track->parser_priv;
    if (sid < 0 || sid >= track->n_styles || !parser || !text)
        return -1;
    if (parser->n_style_extensions < track->n_styles) {
        int old_size = parser->n_style_extensions;
        if (!ASS_REALLOC_ARRAY(parser->style_extensions, track->n_styles))
            return -1;
        memset(parser->style_extensions + old_size, 0,
               (track->n_styles - old_size) * sizeof(*parser->style_extensions));
        parser->n_style_extensions = track->n_styles;
    }

    // Admitted tags never access fonts, caches, time, frame geometry or events.
    ASS_Renderer *renderer = calloc(1, sizeof(*renderer));
    RenderContext *state = renderer ? &renderer->state : NULL;
    struct ass_style_extension *patch = malloc(sizeof(*patch) +
                            EXTENSION_FIELDS * sizeof(*patch->values));
    if (!state || !patch) {
        free(renderer);
        free(patch);
        return -1;
    }
    ASS_Style *style = &track->styles[sid];
    renderer->library = track->library;
    renderer->track = track;
    state->renderer = renderer;
    state->style = style;
    state->c[0] = style->PrimaryColour;
    state->c[1] = style->SecondaryColour;
    state->c[2] = style->OutlineColour;
    state->c[3] = style->BackColour;
    ass_gradient_state_reset(&state->gradient, state->c);
    state->border_style = style->BorderStyle;
    state->blur_x = state->blur_y = style->Blur;
    state->wrap_style = track->WrapStyle;
    ass_init_style_extension_state(state, style);

    unsigned char native[EXTENSION_FIELDS][sizeof(GradientValues)];
    for (size_t i = 0; i < EXTENSION_FIELDS; i++) {
        const StyleExtensionValue *v = &extension_fields[i];
        memcpy(native[i], (unsigned char *) state + v->offset, v->size);
    }
    struct ass_style_extension_builder builder = {0};
    struct ass_style_extension *old = parser->style_extensions[sid];
    state->style_extension_parse = &builder;
    if (old) {
        builder.n_paints = old->n_paints;
        if (old->n_paints)
            memcpy(builder.paints, old->paints, old->n_paints * sizeof(*old->paints));
        builder.n_slide_expressions = old->n_slide_expressions;
        if (old->n_slide_expressions)
            memcpy(builder.slide_expressions, old->slide_expressions,
                   old->n_slide_expressions * sizeof(*old->slide_expressions));
    }
    apply_extension_values(state, old);
    if (old) {
        apply_style_layout(state, &old->layout);
        builder.layout_fields = old->layout.fields;
    }
    state->initial_wrap_style = state->wrap_style;
    if (old)
        for (int j = 0; j < old->n_values; j++)
            for (size_t i = 0; i < EXTENSION_FIELDS; i++)
                if (old->values[j].offset == extension_fields[i].offset &&
                        old->values[j].mask == extension_fields[i].mask)
                    builder.selected[i] = true;
    memcpy(state->default_style.c, state->c, sizeof(state->c));
    memcpy(state->default_style.border_layers, state->border_layers,
           sizeof(state->border_layers));
    state->default_style.gradient = state->gradient;
    state->default_style.fshp = state->fshp;
    state->default_style.ortho = state->ortho;
    copy_karaoke_border_colors(&state->default_style.secondary_border,
                               &state->secondary_border);
    state->style_extension_parse = &builder;
    state->colorcode_parse = true; // suppress column-default bookkeeping
    for (char *p = text; *p;) {
        if (*p == '{') {
            char *end = strchr(p + 1, '}');
            if (!end) {
                ass_msg(track->library, MSGL_WARN, "Unclosed mangetsu-style block");
                break;
            }
            ass_parse_override_block(state, p + 1, end);
            p = end + 1;
        } else {
            p++;
        }
    }
    // Solids remain fallback assignments; they cannot erase a selected source.
    for (int i = 0; i < builder.n_paints; i++)
        apply_style_paint(state, &builder.paints[i]);
    patch->n_paints = builder.n_paints;
    patch->paints = builder.n_paints ? malloc(builder.n_paints * sizeof(*patch->paints)) : NULL;
    if (builder.n_paints && !patch->paints) {
        ass_free_override_buffers(state);
        free(renderer); free(patch);
        return -1;
    }
    if (builder.n_paints)
        memcpy(patch->paints, builder.paints, builder.n_paints * sizeof(*patch->paints));
    patch->n_slide_expressions = builder.n_slide_expressions;
    size_t slide_bytes = builder.n_slide_expressions * sizeof(*patch->slide_expressions);
    patch->slide_expressions = slide_bytes ? malloc(slide_bytes) : NULL;
    if (slide_bytes && !patch->slide_expressions) {
        ass_free_override_buffers(state);
        free(patch->paints);
        free(renderer);
        free(patch);
        return -1;
    }
    if (slide_bytes)
        memcpy(patch->slide_expressions, builder.slide_expressions, slide_bytes);
    patch->decorations = NULL;
    const DecorationSpec *deco = state->advanced_decoration;
    if (deco[0].fields || deco[1].fields || deco[0].layer || deco[1].layer ||
            deco[0].separate || deco[1].separate ||
            deco[0].gradient.active || deco[1].gradient.active) {
        patch->decorations = malloc(sizeof(state->advanced_decoration));
        if (!patch->decorations) {
            ass_free_override_buffers(state);
            free(patch->slide_expressions);
            free(patch->paints);
            free(renderer);
            free(patch);
            return -1;
        }
        memcpy(patch->decorations, deco, sizeof(state->advanced_decoration));
    }
    for (int i = 0; i < builder.n_slide_expressions; i++)
        parser->has_geometry_style_expressions |= builder.slide_expressions[i].expression.geometry;
    parser->style_extension_revision++;
    patch->n_values = 0;
    for (size_t i = 0; i < EXTENSION_FIELDS; i++) {
        StyleExtensionValue v = extension_fields[i];
        memcpy(v.value, (unsigned char *) state + v.offset, v.size);
        bool changed;
        if (v.mask) {
            uint32_t a, b;
            memcpy(&a, native[i], sizeof(a));
            memcpy(&b, v.value, sizeof(b));
            changed = (a & v.mask) != (b & v.mask);
        } else {
            changed = memcmp(native[i], v.value, v.size) != 0;
        }
        if (changed || builder.selected[i])
            patch->values[patch->n_values++] = v;
    }
    patch->furigana = (ASS_FuriganaStyle) {
        .enabled = state->furi_enabled,
        .scale_x = state->furi_scale_x, .scale_y = state->furi_scale_y,
        .hspacing = state->furi_hspacing, .style = state->furi_style,
        .margin_x = state->furi_margin_x, .margin_y = state->furi_margin_y,
        .margin_set = state->furi_margin_set,
        .auto_placement = state->furi_auto_placement,
        .place_auto = state->furi_place_auto, .change_pos = state->furi_change_pos,
    };
    patch->has_legacy_furi_pos = !state->furi_margin_set &&
        state->furi_offset_mode == FURI_OFFSET_LEGACY;
    if (patch->has_legacy_furi_pos)
        patch->legacy_furi_pos = (ASS_DVector) {state->furi_offset_x, state->furi_offset_y};
    patch->layout = (ASS_StyleLayout) {
        .fields = builder.layout_fields, .wrap = state->wrap_style,
        .vertical = state->native_vertical, .profile = state->vertical_profile,
        .direction = state->vertical_direction, .spacing = state->vertical_spacing,
        .columns = state->vertical_column_spacing,
        .line_alignment = state->inherited_line_alignment,
    };
    ass_free_override_buffers(state);
    free(renderer);
    // Shrinking is optional; failed realloc leaves the valid patch intact.
    void *small = realloc(patch, sizeof(*patch) +
                               patch->n_values * sizeof(*patch->values));
    if (small)
        patch = small;
    parser->style_extensions[sid] = patch;
    if (old) {
        free(old->paints);
        free(old->slide_expressions);
        free(old->decorations);
    }
    free(old);
    return 0;
}

static bool colorcode_tag_allowed(char *p, char *name_end)
{
    static const char *const allowed[] = {
        "bord", "xbord", "ybord",
        "shad", "xshad", "yshad",
        "blur", "be",
        "alpha", "1a", "2a", "3a", "4a", "5a",
        "fn", "fs",
        "1c", "2c", "3c", "4c", "5c", "c",
        "1grd", "2grd", "3grd", "4grd", "5grd",
        "1gra", "2gra", "3gra", "4gra", "5gra",
        "vc", "1vc", "2vc", "3vc", "4vc",
        "va", "1va", "2va", "3va", "4va",
        "pgrd", "1pgrd", "2pgrd", "3pgrd", "4pgrd", "5pgrd",
        "b", "i", "u", "s",
    };

    for (int i = 0; i < (int) (sizeof(allowed) / sizeof(allowed[0])); i++)
        if (tag_name_matches(p, name_end, allowed[i]))
            return true;
    return false;
}

static bool colorcode_numbered_border_tag_allowed(NumberedBorderTag tag)
{
    switch (tag) {
    case BORDER_TAG_SIZE:
    case BORDER_TAG_SIZE_X:
    case BORDER_TAG_SIZE_Y:
    case BORDER_TAG_BLUR:
    case BORDER_TAG_BE:
    case BORDER_TAG_COLOR:
    case BORDER_TAG_ALPHA:
    case BORDER_TAG_COLOR_GRADIENT:
    case BORDER_TAG_ALPHA_GRADIENT:
    case BORDER_TAG_MANGETSU_GRADIENT:
    case BORDER_TAG_POSITIONED_GRADIENT:
    case BORDER_TAG_MANGETSU_ALPHA_GRADIENT:
        return true;
    default:
        return false;
    }
}

static bool parse_double_arg_strict(struct arg arg, double *out)
{
    char *ptr = arg.start;
    if (!mystrtod(&ptr, out))
        return false;
    skip_spaces(&ptr);
    return ptr == arg.end && isfinite(*out);
}

static bool parse_int32_arg_strict(struct arg arg, int32_t *out)
{
    char *ptr = arg.start;
    if (!mystrtoi32(&ptr, 10, out))
        return false;
    skip_spaces(&ptr);
    return ptr == arg.end;
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static bool parse_hex_arg_strict(struct arg arg, uint32_t *out)
{
    char *ptr = arg.start;
    while (ptr < arg.end && (*ptr == '&' || *ptr == 'H' || *ptr == 'h'))
        ptr++;

    uint32_t value = 0;
    bool have_digit = false;
    while (ptr < arg.end) {
        int v = hex_value(*ptr);
        if (v < 0)
            break;
        value = (value << 4) | (uint32_t) v;
        have_digit = true;
        ptr++;
    }
    if (!have_digit)
        return false;
    if (ptr < arg.end && *ptr == '&')
        ptr++;
    skip_spaces(&ptr);
    if (ptr != arg.end)
        return false;

    *out = value;
    return true;
}

static bool parse_ass_color_arg(struct arg arg, uint32_t *out)
{
    uint32_t value;
    if (parse_named_ass_color_arg(arg, out))
        return true;
    if (!parse_hex_arg_strict(arg, &value))
        return false;
    *out = ass_bswap32(value);
    return true;
}

static bool chat_structural_name_is(char *p, char *end, const char *name)
{
    size_t length = strlen(name);
    return (size_t) (end - p) == length && !memcmp(p, name, length);
}

/* Mangetsu structured arguments require the whole hexadecimal spelling, but
 * historically accumulate modulo uint32_t without an alpha-byte limit.
 * Decoration alpha masks this result; native vectors convert separately. */
static bool parse_ass_alpha_arg(struct arg arg, uint32_t *out)
{
    struct arg decimal = arg;
    trim_arg_inline(&decimal);
    if (decimal.start < decimal.end && *decimal.start == '$')
        return parse_decimal_alpha_arg(decimal, out);
    return parse_hex_arg_strict(arg, out);
}

static bool parse_ass_color_arg_strict(struct arg arg, uint32_t *out)
{
    uint32_t value;
    if (parse_named_ass_color_arg(arg, out))
        return true;
    if (!parse_hex_arg_strict(arg, &value) || value > 0xFFFFFF)
        return false;
    *out = ass_bswap32(value);
    return true;
}

static bool parse_ass_alpha_arg_strict(struct arg arg, uint32_t *out)
{
    return parse_ass_alpha_arg(arg, out) && *out <= 0xFF;
}

static bool parse_percentage_arg_strict(RenderContext *state, struct arg arg, double *out)
{
    if (arg.start >= arg.end || arg.end[-1] != '%')
        return false;

    struct arg value = { arg.start, arg.end - 1 };
    rskip_spaces(&value.end, value.start);
    double percent;
    if (!expression_number(state, value, &percent) ||
            percent < 0.0 || percent > 100.0)
        return false;

    *out = percent / 100.0;
    return true;
}

static bool parse_mangetsu_gradient_reset_arg(struct arg arg)
{
    int32_t value;
    return parse_int32_arg_strict(arg, &value) && value == 0;
}

static bool valid_vector_gradient_args(struct arg *args, int nargs, bool alpha)
{
    for (int i = 0; i < FFMIN(nargs, 4); i++) {
        uint32_t value;
        if (alpha ? !parse_ass_alpha_arg(args[i], &value) :
                    !parse_ass_color_arg(args[i], &value))
            return false;
    }
    return true;
}

/* Validate and convert all used corners before changing paint. Native vector
 * alpha historically ignored corners after the fourth, and used the scalar
 * hexadecimal conversion followed by a byte cast, BEFORE corner animation.
 * Keep that separate from byte-constrained box vectors and gradient stops. */
static bool parse_vector_alpha_args(struct arg *args, int nargs, uint8_t vals[4])
{
    for (int i = 0; i < FFMIN(nargs, 4); i++) {
        uint32_t value;
        if (!parse_alpha_tag(args[i], &value))
            return false;
        vals[i] = (uint8_t) value;
    }
    return true;
}

static bool split_mangetsu_gradient_raw_args(char *start, char *end,
                                             struct arg *args, int max_args,
                                             int *nargs)
{
    *nargs = 0;
    char *arg_start = start;
    while (1) {
        if (*nargs >= max_args)
            return false;

        char *arg_end = arg_start;
        while (arg_end < end && *arg_end != ',')
            arg_end++;

        struct arg arg = { arg_start, arg_end };
        trim_arg_inline(&arg);
        if (arg.start >= arg.end)
            return false;
        args[(*nargs)++] = arg;

        if (arg_end >= end)
            return true;
        arg_start = arg_end + 1;
    }
}

static bool parse_gradient_direction(RenderContext *state, struct arg arg,
                                     MangetsuGradientLayer *layer, bool border)
{
    layer->direction_mode = gradient_direction_keyword(arg);
    layer->needs_border_depth = layer->direction_mode != GRADIENT_DIRECTION_ANGLE;
    if (layer->needs_border_depth)
        return border;
    return expression_number(state, arg, &layer->angle);
}

static bool parse_mangetsu_gradient_args(RenderContext *state, struct arg *args, int nargs,
                                         MangetsuGradientLayer *out, bool border)
{
    if (nargs < 3 || !(nargs & 1) ||
            nargs > 2 * MANGETSU_GRADIENT_MAX_STOPS - 1)
        return false;

    MangetsuGradientLayer parsed = {0};
    if (!parse_gradient_direction(state, args[0], &parsed, border) ||
            !parse_ass_color_arg_strict(args[1], &parsed.stops[0].color))
        return false;

    parsed.active = true;
    parsed.type = MANGETSU_GRADIENT_TYPE_LINEAR;
    parsed.coordinate_mode = MANGETSU_GRADIENT_ATTACHED;
    parsed.n_stops = 1;
    parsed.stops[0].offset = 0.0;
    double last_offset = 0.0;
    for (int i = 2; i < nargs - 1; i += 2) {
        double offset;
        uint32_t color;
        if (!parse_percentage_arg_strict(state, args[i], &offset) ||
                offset < last_offset ||
                !parse_ass_color_arg_strict(args[i + 1], &color))
            return false;

        parsed.stops[parsed.n_stops++] = (MangetsuGradientStop) {
            .offset = offset,
            .color = color,
        };
        last_offset = offset;
    }

    uint32_t color;
    if (!parse_ass_color_arg_strict(args[nargs - 1], &color))
        return false;
    parsed.stops[parsed.n_stops++] = (MangetsuGradientStop) {
        .offset = 1.0,
        .color = color,
    };

    *out = parsed;
    return true;
}

static bool parse_mangetsu_alpha_gradient_args(RenderContext *state, struct arg *args, int nargs,
                                               MangetsuGradientLayer *out, bool border)
{
    if (nargs < 3 || !(nargs & 1) ||
            nargs > 2 * MANGETSU_GRADIENT_MAX_STOPS - 1)
        return false;

    MangetsuGradientLayer parsed = {0};
    if (!parse_gradient_direction(state, args[0], &parsed, border) ||
            !parse_ass_alpha_arg_strict(args[1], &parsed.stops[0].color))
        return false;

    parsed.active = true;
    parsed.type = MANGETSU_GRADIENT_TYPE_LINEAR;
    parsed.coordinate_mode = MANGETSU_GRADIENT_ATTACHED;
    parsed.n_stops = 1;
    parsed.stops[0].offset = 0.0;
    double last_offset = 0.0;
    for (int i = 2; i < nargs - 1; i += 2) {
        double offset;
        uint32_t alpha;
        if (!parse_percentage_arg_strict(state, args[i], &offset) ||
                offset < last_offset ||
                !parse_ass_alpha_arg_strict(args[i + 1], &alpha))
            return false;

        parsed.stops[parsed.n_stops++] = (MangetsuGradientStop) {
            .offset = offset,
            .color = alpha,
        };
        last_offset = offset;
    }

    uint32_t alpha;
    if (!parse_ass_alpha_arg_strict(args[nargs - 1], &alpha))
        return false;
    parsed.stops[parsed.n_stops++] = (MangetsuGradientStop) {
        .offset = 1.0,
        .color = alpha,
    };

    *out = parsed;
    return true;
}

static bool parse_mangetsu_gradient_raw_args(RenderContext *state, char *start, char *end,
                                             MangetsuGradientLayer *out, bool border)
{
    struct arg args[2 * MANGETSU_GRADIENT_MAX_STOPS - 1];
    int nargs = 0;
    return split_mangetsu_gradient_raw_args(start, end, args,
                                            sizeof(args) / sizeof(args[0]),
                                            &nargs) &&
           parse_mangetsu_gradient_args(state, args, nargs, out, border);
}

static bool parse_mangetsu_alpha_gradient_raw_args(RenderContext *state, char *start, char *end,
                                                   MangetsuGradientLayer *out, bool border)
{
    struct arg args[2 * MANGETSU_GRADIENT_MAX_STOPS - 1];
    int nargs = 0;
    return split_mangetsu_gradient_raw_args(start, end, args,
                                            sizeof(args) / sizeof(args[0]),
                                            &nargs) &&
           parse_mangetsu_alpha_gradient_args(state, args, nargs, out, border);
}

/* Four coordinates precede the existing Mangetsu angle-and-stop grammar. */
#define MANGETSU_POSITIONED_GRADIENT_MAX_ARGS \
    (4 + 2 * MANGETSU_GRADIENT_MAX_STOPS - 1)

static bool parse_mangetsu_positioned_gradient_raw_args(RenderContext *state,
    char *start, char *end, MangetsuGradientLayer *out, bool alpha, bool border)
{
    struct arg args[MANGETSU_POSITIONED_GRADIENT_MAX_ARGS];
    int nargs = 0;
    if (!split_mangetsu_gradient_raw_args(start, end, args,
                                          sizeof(args) / sizeof(args[0]),
                                          &nargs) || nargs < 7)
        return false;

    double x1, y1, x2, y2;
    MangetsuGradientLayer parsed;
    if (!expression_number(state, args[0], &x1) ||
            !expression_number(state, args[1], &y1) ||
            !expression_number(state, args[2], &x2) ||
            !expression_number(state, args[3], &y2) ||
            !(alpha ? parse_mangetsu_alpha_gradient_args(state, args + 4, nargs - 4, &parsed, border) :
                       parse_mangetsu_gradient_args(state, args + 4, nargs - 4, &parsed, border)))
        return false;

    parsed.coordinate_mode = MANGETSU_GRADIENT_POSITIONED_RECT;
    parsed.script_x1 = fmin(x1, x2);
    parsed.script_x2 = fmax(x1, x2);
    parsed.script_y1 = fmin(y1, y2);
    parsed.script_y2 = fmax(y1, y2);
    *out = parsed;
    return true;
}

static void mark_rgba_needed(RenderContext *state);
static void default_extra_border_color(RenderContext *state, int layer);
static void sync_layer1_border(RenderContext *state);
static uint32_t mangetsu_solid_color_for_target(RenderContext *state,
                                                MangetsuGradientTarget target,
                                                int layer);

static bool parse_mangetsu_fill_gradient_tag(char *p, char *name_end,
                                             int *layer,
                                             MangetsuGradientTarget *target,
                                             struct arg *inline_arg)
{
    char *q = p;
    int raw_layer = read_decimal_digit(&q, name_end);
    /* Unnumbered \grd is the primary-face spelling, like \vc and \cyc. */
    if (raw_layer < 0 && name_end - p >= 3 &&
            p[0] == 'g' && p[1] == 'r' && p[2] == 'd') {
        raw_layer = 1;
        q = p;
    }
    if (raw_layer < 0 || name_end - q < 3 ||
            q[0] != 'g' || q[1] != 'r' ||
            (q[2] != 'd' && q[2] != 'a'))
        return false;

    if (raw_layer < 1 || raw_layer > MANGETSU_GRADIENT_LAYERS)
        return false;

    *layer = raw_layer - 1;
    *target = q[2] == 'a' ?
        MANGETSU_GRADIENT_TARGET_ALPHA : MANGETSU_GRADIENT_TARGET_COLOR;
    inline_arg->start = q + 3;
    inline_arg->end = name_end;
    rskip_spaces(&inline_arg->end, inline_arg->start);
    return true;
}

static bool parse_mangetsu_positioned_gradient_tag(
    char *p, char *name_end, int *layer, MangetsuGradientTarget *target)
{
    char *q = p;
    int channel = read_decimal_digit(&q, name_end);
    if (channel < 0) {
        channel = 1;
        q = p;
    }
    if (channel < 1 || channel > MANGETSU_GRADIENT_LAYERS ||
            name_end - q != 4 || strncmp(q, "pgrd", 4))
        return false;

    /* Like \3grd, the outline aliases the first native border paint. */
    *target = channel == 3 ? MANGETSU_GRADIENT_TARGET_BORDER :
                            MANGETSU_GRADIENT_TARGET_COLOR;
    *layer = channel == 3 ? 0 : channel - 1;
    return true;
}

static void disable_mangetsu_gradient_layer(RenderContext *state, int layer)
{
    if (layer < 0 || layer >= MANGETSU_GRADIENT_LAYERS)
        return;
    ass_mangetsu_gradient_layer_reset(&state->mangetsu_gradient.layer[layer]);
}

static void disable_mangetsu_border_gradient_layer(RenderContext *state,
                                                   int layer)
{
    if (layer < 0 || layer >= MANGETSU_GRADIENT_BORDER_LAYERS)
        return;
    ass_mangetsu_gradient_layer_reset(&state->mangetsu_gradient.border[layer]);
}

static void disable_mangetsu_alpha_gradient_layer(RenderContext *state,
                                                  int layer)
{
    if (layer < 0 || layer >= MANGETSU_GRADIENT_LAYERS)
        return;
    ass_mangetsu_gradient_layer_reset(&state->mangetsu_gradient.alpha[layer]);
}

static void disable_mangetsu_border_alpha_gradient_layer(RenderContext *state,
                                                         int layer)
{
    if (layer < 0 || layer >= MANGETSU_GRADIENT_BORDER_LAYERS)
        return;
    ass_mangetsu_gradient_layer_reset(
        &state->mangetsu_gradient.border_alpha[layer]);
}

static void apply_mangetsu_gradient_layer(RenderContext *state, int layer,
                                          const MangetsuGradientLayer *gradient)
{
    if (layer < 0 || layer >= MANGETSU_GRADIENT_LAYERS)
        return;

    MangetsuGradientLayer dst = *gradient;
    dst.segment_id = ++state->mangetsu_gradient_next_id;
    dst.rect = (GradientRect) {0};
    dst.positioned_rect = (MangetsuGradientPositionedRect) {0};
    state->mangetsu_gradient.layer[layer] = dst;
}

static void apply_mangetsu_border_gradient_layer(RenderContext *state,
                                                 int layer,
                                                 const MangetsuGradientLayer *gradient)
{
    if (layer < 0 || layer >= MANGETSU_GRADIENT_BORDER_LAYERS)
        return;

    MangetsuGradientLayer dst = *gradient;
    dst.segment_id = ++state->mangetsu_gradient_next_id;
    dst.rect = (GradientRect) {0};
    dst.positioned_rect = (MangetsuGradientPositionedRect) {0};
    state->mangetsu_gradient.border[layer] = dst;
}

static void apply_mangetsu_alpha_gradient_layer(RenderContext *state,
                                                int layer,
                                                const MangetsuGradientLayer *gradient)
{
    if (layer < 0 || layer >= MANGETSU_GRADIENT_LAYERS)
        return;

    MangetsuGradientLayer dst = *gradient;
    dst.segment_id = ++state->mangetsu_gradient_next_id;
    dst.rect = (GradientRect) {0};
    dst.positioned_rect = (MangetsuGradientPositionedRect) {0};
    state->mangetsu_gradient.alpha[layer] = dst;
}

static void apply_mangetsu_border_alpha_gradient_layer(
    RenderContext *state, int layer, const MangetsuGradientLayer *gradient)
{
    if (layer < 0 || layer >= MANGETSU_GRADIENT_BORDER_LAYERS)
        return;

    MangetsuGradientLayer dst = *gradient;
    dst.segment_id = ++state->mangetsu_gradient_next_id;
    dst.rect = (GradientRect) {0};
    dst.positioned_rect = (MangetsuGradientPositionedRect) {0};
    state->mangetsu_gradient.border_alpha[layer] = dst;
}

static uint32_t mix_mangetsu_tag_color(uint32_t old, uint32_t target,
                                       double pwr)
{
    uint32_t out = old;
    change_color(&out, target, pwr);
    return out;
}

static uint32_t mix_mangetsu_tag_alpha(uint32_t old, uint32_t target,
                                       double pwr)
{
    return (uint8_t) calc_anim_int32(target & 0xFF, old & 0xFF, pwr);
}

static uint32_t sample_mangetsu_stop_color(const MangetsuGradientLayer *layer,
                                           double offset)
{
    if (!layer || !layer->active || layer->n_stops <= 0)
        return 0;
    if (offset <= layer->stops[0].offset)
        return layer->stops[0].color;

    for (int i = 1; i < layer->n_stops; i++) {
        const MangetsuGradientStop *prev = &layer->stops[i - 1];
        const MangetsuGradientStop *next = &layer->stops[i];
        if (offset > next->offset)
            continue;

        double span = next->offset - prev->offset;
        if (span <= 0.0)
            return next->color;
        return mix_mangetsu_tag_color(prev->color, next->color,
                                      (offset - prev->offset) / span);
    }

    return layer->stops[layer->n_stops - 1].color;
}

static uint32_t sample_mangetsu_stop_alpha(const MangetsuGradientLayer *layer,
                                           double offset)
{
    if (!layer || !layer->active || layer->n_stops <= 0)
        return 0;
    if (offset <= layer->stops[0].offset)
        return layer->stops[0].color & 0xFF;

    for (int i = 1; i < layer->n_stops; i++) {
        const MangetsuGradientStop *prev = &layer->stops[i - 1];
        const MangetsuGradientStop *next = &layer->stops[i];
        if (offset > next->offset)
            continue;

        double span = next->offset - prev->offset;
        if (span <= 0.0)
            return next->color & 0xFF;
        return mix_mangetsu_tag_alpha(prev->color, next->color,
                                      (offset - prev->offset) / span);
    }

    return layer->stops[layer->n_stops - 1].color & 0xFF;
}

static bool same_mangetsu_stop_offset(double a, double b)
{
    return fabs(a - b) < 0.000001;
}

static void append_mangetsu_stop_offset(double *offsets, int *count,
                                        double offset)
{
    if (*count > 0 && same_mangetsu_stop_offset(offsets[*count - 1], offset))
        return;
    if (*count >= MANGETSU_GRADIENT_MAX_STOPS) {
        offsets[MANGETSU_GRADIENT_MAX_STOPS - 1] = 1.0;
        return;
    }
    offsets[(*count)++] = offset;
}

static int collect_mangetsu_transform_offsets(
    const MangetsuGradientLayer *source, const MangetsuGradientLayer *target,
    double *offsets)
{
    int count = 0;
    if (!source || !source->active) {
        for (int i = 0; i < target->n_stops; i++)
            append_mangetsu_stop_offset(offsets, &count,
                                        target->stops[i].offset);
    } else {
        int i = 0;
        int j = 0;
        while (i < source->n_stops || j < target->n_stops) {
            double offset;
            if (j >= target->n_stops ||
                    (i < source->n_stops &&
                     source->stops[i].offset < target->stops[j].offset)) {
                offset = source->stops[i++].offset;
            } else if (i >= source->n_stops ||
                       target->stops[j].offset < source->stops[i].offset) {
                offset = target->stops[j++].offset;
            } else {
                offset = source->stops[i].offset;
                i++;
                j++;
            }
            append_mangetsu_stop_offset(offsets, &count, offset);
        }
    }

    if (count == 0)
        append_mangetsu_stop_offset(offsets, &count, 0.0);
    if (!same_mangetsu_stop_offset(offsets[count - 1], 1.0)) {
        if (count >= MANGETSU_GRADIENT_MAX_STOPS)
            offsets[count - 1] = 1.0;
        else
            append_mangetsu_stop_offset(offsets, &count, 1.0);
    }
    return count;
}

static double interpolate_mangetsu_angle(double old, double target,
                                         double pwr)
{
    double delta = fmod(target - old, 360.0);
    if (delta > 180.0)
        delta -= 360.0;
    else if (delta < -180.0)
        delta += 360.0;

    double result = old + delta * pwr;
    result = fmod(result, 360.0);
    if (result < 0.0)
        result += 360.0;
    return result;
}

static bool set_gradient_transition(RenderContext *state, MangetsuGradientLayer *dst,
                                    const MangetsuGradientLayer *target,
                                    const GradientValues *vector, uint32_t solid,
                                    double width, double pwr, bool alpha,
                                    GradientSlideDirection direction, bool crossfade);

static bool transform_mangetsu_gradient_layer(RenderContext *state,
                                              MangetsuGradientLayer *dst,
                                              const MangetsuGradientLayer *target,
                                              uint32_t solid_value,
                                              double pwr, bool is_alpha)
{
    MangetsuGradientLayer source = *dst;
    bool source_active = source.active && source.n_stops > 0;
    if (source_active && source.coordinate_mode != target->coordinate_mode)
        return false;
    if (source_active && (source.direction_mode != target->direction_mode ||
                          (source.slide && source.needs_border_depth))) {
        /* A contour and an angle have no shared direction to interpolate.
         * Resolve the two painted endpoints with uniform transform progress. */
        return set_gradient_transition(state, dst, target, NULL, solid_value, 1,
                                       pwr, is_alpha, (GradientSlideDirection) {0}, true);
    }
    double offsets[MANGETSU_GRADIENT_MAX_STOPS];
    int count = collect_mangetsu_transform_offsets(
        source_active ? &source : NULL, target, offsets);

    MangetsuGradientLayer result = {0};
    result.active = true;
    result.type = MANGETSU_GRADIENT_TYPE_LINEAR;
    result.coordinate_mode = target->coordinate_mode;
    result.segment_id = source_active ?
        source.segment_id : ++state->mangetsu_gradient_next_id;
    result.direction_mode = target->direction_mode;
    result.needs_border_depth = target->needs_border_depth;
    result.angle = source_active && target->direction_mode == GRADIENT_DIRECTION_ANGLE ?
        interpolate_mangetsu_angle(source.angle, target->angle, pwr) : target->angle;
    result.n_stops = count;
    if (result.coordinate_mode == MANGETSU_GRADIENT_POSITIONED_RECT) {
        result.script_x1 = source_active ?
            calc_anim(target->script_x1, source.script_x1, pwr) :
            target->script_x1;
        result.script_y1 = source_active ?
            calc_anim(target->script_y1, source.script_y1, pwr) :
            target->script_y1;
        result.script_x2 = source_active ?
            calc_anim(target->script_x2, source.script_x2, pwr) :
            target->script_x2;
        result.script_y2 = source_active ?
            calc_anim(target->script_y2, source.script_y2, pwr) :
            target->script_y2;
    }

    if (is_alpha)
        solid_value &= 0xFF;
    else
        solid_value &= 0xFFFFFF00u;
    for (int i = 0; i < count; i++) {
        double offset = offsets[i];
        uint32_t source_color = source_active ?
            (is_alpha ? sample_mangetsu_stop_alpha(&source, offset) :
                        sample_mangetsu_stop_color(&source, offset)) :
            solid_value;
        uint32_t target_color = is_alpha ?
            sample_mangetsu_stop_alpha(target, offset) :
            sample_mangetsu_stop_color(target, offset);
        result.stops[i] = (MangetsuGradientStop) {
            .offset = offset,
            .color = is_alpha ?
                mix_mangetsu_tag_alpha(source_color, target_color, pwr) :
                mix_mangetsu_tag_color(source_color, target_color, pwr),
        };
    }

    *dst = result;
    return true;
}

static MangetsuGradientLayer gradient_vector_endpoint(const GradientValues *vector,
                                                      bool alpha)
{
    MangetsuGradientLayer paint = {0};
    if (!vector || !(alpha ? vector->alpha_enabled : vector->color_enabled))
        return paint;
    paint.active = true;
    paint.coordinate_mode = MANGETSU_GRADIENT_VECTOR;
    paint.n_stops = 4;
    for (int i = 0; i < 4; i++)
        paint.stops[i].color = alpha ? vector->alpha[i] : vector->color[i];
    return paint;
}

static bool set_gradient_transition(RenderContext *state, MangetsuGradientLayer *dst,
                                    const MangetsuGradientLayer *target,
                                    const GradientValues *vector, uint32_t solid,
                                    double width, double pwr, bool alpha,
                                    GradientSlideDirection direction, bool crossfade)
{
    if (!(pwr > 0))
        return true;
    if (pwr >= 1) {
        *dst = *target;
        if (dst->active)
            dst->segment_id = ++state->mangetsu_gradient_next_id;
        return true;
    }
    /* Bound the cost of script-authored overlapping transforms. Keep the
     * last resolved paint on excessive nesting or allocation failure. */
    unsigned depth = dst->slide ? dst->slide->depth + 1 : 1;
    if (depth > MANGETSU_GRADIENT_SLIDE_MAX_DEPTH)
        return false;
    MangetsuGradientSlide *slide = malloc(sizeof(*slide));
    if (!slide)
        return false;

    MangetsuGradientLayer source = dst->active ? *dst :
        gradient_vector_endpoint(vector, alpha);
    *slide = (MangetsuGradientSlide) {
        .next = state->gradient_slides, .references = 1, .depth = depth,
        .source = source,
        .target = *target, .width = width, .progress = pwr,
        .direction = direction, .crossfade = crossfade,
    };
    if (crossfade && target->coordinate_mode == MANGETSU_GRADIENT_POSITIONED_RECT) {
        // Both paints share the ordinary transform's interpolated rectangle.
        slide->source.script_x1 = slide->target.script_x1 =
            calc_anim(target->script_x1, source.script_x1, pwr);
        slide->source.script_y1 = slide->target.script_y1 =
            calc_anim(target->script_y1, source.script_y1, pwr);
        slide->source.script_x2 = slide->target.script_x2 =
            calc_anim(target->script_x2, source.script_x2, pwr);
        slide->source.script_y2 = slide->target.script_y2 =
            calc_anim(target->script_y2, source.script_y2, pwr);
    }
    if (slide->source.slide)
        slide->source.slide->references++;
    if (!slide->source.active && target->coordinate_mode != MANGETSU_GRADIENT_POSITIONED_RECT) {
        slide->source.n_stops = 1;
        slide->source.stops[0].color = solid;
    }
    state->gradient_slides = slide;
    *dst = slide->target;
    if (!target->active || target->coordinate_mode == MANGETSU_GRADIENT_VECTOR) {
        dst->angle = source.angle;
        dst->direction_mode = source.direction_mode;
    }
    dst->needs_border_depth = source.needs_border_depth || target->needs_border_depth ||
        slide->direction.mode != GRADIENT_DIRECTION_ANGLE;
    dst->active = true;
    /* Slides need the same attached bounds even when one endpoint is fixed.
     * Their individual coordinate spaces are retained in the snapshots. */
    if (!crossfade)
        dst->coordinate_mode = MANGETSU_GRADIENT_ATTACHED;
    dst->segment_id = ++state->mangetsu_gradient_next_id;
    dst->slide = slide;
    return true;
}

static bool set_gradient_slide(RenderContext *state, MangetsuGradientLayer *dst,
                               const MangetsuGradientLayer *target,
                               const GradientValues *vector, uint32_t solid,
                               double width, double pwr, bool alpha, int paint_target)
{
    GradientSlideDirection direction = state->gradient_slide.direction;
    if (border_paint_target(paint_target) &&
            ((paint_target >= STYLE_PAINT_BOX && paint_target < STYLE_PAINT_WAITING) ||
             state->border_style != 3)) {
        direction.set |= direction.mode != GRADIENT_DIRECTION_ANGLE;
    } else {
        direction.mode = GRADIENT_DIRECTION_ANGLE;
    }
    return set_gradient_transition(state, dst, target, vector, solid,
                                   width, pwr, alpha, direction, false);
}

static bool slide_gradient_to_solid(RenderContext *state, int target, bool alpha,
                                   uint32_t old, uint32_t value, double pwr, bool nested)
{
    if (!nested)
        return false;
    double width = gradient_slide_width(state, target, alpha);
    if (width < 0)
        return false;
    GradientValues *vector;
    MangetsuGradientLayer *gradient;
    if (target == STYLE_PAINT_WAITING) {
        vector = &state->secondary_outline.vector;
        gradient = &state->secondary_outline.gradient;
    } else {
        style_paint_slots(state, target, alpha, &vector, &gradient);
    }
    if (!gradient->active &&
            (!vector || !(alpha ? vector->alpha_enabled : vector->color_enabled)))
        return false;
    if (pwr >= 1) {
        ass_mangetsu_gradient_layer_reset(gradient);
        return false; // The regular solid handler owns the base fallback state.
    }
    MangetsuGradientLayer solid = {.n_stops = 1, .angle = gradient->angle};
    solid.stops[0].color = value;
    set_gradient_slide(state, gradient, &solid, vector, old, width, pwr, alpha, target);
    return true;
}

static void apply_positioned_alpha_tag(RenderContext *state, char *name_end,
                                        char *q, double pwr, bool nested)
{
    if (*name_end != '(' || q <= name_end + 1 || q[-1] != ')')
        return;
    double width = nested ? gradient_slide_width(state, STYLE_PAINT_GLOBAL, true) : -1;
    if (width >= 0 && !(pwr > 0))
        return;
    MangetsuGradientLayer target = {0};
    if (q == name_end + 2) {
        if (width >= 0) {
            if (!state->positioned_alpha_mask || pwr >= 1) {
                state->positioned_alpha_mask = NULL;
                return;
            }
        } else {
            if (!nested && restore_style_paint(state, STYLE_PAINT_GLOBAL, true))
                return;
            /* Match positioned color gradients: nested resets are ignored. */
            if (!nested)
                state->positioned_alpha_mask = NULL;
            return;
        }
    } else if (!parse_mangetsu_positioned_gradient_raw_args(state, name_end + 1, q - 1,
                                                             &target, true, false)) {
        return;
    }
    if (nested) {
        MangetsuGradientLayer value = state->positioned_alpha_mask ?
            state->positioned_alpha_mask->gradient : (MangetsuGradientLayer) {0};
        if (width >= 0 ?
                !set_gradient_slide(state, &value, &target, NULL, 0, width, pwr, true, STYLE_PAINT_GLOBAL) :
                !transform_mangetsu_gradient_layer(state, &value, &target, 0, pwr, true))
            return;
        target = value;
    }
    ass_positioned_alpha_mask_set(state, &target);
    mark_rgba_needed(state);
}

static bool apply_mangetsu_positioned_gradient_tag(
    RenderContext *state, MangetsuGradientTarget target, int layer,
    char *name_end, char *q, double pwr, bool nested)
{
    bool is_border = target == MANGETSU_GRADIENT_TARGET_BORDER;
    if (layer < 0 || layer >= (is_border ? MANGETSU_GRADIENT_BORDER_LAYERS :
                                          MANGETSU_GRADIENT_LAYERS))
        return true;
    /* Positioned tags are deliberately parenthesized-only. */
    if (*name_end != '(' || q <= name_end + 1 || q[-1] != ')')
        return true;

    char *raw_start = name_end + 1;
    char *raw_end = q - 1;
    MangetsuGradientLayer *dst = is_border ?
        &state->mangetsu_gradient.border[layer] :
        &state->mangetsu_gradient.layer[layer];
    if (raw_start == raw_end) {
        /* Reset only an active positioned source, never unrelated paint. */
        if (!nested && dst->active &&
                dst->coordinate_mode == MANGETSU_GRADIENT_POSITIONED_RECT) {
            if (restore_style_paint(state, is_border ? style_border_target(layer) : layer, false))
                return true;
            if (is_border)
                disable_mangetsu_border_gradient_layer(state, layer);
            else
                disable_mangetsu_gradient_layer(state, layer);
        }
        return true;
    }

    MangetsuGradientLayer gradient;
    if (!parse_mangetsu_positioned_gradient_raw_args(state, raw_start, raw_end,
                                                      &gradient, false, is_border && state->border_style != 3))
        return true;

    int paint_target = is_border ? style_border_target(layer) : layer;
    double width = nested ? gradient_slide_width(state, paint_target, false) : -1;
    /* Reject incompatible transforms before touching any paint state. */
    if (nested && width < 0 && dst->active &&
            dst->coordinate_mode != MANGETSU_GRADIENT_POSITIONED_RECT)
        return true;

    uint32_t solid = mangetsu_solid_color_for_target(state, target, layer);
    if (width >= 0) {
        GradientValues *vector;
        MangetsuGradientLayer *rich;
        style_paint_slots(state, paint_target, false, &vector, &rich);
        if (!(pwr > 0) || !set_gradient_slide(state, dst, &gradient, vector,
                                             solid, width, pwr, false, paint_target))
            return true;
    }
    if (is_border) {
        BorderLayerState *border = &state->border_layers[layer];
        default_extra_border_color(state, layer);
        ass_gradient_values_disable_color(&border->gradient, border->color, 1.0);
        border->has_color = true;
        if (layer == 0) {
            ass_gradient_disable_color(&state->gradient, 2, state->c[2], 1.0);
            disable_image_fill_layer(state, 2);
            sync_layer1_border(state);
        }
    } else if (layer < 4) {
        ass_gradient_disable_color(&state->gradient, layer, state->c[layer], 1.0);
        /* Primary/secondary image fills intentionally share their source. */
        if (layer == 0 || layer == 1) {
            disable_image_fill_layer(state, 0);
            disable_image_fill_layer(state, 1);
        } else {
            disable_image_fill_layer(state, layer);
        }
    }
    if (width < 0) {
        if (nested) {
            if (!transform_mangetsu_gradient_layer(state, dst, &gradient, solid, pwr, false))
                return true;
        } else if (is_border) {
            apply_mangetsu_border_gradient_layer(state, layer, &gradient);
        } else {
            apply_mangetsu_gradient_layer(state, layer, &gradient);
        }
    }
    if (is_border) {
        /* Both first-border cycle spellings can paint this same mask. */
        if (layer == 0)
            replace_cycle_base_paint(state, -1, 0, pwr);
        replace_cycle_border_paint(state, layer, pwr);
    } else
        replace_cycle_base_paint(state, layer, -1, pwr);
    mark_rgba_needed(state);
    return true;
}

static void init_secondary_outline_paint(RenderContext *state)
{
    KaraokeOutlinePaint *paint = &state->secondary_outline;
    if (paint->type != KARAOKE_OUTLINE_UNSET)
        return;
    paint->type = KARAOKE_OUTLINE_SOLID;
    paint->color = state->c[2];
    ass_gradient_values_reset(&paint->vector, paint->color);
    ass_mangetsu_gradient_layer_reset(&paint->gradient);
}

static void apply_secondary_outline_color(RenderContext *state,
                                          struct arg *args, int nargs,
                                          double pwr, bool nested)
{
    if (!nargs) {
        if (restore_style_paint(state, STYLE_PAINT_WAITING, false))
            return;
        state->secondary_outline = (KaraokeOutlinePaint) {0};
        const KaraokeBorderColors *defaults = &state->default_style.secondary_border;
        if (defaults->set & 1u) {
            init_secondary_outline_paint(state);
            state->secondary_outline.color = defaults->color[0];
        }
        state->secondary_border.set = (state->secondary_border.set & ~1u) |
                                      (defaults->set & 1u);
        state->secondary_border.color[0] = defaults->color[0];
        return;
    }

    uint32_t color = parse_color_tag(args[0]);
    if (pwr <= 0.0 && state->secondary_outline.type == KARAOKE_OUTLINE_UNSET)
        return;
    init_secondary_outline_paint(state);
    if (slide_gradient_to_solid(state, STYLE_PAINT_WAITING, false,
                                state->secondary_outline.color, color, pwr, nested)) {
        if (pwr > 0)
            state->secondary_outline.type = KARAOKE_OUTLINE_GRADIENT;
        return;
    }
    change_color(&state->secondary_outline.color, color, pwr);
    state->secondary_outline.type = KARAOKE_OUTLINE_SOLID;
    ass_gradient_values_disable_color(&state->secondary_outline.vector,
                                      state->secondary_outline.color, 1.0);
    ass_mangetsu_gradient_layer_reset(&state->secondary_outline.gradient);
    state->secondary_border.set |= 1u;
    state->secondary_border.color[0] = state->secondary_outline.color;
}

static void apply_secondary_outline_vector(RenderContext *state,
                                           struct arg *args, int nargs,
                                           double pwr)
{
    KaraokeOutlinePaint *paint = &state->secondary_outline;
    if (!nargs) {
        if (restore_style_paint(state, STYLE_PAINT_WAITING, false))
            return;
        if (paint->type != KARAOKE_OUTLINE_UNSET) {
            paint->type = KARAOKE_OUTLINE_SOLID;
            ass_gradient_values_disable_color(&paint->vector,
                                              paint->color, 1.0);
            ass_mangetsu_gradient_layer_reset(&paint->gradient);
        }
        return;
    }
    if (pwr <= 0.0 && paint->type == KARAOKE_OUTLINE_UNSET)
        return;

    init_secondary_outline_paint(state);
    if (paint->type != KARAOKE_OUTLINE_VECTOR)
        ass_gradient_values_reset(&paint->vector, paint->color);
    uint32_t values[4];
    int count = FFMIN(nargs, 4);
    for (int i = 0; i < count; i++)
        values[i] = parse_color_tag(args[i]);
    ass_gradient_values_apply_color(&paint->vector, values, count, pwr);
    paint->type = KARAOKE_OUTLINE_VECTOR;
    ass_mangetsu_gradient_layer_reset(&paint->gradient);
    mark_rgba_needed(state);
}

static void apply_secondary_outline_gradient(RenderContext *state,
                                             char *name_end, char *q,
                                             struct arg *args, int nargs,
                                             double pwr, bool nested)
{
    KaraokeOutlinePaint *paint = &state->secondary_outline;
    if (*name_end != '(') {
        if (nargs && parse_mangetsu_gradient_reset_arg(args[0]) && !nested &&
                paint->type != KARAOKE_OUTLINE_UNSET) {
            if (restore_style_paint(state, STYLE_PAINT_WAITING, false))
                return;
            paint->type = KARAOKE_OUTLINE_SOLID;
            ass_mangetsu_gradient_layer_reset(&paint->gradient);
        }
        return;
    }

    char *raw_start = name_end + 1;
    char *raw_end = q;
    if (raw_end > raw_start && raw_end[-1] == ')')
        raw_end--;
    if (raw_start == raw_end) {
        if (!nested && paint->type != KARAOKE_OUTLINE_UNSET) {
            if (restore_style_paint(state, STYLE_PAINT_WAITING, false))
                return;
            paint->type = KARAOKE_OUTLINE_SOLID;
            ass_mangetsu_gradient_layer_reset(&paint->gradient);
        }
        return;
    }
    struct arg raw_arg = {raw_start, raw_end};
    if (parse_mangetsu_gradient_reset_arg(raw_arg)) {
        if (!nested && paint->type != KARAOKE_OUTLINE_UNSET) {
            if (restore_style_paint(state, STYLE_PAINT_WAITING, false))
                return;
            paint->type = KARAOKE_OUTLINE_SOLID;
            ass_mangetsu_gradient_layer_reset(&paint->gradient);
        }
        return;
    }

    MangetsuGradientLayer gradient;
    if (!parse_mangetsu_gradient_raw_args(state, raw_start, raw_end, &gradient, state->border_style != 3) ||
            (pwr <= 0.0 && paint->type == KARAOKE_OUTLINE_UNSET))
        return;

    double width = nested ? gradient_slide_width(state, STYLE_PAINT_WAITING, false) : -1;
    if (width >= 0 && !(pwr > 0))
        return;
    init_secondary_outline_paint(state);
    if (nested) {
        if (width >= 0 ?
                !set_gradient_slide(state, &paint->gradient, &gradient, &paint->vector,
                                    paint->color, width, pwr, false, STYLE_PAINT_WAITING) :
                !transform_mangetsu_gradient_layer(state, &paint->gradient,
                                                   &gradient, paint->color, pwr, false))
            return;
    } else {
        paint->gradient = gradient;
        paint->gradient.segment_id = ++state->mangetsu_gradient_next_id;
        paint->gradient.rect = (GradientRect) {0};
        paint->gradient.positioned_rect =
            (MangetsuGradientPositionedRect) {0};
    }
    paint->type = KARAOKE_OUTLINE_GRADIENT;
    ass_gradient_values_disable_color(&paint->vector, paint->color, 1.0);
    mark_rgba_needed(state);
}

static void disable_mangetsu_color_source(RenderContext *state, int layer)
{
    if (layer == 2)
        disable_mangetsu_border_gradient_layer(state, 0);
    else
        disable_mangetsu_gradient_layer(state, layer);
}

static void disable_mangetsu_alpha_source(RenderContext *state, int layer)
{
    if (layer == 2)
        disable_mangetsu_border_alpha_gradient_layer(state, 0);
    else
        disable_mangetsu_alpha_gradient_layer(state, layer);
}

static uint32_t mangetsu_solid_color_for_target(RenderContext *state,
                                                MangetsuGradientTarget target,
                                                int layer)
{
    if (target == MANGETSU_GRADIENT_TARGET_BORDER) {
        if (layer == 0)
            return state->c[2];
        default_extra_border_color(state, layer);
        return state->border_layers[layer].color;
    }

    if (layer == 2)
        return state->c[2];
    if (layer == 4) {
        if (state->decoration_color_set)
            return (state->decoration_color & 0xFFFFFF00u) |
                   _a(state->c[0]);
        return state->c[0];
    }
    return layer >= 0 && layer < 4 ? state->c[layer] : 0;
}

static uint32_t mangetsu_solid_alpha_for_target(RenderContext *state,
                                                MangetsuGradientTarget target,
                                                int layer)
{
    if (target == MANGETSU_GRADIENT_TARGET_BORDER_ALPHA) {
        if (layer == 0)
            return _a(state->c[2]);
        default_extra_border_color(state, layer);
        return _a(state->border_layers[layer].color);
    }

    if (layer == 2)
        return _a(state->c[2]);
    if (layer == 4) {
        if (state->decoration_alpha_set)
            return state->decoration_alpha & 0xFF;
        return _a(state->c[0]);
    }
    return layer >= 0 && layer < 4 ? _a(state->c[layer]) : 0;
}

static bool apply_mangetsu_gradient_tag(RenderContext *state,
                                        MangetsuGradientTarget target,
                                        int layer, char *name_end, char *q,
                                        struct arg *args, int nargs,
                                        struct arg inline_arg, double pwr,
                                        bool nested)
{
    bool is_border = target == MANGETSU_GRADIENT_TARGET_BORDER ||
                     target == MANGETSU_GRADIENT_TARGET_BORDER_ALPHA;
    bool is_alpha = target == MANGETSU_GRADIENT_TARGET_ALPHA ||
                    target == MANGETSU_GRADIENT_TARGET_BORDER_ALPHA;
    if (layer < 0 || layer >= (is_border ? MANGETSU_GRADIENT_BORDER_LAYERS :
                                          MANGETSU_GRADIENT_LAYERS))
        return true;

    if (*name_end == '(') {
        if (q <= name_end + 1 || q[-1] != ')')
            return true;
        char *raw_start = name_end + 1;
        char *raw_end = q;
        if (raw_end > raw_start && raw_end[-1] == ')')
            raw_end--;
        if (raw_start == raw_end) {
            if (nested)
                return true;
            if (restore_style_paint(state, is_border ? style_border_target(layer) : layer, is_alpha))
                return true;
            if (is_alpha) {
                if (is_border)
                    disable_mangetsu_border_alpha_gradient_layer(state, layer);
                else
                    disable_mangetsu_alpha_source(state, layer);
            } else {
                if (is_border)
                    disable_mangetsu_border_gradient_layer(state, layer);
                else
                    disable_mangetsu_color_source(state, layer);
                if (is_border)
                    replace_cycle_border_paint(state, layer, pwr);
                else
                    replace_cycle_base_paint(state, layer, -1, pwr);
            }
            return true;
        }

        MangetsuGradientLayer gradient;
        bool allow_depth = (is_border || layer == 2) && state->border_style != 3;
        if (is_alpha) {
            if (!parse_mangetsu_alpha_gradient_raw_args(state, raw_start, raw_end,
                                                        &gradient, allow_depth))
                return true;
        } else if (!parse_mangetsu_gradient_raw_args(state, raw_start, raw_end,
                                                     &gradient, allow_depth)) {
            return true;
        }

        MangetsuGradientLayer *current = is_border ?
            (is_alpha ? &state->mangetsu_gradient.border_alpha[layer] :
                        &state->mangetsu_gradient.border[layer]) :
            layer == 2 ?
            (is_alpha ? &state->mangetsu_gradient.border_alpha[0] :
                        &state->mangetsu_gradient.border[0]) :
            (is_alpha ? &state->mangetsu_gradient.alpha[layer] :
                        &state->mangetsu_gradient.layer[layer]);
        int paint_target = is_border ? style_border_target(layer) : layer;
        double width = nested ? gradient_slide_width(state, paint_target, is_alpha) : -1;
        if (nested && width < 0 && current->active &&
                current->coordinate_mode != gradient.coordinate_mode)
            return true;

        uint32_t solid_value = is_alpha ?
            mangetsu_solid_alpha_for_target(state, target, layer) :
            mangetsu_solid_color_for_target(state, target, layer);
        if (width >= 0) {
            GradientValues *vector;
            MangetsuGradientLayer *rich;
            style_paint_slots(state, paint_target, is_alpha, &vector, &rich);
            if (!(pwr > 0) || !set_gradient_slide(state, current, &gradient, vector,
                                                 solid_value, width, pwr, is_alpha, paint_target))
                return true;
        }
        if (is_border && is_alpha) {
            BorderLayerState *border = &state->border_layers[layer];
            default_extra_border_color(state, layer);
            ass_gradient_values_disable_alpha(&border->gradient,
                                              _a(border->color), 1.0);
            border->has_alpha = true;
            if (layer == 0) {
                ass_gradient_disable_alpha(&state->gradient, 2,
                                           _a(state->c[2]), 1.0);
                disable_image_fill_layer(state, 2);
                sync_layer1_border(state);
            }
        } else if (is_border) {
            BorderLayerState *border = &state->border_layers[layer];
            default_extra_border_color(state, layer);
            ass_gradient_values_disable_color(&border->gradient,
                                              border->color, 1.0);
            border->has_color = true;
            if (layer == 0) {
                ass_gradient_disable_color(&state->gradient, 2,
                                           state->c[2], 1.0);
                disable_image_fill_layer(state, 2);
                sync_layer1_border(state);
            }
        } else if (is_alpha && layer == 2) {
            ass_gradient_disable_alpha(&state->gradient, 2,
                                       _a(state->c[2]), 1.0);
            disable_image_fill_layer(state, 2);
            sync_layer1_border(state);
        } else if (layer == 2) {
            ass_gradient_disable_color(&state->gradient, 2, state->c[2], 1.0);
            disable_image_fill_layer(state, 2);
            sync_layer1_border(state);
        } else {
            if (layer < 4) {
                if (is_alpha)
                    ass_gradient_disable_alpha(&state->gradient, layer,
                                               _a(state->c[layer]), 1.0);
                else
                    ass_gradient_disable_color(&state->gradient, layer,
                                               state->c[layer], 1.0);
                if (layer == 0 || layer == 1) {
                    disable_image_fill_layer(state, 0);
                    disable_image_fill_layer(state, 1);
                } else {
                    disable_image_fill_layer(state, layer);
                }
            }
        }
        bool applied = true;
        if (width < 0) {
            if (nested)
                applied = transform_mangetsu_gradient_layer(
                    state, current, &gradient, solid_value, pwr, is_alpha);
            else if (is_alpha && (is_border || layer == 2))
                apply_mangetsu_border_alpha_gradient_layer(state, is_border ? layer : 0, &gradient);
            else if (is_alpha)
                apply_mangetsu_alpha_gradient_layer(state, layer, &gradient);
            else if (is_border || layer == 2)
                apply_mangetsu_border_gradient_layer(state, is_border ? layer : 0, &gradient);
            else
                apply_mangetsu_gradient_layer(state, layer, &gradient);
        }
        if (applied && !is_alpha) {
            if (is_border)
                replace_cycle_border_paint(state, layer, pwr);
            else
                replace_cycle_base_paint(state, layer, -1, pwr);
        }
        mark_rgba_needed(state);
        return true;
    }

    struct arg arg = (inline_arg.start && inline_arg.start < inline_arg.end) ?
        inline_arg : (nargs ? args[0] : (struct arg) { NULL, NULL });
    if (arg.start && parse_mangetsu_gradient_reset_arg(arg)) {
        if (nested)
            return true;
        if (restore_style_paint(state, is_border ? style_border_target(layer) : layer, is_alpha))
            return true;
        if (is_alpha) {
            if (is_border)
                disable_mangetsu_border_alpha_gradient_layer(state, layer);
            else
                disable_mangetsu_alpha_source(state, layer);
        } else {
            if (is_border)
                disable_mangetsu_border_gradient_layer(state, layer);
            else
                disable_mangetsu_color_source(state, layer);
            if (is_border)
                replace_cycle_border_paint(state, layer, pwr);
            else
                replace_cycle_base_paint(state, layer, -1, pwr);
        }
    }
    return true;
}

static void fill_gradient_colors(GradientValues *values, uint32_t color)
{
    for (int i = 0; i < 4; i++)
        values->color[i] = color;
}

static void fill_gradient_alphas(GradientValues *values, uint8_t alpha)
{
    for (int i = 0; i < 4; i++)
        values->alpha[i] = alpha;
}

static void mark_rgba_needed(RenderContext *state)
{
    state->needs_rgba = true;
    state->renderer->track->has_rgba = 1;
}

static void default_extra_border_color(RenderContext *state, int layer)
{
    BorderLayerState *border = &state->border_layers[layer];
    uint32_t layer1 = state->border_layers[0].color;
    if (!border->has_color) {
        border->color = (layer1 & 0xFFFFFF00u) | _a(border->color);
        fill_gradient_colors(&border->gradient, border->color);
    }
    if (!border->has_alpha) {
        border->color = (border->color & 0xFFFFFF00u) | _a(layer1);
        fill_gradient_alphas(&border->gradient, _a(border->color));
    }
}

static void sync_layer1_border(RenderContext *state)
{
    state->border_layers[0].enabled = state->border_x > 0 || state->border_y > 0;
    state->border_layers[0].has_color = true;
    state->border_layers[0].has_alpha = true;
    state->border_layers[0].size_x = state->border_x;
    state->border_layers[0].size_y = state->border_y;
    state->border_layers[0].color = state->c[2];
    state->border_layers[0].gradient = state->gradient.layer[2];
}

static void apply_all_border_alpha(RenderContext *state, uint32_t alpha,
                                   double pwr, bool nested)
{
    if (!slide_gradient_to_solid(state, 2, true, _a(state->c[2]), alpha, pwr, nested)) {
        change_alpha(&state->c[2], alpha, pwr);
        ass_gradient_disable_alpha(&state->gradient, 2, _a(state->c[2]), pwr);
    }
    if (!nested && pwr > 0.0)
        for (int layer = 0; layer < MANGETSU_GRADIENT_BORDER_LAYERS; layer++)
            disable_mangetsu_border_alpha_gradient_layer(state, layer);
    sync_layer1_border(state);

    for (int layer = 1; layer < ASS_BORDER_LAYERS_MAX; layer++) {
        BorderLayerState *border = &state->border_layers[layer];
        default_extra_border_color(state, layer);
        if (slide_gradient_to_solid(state, style_border_target(layer), true,
                                    _a(border->color), alpha, pwr, nested))
            continue;
        change_alpha(&border->color, alpha, pwr);
        ass_gradient_values_disable_alpha(&border->gradient,
                                          _a(border->color), pwr);
        border->has_alpha = true;
    }
}

static void set_border_layer_size_pair(RenderContext *state, int layer,
                                       bool set_x, bool set_y,
                                       double val_x, double val_y,
                                       double pwr)
{
    BorderLayerState *border = &state->border_layers[layer];
    bool was_enabled = border->enabled;
    if (layer > 0)
        default_extra_border_color(state, layer);

    if (set_x) {
        double x = border->size_x * (1 - pwr) + val_x * pwr;
        border->size_x = x < 0 ? 0 : x;
    }
    if (set_y) {
        double y = border->size_y * (1 - pwr) + val_y * pwr;
        border->size_y = y < 0 ? 0 : y;
    }
    border->enabled = border->size_x > 0 || border->size_y > 0;
    if (layer > 0 && border->enabled && !was_enabled) {
        border->has_color = true;
        border->has_alpha = true;
    }

    if (layer == 0) {
        state->border_x = border->size_x;
        state->border_y = border->size_y;
    }
}

static void set_box_border_layer_size(RenderContext *state, int layer,
                                      double val, double pwr)
{
    BorderLayerState *border = &state->box_border_layers[layer];
    double size = border->size_x * (1 - pwr) + val * pwr;
    size = size < 0 ? 0 : size;
    border->size_x = size;
    border->size_y = size;
    border->enabled = size > 0;
}

static void replace_box_gradient_solid(MangetsuGradientLayer *gradient,
                                       uint32_t value, double pwr,
                                       bool nested, bool alpha)
{
    if (pwr <= 0)
        return;
    if (nested && pwr < 1 && gradient->active) {
        for (int i = 0; i < gradient->n_stops; i++) {
            if (alpha)
                change_alpha(&gradient->stops[i].color, value, pwr);
            else
                change_color(&gradient->stops[i].color, value, pwr);
        }
    } else {
        ass_mangetsu_gradient_layer_reset(gradient);
    }
}

static void apply_box_border_tag(RenderContext *state, NumberedBorderTag tag,
                                 int layer, struct arg arg, double pwr, bool nested)
{
    state->box_paint_dirty = true;
    BorderLayerState *border = &state->box_border_layers[layer];

    switch (tag) {
    case BORDER_TAG_BOX_SIZE: {
        double val;
        if (!arg.start) {
            set_box_border_layer_size(state, layer, 0, pwr);
        } else if (numeric_arg_strict(state, arg, border->size_x, NUM_NONNEGATIVE, &val)) {
            set_box_border_layer_size(state, layer, val, pwr);
        }
        break;
    }
    case BORDER_TAG_BOX_COLOR: {
        uint32_t val;
        if (!arg.start) {
            border->has_color = false;
            border->color = (state->c[3] & 0xFFFFFF00u) | _a(border->color);
            ass_gradient_values_disable_color(&border->gradient, border->color, pwr);
            ass_mangetsu_gradient_layer_reset(&state->box_border_color[layer]);
        } else if (parse_ass_color_arg(arg, &val)) {
            uint32_t old = border->has_color ? border->color : state->c[3];
            if (slide_gradient_to_solid(state, STYLE_PAINT_BOX + layer, false,
                                        old, val, pwr, nested))
                break;
            uint32_t alpha = border->has_alpha ? _a(border->color) :
                             _a(state->c[3]);
            border->color = (border->color & 0x000000FFu) |
                            (state->c[3] & 0xFFFFFF00u);
            change_color(&border->color, val, pwr);
            border->color = (border->color & 0xFFFFFF00u) | alpha;
            border->has_color = true;
            ass_gradient_values_disable_color(&border->gradient, border->color, pwr);
            replace_box_gradient_solid(&state->box_border_color[layer], val, pwr, nested, false);
        }
        break;
    }
    case BORDER_TAG_BOX_ALPHA: {
        uint32_t val;
        if (!arg.start) {
            border->has_alpha = false;
            border->color = (border->color & 0xFFFFFF00u) | _a(state->c[3]);
            ass_gradient_values_disable_alpha(&border->gradient, _a(border->color), pwr);
            ass_mangetsu_gradient_layer_reset(&state->box_border_alpha[layer]);
        } else if (parse_ass_alpha_arg_strict(arg, &val)) {
            uint32_t old = _a(border->has_alpha ? border->color : state->c[3]);
            if (slide_gradient_to_solid(state, STYLE_PAINT_BOX + layer, true,
                                        old, val, pwr, nested))
                break;
            uint32_t rgb = border->has_color ? (border->color & 0xFFFFFF00u) :
                           (state->c[3] & 0xFFFFFF00u);
            border->color = rgb | _a(border->color);
            change_alpha(&border->color, val, pwr);
            border->has_alpha = true;
            ass_gradient_values_disable_alpha(&border->gradient, _a(border->color), pwr);
            replace_box_gradient_solid(&state->box_border_alpha[layer], val, pwr, nested, true);
        }
        break;
    }
    default:
        break;
    }
    if (!arg.start && !nested && pwr > 0 &&
            (tag == BORDER_TAG_BOX_COLOR || tag == BORDER_TAG_BOX_ALPHA))
        restore_style_paint(state, STYLE_PAINT_BOX + layer, tag == BORDER_TAG_BOX_ALPHA);
}

static void copy_gradient_color(GradientValues *dst, const GradientValues *src)
{
    dst->color_enabled = src->color_enabled;
    for (int i = 0; i < 4; i++)
        dst->color[i] = src->color[i];
}

static void copy_gradient_alpha(GradientValues *dst, const GradientValues *src)
{
    dst->alpha_enabled = src->alpha_enabled;
    memcpy(dst->alpha, src->alpha, sizeof(dst->alpha));
}

static void style_paint_slots(RenderContext *state, int target, bool alpha,
                              GradientValues **vector, MangetsuGradientLayer **rich)
{
    *vector = NULL;
    if (target < 5) {
        if (target < 4) *vector = &state->gradient.layer[target];
        *rich = target == 2 ?
            (alpha ? &state->mangetsu_gradient.border_alpha[0] : &state->mangetsu_gradient.border[0]) :
            (alpha ? &state->mangetsu_gradient.alpha[target] : &state->mangetsu_gradient.layer[target]);
    } else if (target < STYLE_PAINT_BOX) {
        int layer = target - STYLE_PAINT_BORDER;
        *vector = &state->border_layers[layer].gradient;
        *rich = alpha ? &state->mangetsu_gradient.border_alpha[layer] : &state->mangetsu_gradient.border[layer];
    } else {
        int layer = target - STYLE_PAINT_BOX;
        *vector = &state->box_border_layers[layer].gradient;
        *rich = alpha ? &state->box_border_alpha[layer] : &state->box_border_color[layer];
    }
}

static void apply_style_paint(RenderContext *state, const StylePaintDefault *paint)
{
    int target = paint->target;
    if (target == STYLE_PAINT_GLOBAL) {
        // The existing immutable event snapshot prepares coordinates per renderer.
        // The track owns only script-space data, never a frame-prepared mask.
        if (!state->style_extension_parse)
            ass_positioned_alpha_mask_set(state, &paint->value.gradient);
    } else if (target == STYLE_PAINT_WAITING) {
        init_secondary_outline_paint(state);
        if (paint->vector) {
            copy_gradient_color(&state->secondary_outline.vector, &paint->value.corners);
            ass_mangetsu_gradient_layer_reset(&state->secondary_outline.gradient);
            state->secondary_outline.type = KARAOKE_OUTLINE_VECTOR;
        } else {
            state->secondary_outline.gradient = paint->value.gradient;
            state->secondary_outline.gradient.segment_id = ++state->mangetsu_gradient_next_id;
            state->secondary_outline.type = KARAOKE_OUTLINE_GRADIENT;
        }
    } else {
        GradientValues *vector;
        MangetsuGradientLayer *rich;
        if (target >= STYLE_PAINT_BORDER && target < STYLE_PAINT_BOX)
            default_extra_border_color(state, target - STYLE_PAINT_BORDER);
        style_paint_slots(state, target, paint->alpha, &vector, &rich);
        if (paint->vector) {
            if (paint->alpha) copy_gradient_alpha(vector, &paint->value.corners);
            else copy_gradient_color(vector, &paint->value.corners);
            ass_mangetsu_gradient_layer_reset(rich);
        } else {
            if (vector) {
                if (paint->alpha) vector->alpha_enabled = false;
                else vector->color_enabled = false;
            }
            *rich = paint->value.gradient;
            rich->segment_id = ++state->mangetsu_gradient_next_id;
            rich->rect = (GradientRect) {0};
            rich->positioned_rect = (MangetsuGradientPositionedRect) {0};
        }
        if (target >= STYLE_PAINT_BOX) {
            state->box_paint_dirty = true;
        } else {
            if (target >= STYLE_PAINT_BORDER) {
                int layer = target - STYLE_PAINT_BORDER;
                if (paint->alpha) state->border_layers[layer].has_alpha = true;
                else state->border_layers[layer].has_color = true;
            }
            if (target == 2) sync_layer1_border(state);
            if (target < 4) {
                disable_image_fill_layer(state, target);
                if (target < 2) disable_image_fill_layer(state, 1 - target);
            }
        }
    }
    mark_rgba_needed(state);
}

static bool restore_style_paint(RenderContext *state, int target, bool alpha)
{
    const struct ass_style_extension *patch = state->extension_defaults;
    if (!patch || state->style_extension_parse)
        return false;
    for (int i = 0; i < patch->n_paints; i++) {
        const StylePaintDefault *paint = &patch->paints[i];
        if (paint->target != target || paint->alpha != alpha)
            continue;
        if (target == STYLE_PAINT_GLOBAL) {
            state->positioned_alpha_mask = state->default_style.positioned_alpha_mask;
        } else if (target >= STYLE_PAINT_BOX) {
            if (target == STYLE_PAINT_WAITING)
                state->secondary_outline.color = state->default_style.secondary_outline_color;
            apply_style_paint(state, paint);
        } else {
            // Effective defaults include the actor's sparse appearance patch.
            GradientValues *vector;
            MangetsuGradientLayer *rich;
            style_paint_slots(state, target, alpha, &vector, &rich);
            const GradientValues *v = target < 4 ? &state->default_style.gradient.layer[target] :
                target >= STYLE_PAINT_BORDER ? &state->default_style.border_layers[target - STYLE_PAINT_BORDER].gradient : NULL;
            const MangetsuGradientState *g = &state->default_style.mangetsu_gradient;
            int layer = target >= STYLE_PAINT_BORDER ? target - STYLE_PAINT_BORDER : 0;
            const MangetsuGradientLayer *r = target == 2 || target >= STYLE_PAINT_BORDER ?
                (alpha ? &g->border_alpha[layer] : &g->border[layer]) :
                (alpha ? &g->alpha[target] : &g->layer[target]);
            *rich = *r;
            if (rich->active) rich->segment_id = ++state->mangetsu_gradient_next_id;
            if (vector && v) {
                if (alpha) copy_gradient_alpha(vector, v);
                else copy_gradient_color(vector, v);
            }
            if (target == 2) sync_layer1_border(state);
        }
        if (target < 4) {
            disable_image_fill_layer(state, target);
            if (target < 2) disable_image_fill_layer(state, 1 - target);
        }
        if (!alpha && target < STYLE_PAINT_BOX) {
            if (target >= STYLE_PAINT_BORDER) replace_cycle_border_paint(state, target - STYLE_PAINT_BORDER, 1);
            else replace_cycle_base_paint(state, target, -1, 1);
        }
        mark_rgba_needed(state);
        return true;
    }
    return false;
}

static void apply_box_gradient_tag(RenderContext *state, NumberedBorderTag tag,
                                   int layer, struct arg *args, int nargs,
                                   struct arg inline_arg, char *name_end,
                                   char *tag_end, double pwr, bool nested)
{
    state->box_paint_dirty = true;
    BorderLayerState *border = &state->box_border_layers[layer];
    bool alpha = tag == BORDER_TAG_BOX_VALPHA ||
                 tag == BORDER_TAG_BOX_ALPHA_GRADIENT;
    bool vector = tag == BORDER_TAG_BOX_VCOLOR || tag == BORDER_TAG_BOX_VALPHA;
    if (vector && *name_end != '(' && inline_arg.start && inline_arg.start < inline_arg.end)
        return;
    if (*name_end == '(' && (tag_end <= name_end + 1 || tag_end[-1] != ')'))
        return;
    MangetsuGradientLayer *dst = alpha ? &state->box_border_alpha[layer] :
                                        &state->box_border_color[layer];
    uint32_t solid = alpha ? (border->has_alpha ? _a(border->color) : _a(state->c[3])) :
                            (border->has_color ? border->color : state->c[3]);
    if (vector) {
        if (!nargs) {
            if (!nested && restore_style_paint(state, STYLE_PAINT_BOX + layer, alpha))
                return;
            if (!nested) {
                ass_mangetsu_gradient_layer_reset(dst);
                if (alpha)
                    ass_gradient_values_disable_alpha(&border->gradient, solid, pwr);
                else
                    ass_gradient_values_disable_color(&border->gradient, solid, pwr);
            }
            return;
        }
        if (nargs > 4)
            return;
        uint32_t colors[4];
        uint8_t alphas[4];
        for (int i = 0; i < nargs; i++) {
            uint32_t value;
            if (alpha ? !parse_ass_alpha_arg_strict(args[i], &value) :
                        !parse_ass_color_arg(args[i], &value))
                return;
            colors[i] = value;
            alphas[i] = value;
        }
        if (pwr <= 0)
            return;
        ass_mangetsu_gradient_layer_reset(dst);
        if (alpha)
            ass_gradient_values_apply_alpha(&border->gradient, alphas, nargs, pwr);
        else
            ass_gradient_values_apply_color(&border->gradient, colors, nargs, pwr);
    } else {
        struct arg raw = inline_arg;
        if (*name_end == '(') {
            if (tag_end <= name_end + 1 || tag_end[-1] != ')')
                return;
            raw = (struct arg) {name_end + 1, tag_end};
            if (raw.end > raw.start && raw.end[-1] == ')')
                raw.end--;
        }
        if (!raw.start || raw.start == raw.end || parse_mangetsu_gradient_reset_arg(raw)) {
            if (!nested && restore_style_paint(state, STYLE_PAINT_BOX + layer, alpha))
                return;
            if (!nested)
                ass_mangetsu_gradient_layer_reset(dst);
            return;
        }
        MangetsuGradientLayer parsed;
        if (alpha ? !parse_mangetsu_alpha_gradient_raw_args(state, raw.start, raw.end, &parsed, true) :
                    !parse_mangetsu_gradient_raw_args(state, raw.start, raw.end, &parsed, true))
            return;
        if (nested) {
            double width = gradient_slide_width(state, STYLE_PAINT_BOX + layer, alpha);
            if (width >= 0 ?
                    !(pwr > 0) || !set_gradient_slide(state, dst, &parsed, &border->gradient,
                                                     solid, width, pwr, alpha, STYLE_PAINT_BOX + layer) :
                    !transform_mangetsu_gradient_layer(state, dst, &parsed, solid, pwr, alpha))
                return;
        } else {
            *dst = parsed;
            dst->segment_id = ++state->mangetsu_gradient_next_id;
        }
        if (alpha)
            ass_gradient_values_disable_alpha(&border->gradient, solid, 1);
        else
            ass_gradient_values_disable_color(&border->gradient, solid, 1);
    }
    mark_rgba_needed(state);
}

static void apply_numbered_border_tag(RenderContext *state,
                                      NumberedBorderTag tag, int layer,
                                      struct arg *args, int nargs,
                                      struct arg inline_arg,
                                      char *name_end, char *tag_end,
                                      double pwr, bool nested)
{
    if ((unsigned) layer >= ASS_BORDER_LAYERS_MAX)
        return;
    if ((tag == BORDER_TAG_COLOR_GRADIENT || tag == BORDER_TAG_ALPHA_GRADIENT) &&
            ((*name_end == '(' && (tag_end <= name_end + 1 || tag_end[-1] != ')')) ||
             !valid_vector_gradient_args(args, nargs, tag == BORDER_TAG_ALPHA_GRADIENT)))
        return;
    /* Numbered vector tags historically ignore inline hex arguments. Do not
     * let a malformed NEW decimal spelling become an empty-argument reset. */
    if (tag == BORDER_TAG_ALPHA_GRADIENT && inline_arg.start) {
        struct arg decimal = inline_arg;
        trim_arg_inline(&decimal);
        uint32_t value;
        if (decimal.start < decimal.end && *decimal.start == '$' &&
                !parse_decimal_alpha_arg(decimal, &value))
            return;
    }
    struct arg arg = (inline_arg.start && inline_arg.start < inline_arg.end) ? inline_arg :
        (nargs ? args[0] : (struct arg) { NULL, NULL });

    if (!arg.start && !nested && pwr > 0 &&
            (tag == BORDER_TAG_COLOR_GRADIENT || tag == BORDER_TAG_ALPHA_GRADIENT) &&
            restore_style_paint(state, style_border_target(layer), tag == BORDER_TAG_ALPHA_GRADIENT))
        return;

    switch (tag) {
    case BORDER_TAG_SECONDARY_COLOR: {
        if (!layer) {
            struct arg values[1];
            int count = arg.start ? 1 : 0;
            if (count) values[0] = arg;
            apply_secondary_outline_color(state, values, count, pwr, nested);
        } else if (!arg.start) {
            const KaraokeBorderColors *defaults = &state->default_style.secondary_border;
            uint32_t bit = 1u << layer;
            state->secondary_border.set = (state->secondary_border.set & ~bit) |
                                          (defaults->set & bit);
            state->secondary_border.color[layer] = defaults->color[layer];
        } else {
            uint32_t color;
            if (!parse_ass_color_arg(arg, &color))
                return;
            uint32_t current = state->secondary_border.set & (1u << layer) ?
                state->secondary_border.color[layer] : state->border_layers[layer].color;
            change_color(&current, color, pwr);
            if (pwr > 0) {
                state->secondary_border.color[layer] = current;
                state->secondary_border.set |= 1u << layer;
            }
        }
        break;
    }
    case BORDER_TAG_BOX_VCOLOR:
    case BORDER_TAG_BOX_VALPHA:
    case BORDER_TAG_BOX_GRADIENT:
    case BORDER_TAG_BOX_ALPHA_GRADIENT:
        apply_box_gradient_tag(state, tag, layer, args, nargs, inline_arg,
                               name_end, tag_end, pwr, nested);
        break;
    case BORDER_TAG_BOX_SIZE:
    case BORDER_TAG_BOX_COLOR:
    case BORDER_TAG_BOX_ALPHA:
        apply_box_border_tag(state, tag, layer, arg, pwr, nested);
        break;
    case BORDER_TAG_BLUR:
    case BORDER_TAG_BE: {
        BorderLayerState *border = &state->border_layers[layer];
        if (!arg.start) {
            if (tag == BORDER_TAG_BLUR)
                border->has_blur = false;
            else
                border->has_be = false;
            break;
        }
        NumericOperand operand;
        if (!parse_numeric_operand(state, arg, NUM_NONNEGATIVE, true, &operand))
            return;
        if (tag == BORDER_TAG_BLUR) {
            double current = border->has_blur ? border->blur : state->blur_x;
            double target = resolve_numeric_operand(operand, current);
            if (!isfinite(target))
                return;
            double val = current * (1 - pwr) + target * pwr;
            border->blur = FFMIN(FFMAX(val, 0), BLUR_MAX_RADIUS);
            border->has_blur = true;
        } else {
            double current = border->has_be ? border->be : state->be;
            double target = resolve_numeric_operand(operand, current);
            if (!isfinite(target))
                return;
            int32_t val = dtoi32(current * (1 - pwr) + target * pwr + 0.5);
            border->be = FFMIN(FFMAX(val, 0), MAX_BE);
            border->has_be = true;
        }
        break;
    }
    case BORDER_TAG_SIZE:
    case BORDER_TAG_SIZE_X:
    case BORDER_TAG_SIZE_Y: {
        NumericOperand operand;
        if (!arg.start) {
            const BorderLayerState *def =
                &state->default_style.border_layers[layer];
            set_border_layer_size_pair(state, layer,
                                       tag != BORDER_TAG_SIZE_Y,
                                       tag != BORDER_TAG_SIZE_X,
                                       def->size_x, def->size_y, pwr);
            break;
        } else if (!parse_numeric_operand(state, arg, NUM_NONNEGATIVE, true, &operand)) {
            return;
        }
        const BorderLayerState *border = &state->border_layers[layer];
        double x = resolve_numeric_operand(operand, border->size_x);
        double y = resolve_numeric_operand(operand, border->size_y);
        if (!isfinite(x) || !isfinite(y))
            return;
        set_border_layer_size_pair(state, layer,
                                   tag != BORDER_TAG_SIZE_Y,
                                   tag != BORDER_TAG_SIZE_X,
                                   x, y, pwr);
        break;
    }
    case BORDER_TAG_COLOR: {
        uint32_t val;
        if (nested && arg.start && parse_ass_color_arg(arg, &val) &&
                gradient_slide_width(state, style_border_target(layer), false) >= 0) {
            uint32_t old = mangetsu_solid_color_for_target(
                state, MANGETSU_GRADIENT_TARGET_BORDER, layer);
            if (slide_gradient_to_solid(state, style_border_target(layer), false,
                                        old, val, pwr, true))
                break;
        }
        if (layer == 0) {
            if (arg.start) {
                if (!parse_ass_color_arg(arg, &val))
                    return;
                change_color(&state->c[2], val, pwr);
                ass_gradient_disable_color(&state->gradient, 2,
                                           state->c[2], pwr);
            } else {
                change_color(&state->c[2],
                             state->default_style.c[2], 1);
                copy_gradient_color(&state->gradient.layer[2],
                                    &state->default_style.gradient.layer[2]);
            }
            if (pwr >= 1.0)
                disable_image_fill_layer(state, 2);
            if (!nested && pwr > 0.0)
                disable_mangetsu_border_gradient_layer(state, 0);
            sync_layer1_border(state);
        } else {
            BorderLayerState *border = &state->border_layers[layer];
            if (arg.start) {
                if (!parse_ass_color_arg(arg, &val))
                    return;
                default_extra_border_color(state, layer);
                change_color(&border->color, val, pwr);
                ass_gradient_values_disable_color(&border->gradient,
                                                  border->color, pwr);
                border->has_color = true;
            } else {
                const BorderLayerState *def =
                    &state->default_style.border_layers[layer];
                border->color = (def->color & 0xFFFFFF00u) |
                                _a(border->color);
                copy_gradient_color(&border->gradient, &def->gradient);
                border->has_color = def->has_color;
            }
            if (!nested && pwr > 0.0)
                disable_mangetsu_border_gradient_layer(state, layer);
        }
        replace_cycle_border_paint(state, layer, pwr);
        if (!arg.start && !nested && pwr > 0)
            restore_style_paint(state, style_border_target(layer), false);
        break;
    }
    case BORDER_TAG_ALPHA: {
        uint32_t val;
        if (nested && arg.start && parse_ass_alpha_arg_strict(arg, &val) &&
                gradient_slide_width(state, style_border_target(layer), true) >= 0) {
            uint32_t old = mangetsu_solid_alpha_for_target(
                state, MANGETSU_GRADIENT_TARGET_BORDER_ALPHA, layer);
            if (slide_gradient_to_solid(state, style_border_target(layer), true,
                                        old, val, pwr, true))
                break;
        }
        if (layer == 0) {
            if (arg.start) {
                if (!parse_ass_alpha_arg_strict(arg, &val))
                    return;
                change_alpha(&state->c[2], val, pwr);
            } else {
                change_alpha(&state->c[2],
                             _a(state->default_style.c[2]), 1);
            }
            ass_gradient_disable_alpha(&state->gradient, 2,
                                       _a(state->c[2]), pwr);
            if (!nested && pwr > 0.0)
                disable_mangetsu_border_alpha_gradient_layer(state, 0);
            sync_layer1_border(state);
        } else {
            BorderLayerState *border = &state->border_layers[layer];
            if (arg.start) {
                if (!parse_ass_alpha_arg_strict(arg, &val))
                    return;
                default_extra_border_color(state, layer);
                change_alpha(&border->color, val, pwr);
                ass_gradient_values_disable_alpha(&border->gradient,
                                                  _a(border->color), pwr);
                border->has_alpha = true;
            } else {
                const BorderLayerState *def =
                    &state->default_style.border_layers[layer];
                border->color = (border->color & 0xFFFFFF00u) |
                                _a(def->color);
                ass_gradient_values_disable_alpha(&border->gradient,
                                                  _a(border->color), pwr);
                border->has_alpha = def->has_alpha;
            }
            if (!nested && pwr > 0.0)
                disable_mangetsu_border_alpha_gradient_layer(state, layer);
        }
        if (!arg.start && !nested && pwr > 0)
            restore_style_paint(state, style_border_target(layer), true);
        break;
    }
    case BORDER_TAG_POSITIONED_GRADIENT:
        apply_mangetsu_positioned_gradient_tag(
            state, MANGETSU_GRADIENT_TARGET_BORDER, layer,
            name_end, tag_end, pwr, nested);
        break;
    case BORDER_TAG_MANGETSU_GRADIENT:
        apply_mangetsu_gradient_tag(state, MANGETSU_GRADIENT_TARGET_BORDER,
                                    layer, name_end, tag_end,
                                    args, nargs, inline_arg, pwr, nested);
        break;
    case BORDER_TAG_MANGETSU_ALPHA_GRADIENT:
        apply_mangetsu_gradient_tag(state,
                                    MANGETSU_GRADIENT_TARGET_BORDER_ALPHA,
                                    layer, name_end, tag_end,
                                    args, nargs, inline_arg, pwr, nested);
        break;
    case BORDER_TAG_COLOR_GRADIENT:
        if (layer == 0) {
            if (nargs) {
                uint32_t vals[4];
                int cnt = FFMIN(nargs, 4);
                for (int i = 0; i < cnt; i++)
                    vals[i] = parse_color_tag(args[i]);
                disable_mangetsu_border_gradient_layer(state, 0);
                ass_gradient_apply_color(&state->gradient, 2, vals, cnt, pwr);
                disable_image_fill_layer(state, 2);
                mark_rgba_needed(state);
            } else {
                if (pwr > 0.0)
                    disable_mangetsu_border_gradient_layer(state, 0);
                ass_gradient_disable_color(&state->gradient, 2,
                                           state->c[2], pwr);
            }
            sync_layer1_border(state);
        } else {
            BorderLayerState *border = &state->border_layers[layer];
            default_extra_border_color(state, layer);
            if (nargs) {
                uint32_t vals[4];
                int cnt = FFMIN(nargs, 4);
                for (int i = 0; i < cnt; i++)
                    vals[i] = parse_color_tag(args[i]);
                disable_mangetsu_border_gradient_layer(state, layer);
                ass_gradient_values_apply_color(&border->gradient,
                                                vals, cnt, pwr);
                border->has_color = true;
                mark_rgba_needed(state);
            } else {
                if (pwr > 0.0)
                    disable_mangetsu_border_gradient_layer(state, layer);
                ass_gradient_values_disable_color(&border->gradient,
                                                  border->color, pwr);
            }
        }
        replace_cycle_border_paint(state, layer, pwr);
        break;
    case BORDER_TAG_ALPHA_GRADIENT: {
        uint8_t alpha_vals[4];
        if (!parse_vector_alpha_args(args, nargs, alpha_vals))
            return;
        if (layer == 0) {
            if (nargs) {
                int cnt = FFMIN(nargs, 4);
                disable_mangetsu_border_alpha_gradient_layer(state, 0);
                ass_gradient_apply_alpha(&state->gradient, 2, alpha_vals, cnt, pwr);
                disable_image_fill_layer(state, 2);
                mark_rgba_needed(state);
            } else {
                if (pwr > 0.0)
                    disable_mangetsu_border_alpha_gradient_layer(state, 0);
                ass_gradient_disable_alpha(&state->gradient, 2,
                                           _a(state->c[2]), pwr);
            }
            sync_layer1_border(state);
        } else {
            BorderLayerState *border = &state->border_layers[layer];
            default_extra_border_color(state, layer);
            if (nargs) {
                int cnt = FFMIN(nargs, 4);
                disable_mangetsu_border_alpha_gradient_layer(state, layer);
                ass_gradient_values_apply_alpha(&border->gradient,
                                                alpha_vals, cnt, pwr);
                border->has_alpha = true;
                mark_rgba_needed(state);
            } else {
                if (pwr > 0.0)
                    disable_mangetsu_border_alpha_gradient_layer(state, layer);
                ass_gradient_values_disable_alpha(&border->gradient,
                                                  _a(border->color), pwr);
            }
        }
        break;
    }
    default:
        break;
    }
}

/**
 * \brief find style by name as in \r
 * \param track track
 * \param name style name
 * \param len style name length
 * \return style in track->styles
 * Returns NULL if no style has the given name.
 */
static ASS_Style *lookup_style_strict(ASS_Track *track, char *name, size_t len)
{
    int i;
    for (i = track->n_styles - 1; i >= 0; --i) {
        if (strncmp(track->styles[i].Name, name, len) == 0 &&
            track->styles[i].Name[len] == '\0')
            return track->styles + i;
    }
    ass_msg(track->library, MSGL_WARN,
            "[%p]: Warning: no style named '%.*s' found",
            track, (int) len, name);
    return NULL;
}

static int append_karaoke_segment(RenderContext *state, Effect effect_type,
                                  int64_t start, int64_t end)
{
    TextInfo *text_info = &state->text_info;
    if (text_info->n_karaoke_segments >= text_info->max_karaoke_segments) {
        int new_max = text_info->max_karaoke_segments ?
            2 * text_info->max_karaoke_segments : 8;
        if (new_max <= text_info->max_karaoke_segments ||
                !ASS_REALLOC_ARRAY(text_info->karaoke_segments, new_max)) {
            state->karaoke_alloc_failed = true;
            return -1;
        }
        text_info->max_karaoke_segments = new_max;
    }

    int index = text_info->n_karaoke_segments++;
    text_info->karaoke_segments[index] = (KaraokeSegment) {
        .start = start,
        .end = end,
        .effect_type = effect_type,
    };
    return index;
}

static void apply_karaoke_reset_tag(RenderContext *state, double value)
{
    int32_t timing = dtoi32(value);
    state->effect_skip_timing = timing;
    state->effect_timing = 0;
    state->reset_effect = true;

    state->karaoke_cursor = timing;
    state->karaoke_segment = !state->karaoke_timeline_enabled ||
                             state->karaoke_effect_type == EF_NONE ? -1 :
        append_karaoke_segment(state, state->karaoke_effect_type,
                               timing, timing);
    if (state->karaoke_only_parse)
        state->karaoke_tag_serial++;
}

static void apply_karaoke_duration_tag(RenderContext *state,
                                       Effect effect_type, double value)
{
    state->effect_type = effect_type;
    state->effect_skip_timing += (uint32_t) state->effect_timing;
    state->effect_timing = dtoi32(value * 10);

    int64_t start = state->karaoke_cursor;
    int64_t end = start + state->effect_timing;
    state->karaoke_segment = state->karaoke_timeline_enabled ?
        append_karaoke_segment(state, effect_type, start, end) : -1;
    state->karaoke_cursor = end;
    state->karaoke_effect_type = effect_type;
    if (state->karaoke_only_parse)
        state->karaoke_tag_serial++;
}

static void clear_karaoke_effects(GlyphInfo *glyphs, int length)
{
    for (int i = 0; i < length; i++)
        for (GlyphInfo *info = &glyphs[i]; info; info = info->next) {
            info->effect_type = EF_NONE;
            info->effect_timing = 0;
            info->karaoke_reverse = false;
            info->furi_base_karaoke = false;
        }
}

static void set_karaoke_boundary(GlyphInfo *glyphs, int start, int end,
                                  Effect effect_type, int32_t x,
                                  bool reverse)
{
    glyphs[start].starts_new_run = true;
    for (int i = start; i < end; i++) {
        for (GlyphInfo *info = &glyphs[i]; info; info = info->next) {
            info->effect_type = effect_type;
            info->effect_timing = x - (info->native_vertical ?
                                          info->pos.y : info->pos.x);
            info->karaoke_reverse = reverse;
            if (reverse) {
                uint32_t color = info->c[0];
                info->c[0] = info->c[1];
                info->c[1] = color;
            }
        }
    }
}

static void vertical_karaoke_bounds(const GlyphInfo *start,
                                    const GlyphInfo *end,
                                    int32_t *top, int32_t *bottom)
{
    bool ruby = false;
    *top = INT_MAX;
    *bottom = INT_MIN;
    for (const GlyphInfo *root = start; root < end; root++) {
        ruby |= root->is_furi || root->is_furi_base;
        if (root->skip)
            continue;
        *top = FFMIN(*top, root->pos.y);
        int64_t edge = (int64_t) root->pos.y + root->cluster_advance.y;
        edge = FFMAX(INT_MIN, FFMIN(edge, INT_MAX));
        *bottom = FFMAX(*bottom, (int32_t) edge);
    }
    /* Ruby projection spans visible native ink, rather than horizontal
     * baselines repurposed as Y origins. Ordinary vertical ASS karaoke keeps
     * its established cell-boundary contract. */
    int32_t ink_top = INT_MAX, ink_bottom = INT_MIN;
    for (const GlyphInfo *root = start; ruby && root < end; root++) {
        if (root->skip)
            continue;
        for (const GlyphInfo *g = root; g; g = g->next) {
            if (g->bbox.x_min >= g->bbox.x_max || g->bbox.y_min >= g->bbox.y_max)
                continue;
            int32_t y0 = g->curved_angle == -90.0 ? g->bbox.x_min : g->bbox.y_min;
            int32_t y1 = g->curved_angle == -90.0 ? g->bbox.x_max : g->bbox.y_max;
            int64_t lo = (int64_t) g->pos.y + y0;
            int64_t hi = (int64_t) g->pos.y + y1;
            ink_top = FFMIN(ink_top, (int32_t) FFMAX(INT_MIN, FFMIN(lo, INT_MAX)));
            ink_bottom = FFMAX(ink_bottom, (int32_t) FFMAX(INT_MIN, FFMIN(hi, INT_MAX)));
        }
    }
    if (ruby && ink_top < ink_bottom) {
        *top = ink_top;
        *bottom = ink_bottom;
    }
    if (*top == INT_MAX)
        *top = *bottom = 0;
}

static inline bool arg_equals(struct arg arg, const char *value)
{
    size_t length = (size_t) (arg.end - arg.start);
    return strlen(value) == length && !memcmp(arg.start, value, length);
}

static void apply_karaoke_segment(RenderContext *state, GlyphInfo *glyphs,
                                  int start, int end, int segment_index)
{
    KaraokeSegment *segment =
        &state->text_info.karaoke_segments[segment_index];
    int64_t now = state->renderer->time - state->event->Start;
    int32_t x;
    bool reverse = false;
    if (now < segment->start) {
        x = -100000000;
    } else if (segment->effect_type != EF_KARAOKE_KF ||
               now >= segment->end || segment->end <= segment->start) {
        x = 100000000;
    } else {
        GlyphInfo *first = &glyphs[start];
        GlyphInfo *last = &glyphs[end - 1];
        while (first < last && first->skip)
            first++;
        while (first < last && last->skip)
            last--;
        bool vertical = first->native_vertical;
        int32_t x_start = vertical ? first->pos.y : first->pos.x;
        int32_t x_end = vertical ? last->pos.y + last->cluster_advance.y :
                                 last->pos.x + last->advance.x;
        if (vertical)
            vertical_karaoke_bounds(glyphs + start, glyphs + end,
                                    &x_start, &x_end);
        if (!vertical && first->karaoke_rtl) {
            x_start = INT_MAX;
            x_end = INT_MIN;
            for (int i = start; i < end; i++) {
                if (glyphs[i].skip)
                    continue;
                for (GlyphInfo *info = &glyphs[i]; info;
                     info = info->next) {
                    int32_t edge = info->pos.x + info->advance.x;
                    x_start = FFMIN(x_start, FFMIN(info->pos.x, edge));
                    x_end = FFMAX(x_end, FFMAX(info->pos.x, edge));
                }
            }
        }
        double progress = (double) (now - segment->start) /
                          (segment->end - segment->start);
        double frz = fmod(glyphs[start].frz, 360);
        reverse = !vertical &&
                  (first->karaoke_rtl ^ (frz > 90 && frz < 270));
        if (reverse)
            progress = 1 - progress;
        x = x_start + ass_lrint((x_end - x_start) * progress);
    }
    set_karaoke_boundary(glyphs, start, end, segment->effect_type, x,
                          reverse);
}

static bool is_internal_furi_base(TextInfo *text_info,
                                  const GlyphInfo *info)
{
    return info->is_furi_base && info->furi_group >= 0 &&
           info->furi_group < text_info->n_furi_groups &&
           text_info->furi_groups[info->furi_group].has_internal_karaoke;
}

static void process_karaoke_glyph_list(RenderContext *state,
                                       GlyphInfo *glyphs, int length,
                                       bool main_text)
{
    TextInfo *text_info = &state->text_info;
    int i = 0;
    while (i < length) {
        int segment = glyphs[i].karaoke_segment;
        bool excluded = main_text &&
                        is_internal_furi_base(text_info, &glyphs[i]);
        if (segment < 0 || segment >= text_info->n_karaoke_segments ||
                excluded) {
            i++;
            continue;
        }

        int line = glyphs[i].line;
        int end = i + 1;
        while (end < length &&
               glyphs[end].karaoke_segment == segment &&
               glyphs[end].line == line &&
               !(main_text &&
                 is_internal_furi_base(text_info, &glyphs[end])))
            end++;
        apply_karaoke_segment(state, glyphs, i, end, segment);
        if (end < length)
            glyphs[end].starts_new_run = true;
        i = end;
    }
}

static void process_furi_base_karaoke(RenderContext *state,
                                      FuriGroup *group)
{
    if (!group->owns_base || !group->has_internal_karaoke ||
            !group->n_karaoke_regions ||
            group->base_len <= 0 || group->base_width <= 0)
        return;

    TextInfo *text_info = &state->text_info;
    int start = group->base_start;
    int end = start + group->base_len;
    if (group->n_karaoke_regions == 1) {
        int segment = group->karaoke_regions[0].segment;
        apply_karaoke_segment(state, text_info->glyphs, start, end, segment);
        if (end < text_info->length)
            text_info->glyphs[end].starts_new_run = true;
        return;
    }

    bool vertical = text_info->native_vertical;
    int32_t x_start = text_info->glyphs[start].pos.x;
    int32_t x_end_vertical;
    if (vertical)
        vertical_karaoke_bounds(text_info->glyphs + start,
            text_info->glyphs + end, &x_start, &x_end_vertical);
    int32_t x_end = vertical ? x_end_vertical : x_start + group->base_width;
    double frz = fmod(text_info->glyphs[start].frz, 360);
    bool reverse = !vertical && frz > 90 && frz < 270;
    text_info->glyphs[start].starts_new_run = true;
    for (int i = start; i < end; i++) {
        for (GlyphInfo *info = &text_info->glyphs[i]; info;
             info = info->next) {
            /* Keep a single combined base bitmap, but defer its karaoke
             * semantics to the shaped visual regions at render time.  The
             * marker below is deliberately separate from effect_type so each
             * region retains and applies its real \k/\kf/\ko effect. */
            info->effect_type = EF_NONE;
            info->effect_timing = 0;
            info->furi_base_karaoke = true;
            info->furi_base_reverse = reverse;
            info->furi_base_start = x_start - (vertical ? info->pos.y : info->pos.x);
            info->furi_base_end = x_end - (vertical ? info->pos.y : info->pos.x);
        }
    }
    if (end < text_info->length)
        text_info->glyphs[end].starts_new_run = true;
}

static void process_unified_karaoke_effects(RenderContext *state)
{
    TextInfo *text_info = &state->text_info;
    clear_karaoke_effects(text_info->glyphs, text_info->length);
    for (int i = 0; i < text_info->n_furi_groups; i++) {
        FuriGroup *group = &text_info->furi_groups[i];
        clear_karaoke_effects(group->glyphs, group->length);
    }

    process_karaoke_glyph_list(state, text_info->glyphs,
                               text_info->length, true);
    for (int i = 0; i < text_info->n_furi_groups; i++) {
        FuriGroup *group = &text_info->furi_groups[i];
        process_karaoke_glyph_list(state, group->glyphs,
                                   group->length, false);
        process_furi_base_karaoke(state, group);
    }
}

/**
 * \brief Parse style override tags.
 * \param p string to parse
 * \param end end of string to parse, which must be '}', ')', or the first
 *            of a number of spaces immediately preceding '}' or ')'
 * \param pwr multiplier for some tag effects (comes from \t tags)
 */
/* Return true for a recognized pattern tag, including malformed ones: they
 * must not fall through to similarly named legacy tags. */
static bool parse_text_pattern_tag(RenderContext *state, char *name,
                                   char *name_end, struct arg *args, int nargs,
                                   bool parenthesized, bool nested, double pwr)
{
    char *s = name;
    int face = 0, border = -1;
    if (s < name_end && *s >= '1' && *s <= '9') {
        int n = *s++ - '0';
        if (s < name_end && *s == 'b') {
            s++;
            if (n > ASS_BORDER_LAYERS_MAX)
                return false;
            border = n - 1;
        } else if (n <= 3) {
            face = n - 1;
        } else {
            return false;
        }
    }
    if (border < 0 && name_end - s == 4 && !strncmp(s, "scyc", 4)) {
        face = 1;
        s++;
    }
    if (name_end - s == 3 && !strncmp(s, "cyc", 3)) {
        if (nested || !parenthesized || nargs < 2 ||
                nargs > ASS_CYCLE_COLORS_MAX + 1)
            return true;
        int32_t mode;
        if (!parse_int32_arg_strict(args[0], &mode) ||
                (mode != 1 && mode != 2))
            return true;
        uint32_t colors[ASS_CYCLE_COLORS_MAX];
        for (int i = 1; i < nargs; i++)
            if (!parse_ass_color_arg_strict(args[i], &colors[i - 1]))
                return true;
        CyclePalette *palette = malloc(sizeof(*palette) +
                                       (nargs - 1) * sizeof(uint32_t));
        if (!palette)
            return true;
        palette->next = state->cycle_palettes;
        palette->count = nargs - 1;
        memcpy(palette->colors, colors, (nargs - 1) * sizeof(uint32_t));
        state->cycle_palettes = palette;
        CyclePaint paint = {
            .mode = mode,
            .serial = ++state->pattern_cycle_serial,
            .palette = palette,
        };
        if (border >= 0) {
            default_extra_border_color(state, border);
            ass_gradient_values_disable_color(
                &state->border_layers[border].gradient,
                state->border_layers[border].color, 1.0);
            disable_mangetsu_border_gradient_layer(state, border);
            state->pattern.cycle_border[border] = paint;
        } else {
            ass_gradient_disable_color(&state->gradient, face,
                                       state->c[face], 1.0);
            if (face == 2) {
                disable_mangetsu_border_gradient_layer(state, 0);
                sync_layer1_border(state);
            } else {
                disable_mangetsu_gradient_layer(state, face);
            }
            disable_image_fill_layer(state, face);
            state->pattern.cycle_face[face] = paint;
        }
        state->pattern.has_cycle = true;
        state->event_has_cycle = true;
        return true;
    }
    if (border < 0 && face == 0 && name_end - s >= 4 &&
            !strncmp(s, "zpol", 4)) {
        if (name_end - s == 4 ||
                (name_end - s == 5 && (s[4] == '0' || s[4] == '1'))) {
            if (!nested) {
                state->pattern.propagate_polka =
                    name_end - s == 4 || s[4] == '1';
                if (state->pattern.propagate_polka)
                    mark_rgba_needed(state);
            }
            return true;
        }
    }
    /* The extra-border spacing spelling is Nbsp, while its color and size
     * spellings are Nbpc and Nbps. */
    if (border >= 0 && name_end - s >= 2 && !strncmp(s, "sp", 2)) {
        s += 2;
        PolkaPaint *paint = &state->pattern.polka_border[border];
        struct arg value = {s, name_end};
        double number;
        if (value.start < value.end &&
                parse_double_arg_strict(value, &number) &&
                isfinite(number) && number <= 10000) {
            if (number < 0)
                number = 0;
            paint->spacing = paint->spacing * (1 - pwr) + number * pwr;
            paint->has_spacing = true;
            paint->explicit_layer = true;
            mark_rgba_needed(state);
        }
        return true;
    }
    const char *suffix = border >= 0 ? "bp" : "pol";
    size_t prefix_len = strlen(suffix);
    if ((size_t) (name_end - s) < prefix_len ||
            strncmp(s, suffix, prefix_len))
        return false;
    s += prefix_len;
    int kind;
    if (s < name_end && *s == 'c') { kind = 0; s++; }
    else if (s < name_end && *s == 's') { kind = 1; s++; }
    else return false;
    if (kind == 1 && s < name_end && *s == 'p') { kind = 2; s++; }
    struct arg value = parenthesized ?
        (nargs == 1 ? args[0] : (struct arg) {NULL, NULL}) :
        (struct arg) {s, name_end};
    if (!value.start || value.start == value.end)
        return true;
    PolkaPaint *paint = border >= 0 ?
        &state->pattern.polka_border[border] :
        &state->pattern.polka_face[face];
    if (kind == 0) {
        uint32_t color;
        if (!parse_ass_color_arg_strict(value, &color))
            return true;
        if (!paint->has_color)
            paint->color = color;
        else
            change_color(&paint->color, color, pwr);
        paint->has_color = true;
    } else {
        double number;
        if (!parse_double_arg_strict(value, &number) ||
                !isfinite(number) || number > 10000)
            return true;
        if (number < 0)
            number = 0;
        double *target = kind == 1 ? &paint->size : &paint->spacing;
        *target = *target * (1 - pwr) + number * pwr;
        if (kind == 1) paint->has_size = true;
        else paint->has_spacing = true;
    }
    paint->explicit_layer = true;
    mark_rgba_needed(state);
    return true;
}

/* A tuple is published atomically: malformed input never changes one side's
 * stored preset or the other side. Use the ordinary ASS color/alpha parsers. */
static bool parse_chat_side_style(struct arg *args, int nargs,
                                  ChatSideStyle *style)
{
    if (!nargs) {
        *style = (ChatSideStyle) {0};
        return true;
    }
    if (nargs != 12)
        return false;
    ChatSideStyle parsed = {.enabled = true};
    const int color_args[] = {0, 2, 9, 4, 6};
    const int alpha_args[] = {1, 3, 10, 5, 7};
    uint32_t *colors[] = {&parsed.c[0], &parsed.c[1], &parsed.c[2],
                          &parsed.bubble.fill, &parsed.bubble.border};
    for (int i = 0; i < 5; i++) {
        uint32_t color, alpha;
        if (!parse_ass_color_arg_strict(args[color_args[i]], &color) ||
            !parse_ass_alpha_arg_strict(args[alpha_args[i]], &alpha))
            return false;
        *colors[i] = (color & 0xFFFFFF00u) | alpha;
    }
    if (!parse_double_arg_strict(args[8], &parsed.bubble.border_size) ||
        !parse_double_arg_strict(args[11], &parsed.outline_size) ||
        !isfinite(parsed.bubble.border_size) || !isfinite(parsed.outline_size))
        return false;
    parsed.bubble.border_size = FFMINMAX(parsed.bubble.border_size, 0.0, 10000.0);
    parsed.outline_size = FFMINMAX(parsed.outline_size, 0.0, 10000.0);
    *style = parsed;
    return true;
}

void ass_apply_chat_side_style(RenderContext *state, int side)
{
    const ChatSideStyle *style = &state->chat_side[side];
    if (!style->enabled)
        return;
    for (int i = 0; i < 3; i++) {
        /* Match \c, \2c and \bc, but a side's name color must not alias the
         * scene-wide header color. Alpha and paint replacement use the same
         * helpers as the individual chat tags. */
        change_color(&state->c[i], style->c[i], 1.0);
        ass_gradient_disable_color(&state->gradient, i, state->c[i], 1.0);
        if (i == 2)
            disable_mangetsu_border_gradient_layer(state, 0);
        else
            disable_mangetsu_gradient_layer(state, i);
        disable_image_fill_layer(state, i);
        replace_cycle_base_paint(state, i, -1, 1.0);
        if (i == 2)
            apply_all_border_alpha(state, _a(style->c[i]), 1.0, false);
        else {
            change_alpha(&state->c[i], _a(style->c[i]), 1.0);
            ass_gradient_disable_alpha(&state->gradient, i, _a(state->c[i]), 1.0);
            disable_mangetsu_alpha_gradient_layer(state, i);
        }
    }
    state->chat_bubble = style->bubble;
    state->border_x = state->border_y = style->outline_size;
    sync_layer1_border(state);
}

typedef struct {
    const char *name;
    size_t fields[3];
    bool integer;
    bool signed_value;
} StyleExtensionTag;

#define EXT_OFFSET(field) offsetof(RenderContext, field)
#define EXT_TAG(name, field, integer, sign) \
    {name, {EXT_OFFSET(field), SIZE_MAX, SIZE_MAX}, integer, sign}
static const StyleExtensionTag style_extension_tags[] = {
    EXT_TAG("fshp", fshp, false, true),
    EXT_TAG("ortho", ortho, true, false),
    EXT_TAG("q", wrap_style, true, false),
    EXT_TAG("ta", inherited_line_alignment, true, false),
    EXT_TAG("vert", native_vertical, true, false),
    EXT_TAG("vtype", vertical_profile, true, false),
    EXT_TAG("vdir", vertical_direction, true, false),
    EXT_TAG("vsp", vertical_spacing, false, true),
    EXT_TAG("vcolsp", vertical_column_spacing, false, true),
    {"furim", {EXT_OFFSET(furi_margin_x), EXT_OFFSET(furi_margin_y), SIZE_MAX}, false, true},
    {"furis", {EXT_OFFSET(furi_scale_x), EXT_OFFSET(furi_scale_y), SIZE_MAX}, false, false},
    EXT_TAG("furisx", furi_scale_x, false, false),
    EXT_TAG("furisy", furi_scale_y, false, false),
    EXT_TAG("furifsp", furi_hspacing, false, true),
    EXT_TAG("furistyle", furi_style, true, false),
    EXT_TAG("furiplaceauto", furi_place_auto, true, false),
    EXT_TAG("furichangepos", furi_change_pos, true, false),
    EXT_TAG("furiap", furi_auto_placement, true, false),
    EXT_TAG("furi", furi_enabled, true, false),
    EXT_TAG("boxr", box_corner_radius, false, false),
    EXT_TAG("box", bs4_box_mode, true, false),
};
#undef EXT_TAG
#undef EXT_OFFSET

static bool style_extension_border_allowed(NumberedBorderTag tag)
{
    return tag == BORDER_TAG_SIZE || tag == BORDER_TAG_SIZE_X ||
           tag == BORDER_TAG_SIZE_Y || tag == BORDER_TAG_COLOR ||
           tag == BORDER_TAG_ALPHA || tag == BORDER_TAG_SECONDARY_COLOR || tag == BORDER_TAG_BLUR ||
           tag == BORDER_TAG_BE || tag == BORDER_TAG_BOX_SIZE ||
           tag == BORDER_TAG_BOX_COLOR || tag == BORDER_TAG_BOX_ALPHA;
}

static NumberedBorderTag style_extension_border_tag(char *p, char *end,
                                                    int *layer,
                                                    struct arg *inline_arg)
{
    NumberedBorderTag tag = parse_numbered_border_tag(p, end, layer, inline_arg);
    static const char *const names[] = {"bbs", "bbc", "bba"};
    static const NumberedBorderTag tags[] = {
        BORDER_TAG_BOX_SIZE, BORDER_TAG_BOX_COLOR, BORDER_TAG_BOX_ALPHA};
    for (int i = 0; i < 3 && tag == BORDER_TAG_NONE; i++) {
        if (tag_name_matches(p, end, names[i])) {
            tag = tags[i];
            *layer = 0;
            *inline_arg = (struct arg) {p + 3, end};
        }
    }
    return tag;
}

static const StyleExtensionTag *find_style_extension_tag(char *p, char *end)
{
    for (size_t i = 0; i < sizeof(style_extension_tags) / sizeof(*style_extension_tags); i++)
        if (tag_name_matches(p, end, style_extension_tags[i].name))
            return &style_extension_tags[i];
    return NULL;
}

typedef struct {
    int target;
    bool alpha, vector, positioned;
} StylePaintTag;

static bool style_paint_tag(char *p, char *end, StylePaintTag *out)
{
    rskip_spaces(&end, p);
    *out = (StylePaintTag) {0};
    if (end - p == 9 && !memcmp(p, "pgrdalpha", 9)) {
        out->target = STYLE_PAINT_GLOBAL; out->alpha = out->positioned = true;
        return true;
    }
    if ((end - p == 4 && !memcmp(p, "3svc", 4)) ||
            (end - p == 5 && !memcmp(p, "3sgrd", 5))) {
        out->target = STYLE_PAINT_WAITING; out->vector = end - p == 4;
        return true;
    }
    int layer;
    MangetsuGradientTarget target;
    struct arg arg = {0};
    if (parse_mangetsu_positioned_gradient_tag(p, end, &layer, &target)) {
        out->target = target == MANGETSU_GRADIENT_TARGET_BORDER ? style_border_target(layer) : layer;
        out->positioned = true;
        return true;
    }
    if (parse_mangetsu_fill_gradient_tag(p, end, &layer, &target, &arg)) {
        // Only the exact family name is accepted by metadata, never a suffix.
        if (arg.start != arg.end) return false;
        out->target = layer == 2 ? 2 : layer;
        out->alpha = target == MANGETSU_GRADIENT_TARGET_ALPHA;
        return true;
    }
    NumberedBorderTag border = parse_numbered_border_tag(p, end, &layer, &arg);
    if (arg.start && arg.start != end) return false;
    switch (border) {
    case BORDER_TAG_COLOR_GRADIENT: case BORDER_TAG_ALPHA_GRADIENT:
    case BORDER_TAG_MANGETSU_GRADIENT: case BORDER_TAG_MANGETSU_ALPHA_GRADIENT:
    case BORDER_TAG_POSITIONED_GRADIENT:
        out->target = style_border_target(layer);
        out->alpha = border == BORDER_TAG_ALPHA_GRADIENT || border == BORDER_TAG_MANGETSU_ALPHA_GRADIENT;
        out->vector = border == BORDER_TAG_COLOR_GRADIENT || border == BORDER_TAG_ALPHA_GRADIENT;
        out->positioned = border == BORDER_TAG_POSITIONED_GRADIENT;
        return true;
    case BORDER_TAG_BOX_VCOLOR: case BORDER_TAG_BOX_VALPHA:
    case BORDER_TAG_BOX_GRADIENT: case BORDER_TAG_BOX_ALPHA_GRADIENT:
        out->target = STYLE_PAINT_BOX + layer;
        out->alpha = border == BORDER_TAG_BOX_VALPHA || border == BORDER_TAG_BOX_ALPHA_GRADIENT;
        out->vector = border == BORDER_TAG_BOX_VCOLOR || border == BORDER_TAG_BOX_VALPHA;
        return true;
    default: break;
    }
    // Existing unnumbered box-border aliases target layer 1.
    if ((end - p == 4 && (!memcmp(p, "bbvc", 4) || !memcmp(p, "bbva", 4) || !memcmp(p, "bbga", 4))) ||
            (end - p == 5 && !memcmp(p, "bbgrd", 5))) {
        out->target = STYLE_PAINT_BOX;
        out->alpha = p[3] == 'a';
        out->vector = p[2] == 'v';
        return true;
    }
    char *q = p;
    int channel = read_decimal_digit(&q, end);
    if (channel < 0) { channel = 1; q = p; }
    if (channel < 1 || channel > 4 || end - q != 2 || q[0] != 'v' ||
            (q[1] != 'c' && q[1] != 'a')) return false;
    out->target = channel - 1;
    out->alpha = q[1] == 'a'; out->vector = true;
    return true;
}

/* Compile only at load time, using the same numeric/vector/stop parsers as
 * inline paint. Invalid/reset declarations do not reserve a source slot. */
static void compile_style_paint(RenderContext *state, const StylePaintTag *tag,
                                char *name_end, char *end, struct arg *args,
                                int nargs, bool has_backslash)
{
    struct ass_style_extension_builder *builder = state->style_extension_parse;
    for (int i = 0; i < builder->n_paints; i++)
        if (builder->paints[i].target == tag->target && builder->paints[i].alpha == tag->alpha)
            return;
    if (has_backslash || *name_end != '(' || end <= name_end + 1 || end[-1] != ')')
        goto invalid;
    if (end == name_end + 2) return; // an empty reset isn't a gradient source
    StylePaintDefault paint = {.target = tag->target, .alpha = tag->alpha, .vector = tag->vector};
    if (tag->vector) {
        if (nargs < 1 || nargs > 4) goto invalid;
        uint32_t colors[4]; uint8_t alphas[4];
        if (tag->alpha && tag->target < STYLE_PAINT_BOX) {
            if (!parse_vector_alpha_args(args, nargs, alphas)) goto invalid;
        } else for (int i = 0; i < nargs; i++) {
            uint32_t value;
            if (tag->alpha ? !parse_ass_alpha_arg_strict(args[i], &value) :
                             !parse_ass_color_arg_strict(args[i], &value)) goto invalid;
            colors[i] = value; alphas[i] = value;
        }
        if (tag->alpha) ass_gradient_values_apply_alpha(&paint.value.corners, alphas, nargs, 1);
        else ass_gradient_values_apply_color(&paint.value.corners, colors, nargs, 1);
    } else {
        struct arg raw = {name_end + 1, end - 1};
        if (parse_mangetsu_gradient_reset_arg(raw)) return;
        bool border = border_paint_target(tag->target);
        bool valid = tag->positioned ? parse_mangetsu_positioned_gradient_raw_args(state, raw.start, raw.end, &paint.value.gradient, tag->alpha, border) :
            tag->alpha ? parse_mangetsu_alpha_gradient_raw_args(state, raw.start, raw.end, &paint.value.gradient, border) :
                         parse_mangetsu_gradient_raw_args(state, raw.start, raw.end, &paint.value.gradient, border);
        if (!valid) goto invalid;
    }
    builder->paints[builder->n_paints++] = paint;
    apply_style_paint(state, &paint);
    return;
invalid:
    ass_msg(state->renderer->library, MSGL_V, "Ignoring malformed mangetsu-style gradient");
}

static int box_padding_axis(char *p, char *end)
{
    if (tag_name_matches(p, end, "boxpx")) return 1;
    if (tag_name_matches(p, end, "boxpy")) return 2;
    if (tag_name_matches(p, end, "boxp")) return 0;
    return -1;
}

enum { DEC_GRADIENT = DEC_BORDER_ALPHA + 1, DEC_SEPARATE, DEC_LAYER, DEC_EXTEND };

static int decoration_tag(const char *p, const char *end, const char **value)
{
    static const char *const names[] = {
        [DEC_THICKNESS] = "t", [DEC_OFFSET] = "y", [DEC_LEFT] = "pad",
        [DEC_RADIUS] = "rnd", [DEC_BORDER] = "bord", [DEC_SHADOW] = "shad",
        [DEC_BLUR] = "blur", [DEC_COLOR] = "c", [DEC_ALPHA] = "a",
        [DEC_BORDER_COLOR] = "bc", [DEC_BORDER_ALPHA] = "ba",
        [DEC_GRADIENT] = "grd", [DEC_SEPARATE] = "sep", [DEC_LAYER] = "layer",
        [DEC_EXTEND] = "le",
    };
    if (p == end || (*p != 'u' && *p != 's'))
        return -1;
    const char *first = ++p;
    while (p < end && (*p >= 'a' && *p <= 'z'))
        p++;
    size_t length = p - first;
    if (!length)
        return -1;
    for (int i = 0; i <= DEC_EXTEND; i++)
        if (names[i] && strlen(names[i]) == length && !memcmp(names[i], first, length)) {
            *value = p;
            return i;
        }
    return -1;
}

static bool style_extension_name_allowed(char *p, char *end)
{
    StylePaintTag paint;
    const char *value;
    if (decoration_tag(p, end, &value) >= 0)
        return true;
    // Read old metadata through the compatibility path only.
    if (tag_name_matches(p, end, "furipos"))
        return true;
    if (box_padding_axis(p, end) >= 0 || style_paint_tag(p, end, &paint) || find_style_extension_tag(p, end))
        return true;
    int layer;
    struct arg arg;
    return style_extension_border_allowed(style_extension_border_tag(p, end, &layer, &arg));
}

static DecorationNumber decoration_number(const DecorationSpec *spec, int property)
{
    if (spec->fields & (1u << property))
        return spec->numbers[property];
    return (DecorationNumber) {0, property == DEC_THICKNESS || property >= DEC_BORDER};
}

typedef struct {
    DecorationNumber number;
    ASS_Expression expression;
    bool dynamic, percent;
} DecorationOperand;

static bool decoration_operand(RenderContext *state, struct arg arg, int property,
                               DecorationNumber prior, DecorationOperand *out)
{
    trim_arg_inline(&arg);
    out->percent = property == DEC_THICKNESS && arg.end > arg.start && arg.end[-1] == '%';
    if (out->percent)
        arg.end--;
    if (state->style_extension_parse && ass_expr_candidate(arg.start, arg.end, false)) {
        out->dynamic = ass_expr_compile(arg.start, arg.end, false, &out->expression);
        return out->dynamic;
    }
    NumericOperand number;
    if (!parse_numeric_operand(state, arg, NUM_SIGNED, true, &number) || fabs(number.value) > 1000000)
        return false;
    if (out->percent) {
        if (number.relative || number.value < 0)
            return false;
        out->number.inherited = number.value / 100;
    } else if (number.relative) {
        out->number = prior;
        out->number.value += number.value;
    } else {
        if (number.value < 0 && property != DEC_OFFSET && property != DEC_LEFT &&
                property != DEC_RIGHT && property != DEC_SHADOW)
            return false;
        out->number.value = number.value;
    }
    return true;
}

static void store_decoration_expression(RenderContext *state, int kind, int property,
                                        const DecorationOperand *operand)
{
    struct ass_style_extension_builder *builder = state->style_extension_parse;
    if (!builder)
        return;
    int slot = 0;
    while (slot < builder->n_slide_expressions &&
           (builder->slide_expressions[slot].decoration != kind + 1 ||
            builder->slide_expressions[slot].property != property))
        slot++;
    if (operand->dynamic) {
        builder->slide_expressions[slot] = (StyleSlideExpression) {
            .offset = SIZE_MAX, .decoration = kind + 1, .property = property,
            .expression = operand->expression, .percent = operand->percent,
        };
        builder->n_slide_expressions += slot == builder->n_slide_expressions;
    } else if (slot < builder->n_slide_expressions) {
        builder->slide_expressions[slot] =
            builder->slide_expressions[--builder->n_slide_expressions];
    }
}

static uint32_t decoration_inherited_color(RenderContext *state, int property)
{
    switch (property) {
    case DEC_COLOR:
        return state->decoration_color_set ? state->decoration_color : state->c[0];
    case DEC_ALPHA:
        return state->decoration_alpha_set ? state->decoration_alpha : _a(state->c[0]);
    case DEC_BORDER_COLOR:
        return state->c[2];
    default:
        return _a(state->c[2]);
    }
}

static MangetsuGradientLayer decoration_inherited_gradient(RenderContext *state)
{
    if (state->mangetsu_gradient.layer[4].active)
        return state->mangetsu_gradient.layer[4];
    if (!state->decoration_color_set)
        return state->mangetsu_gradient.layer[0];
    return (MangetsuGradientLayer) {0};
}

static MangetsuGradientLayer decoration_inherited_alpha(RenderContext *state)
{
    if (state->mangetsu_gradient.alpha[4].active)
        return state->mangetsu_gradient.alpha[4];
    if (!state->decoration_alpha_set)
        return state->mangetsu_gradient.alpha[0];
    return (MangetsuGradientLayer) {0};
}

static bool apply_decoration_tag(RenderContext *state, int kind, int property,
                                  struct arg *args, int nargs,
                                  const char *name_end, char *tag_end,
                                  double pwr, bool nested)
{
    DecorationSpec *spec = &state->advanced_decoration[kind];
    const DecorationSpec *base = &state->default_decoration[kind];
    unsigned bit = 1u << property;
    const bool reset = !nargs;
    if (property == DEC_SEPARATE || property == DEC_LAYER) {
        if (nested || nargs > 1)
            return false;
        int32_t value = 0;
        if (!reset && (!parse_int32_arg_strict(args[0], &value) || value < 0 ||
                value > (property == DEC_LAYER ? 2 : 1)))
            return false;
        if (property == DEC_SEPARATE)
            spec->separate = reset ? base->separate : value;
        else
            spec->layer = reset ? base->layer : value;
        return true;
    }
    if (!(pwr > 0))
        return false;
    if (property < DEC_NUMBERS) {
        int count = property == DEC_LEFT ? 2 : 1;
        if (nargs > count)
            return false;
        DecorationOperand operand[2] = {0};
        for (int i = 0; i < count; i++) {
            int field = property + i;
            if (reset)
                operand[i].number = decoration_number(base, field);
            else if (!decoration_operand(state, args[i < nargs ? i : 0], field,
                                         decoration_number(spec, field), &operand[i]))
                return false;
        }
        for (int i = 0; i < count; i++) {
            int field = property + i;
            unsigned mask = 1u << field;
            store_decoration_expression(state, kind, field, &operand[i]);
            if (operand[i].dynamic)
                continue;
            DecorationNumber start = decoration_number(spec, field);
            spec->numbers[field] = (DecorationNumber) {
                calc_anim(operand[i].number.value, start.value, pwr),
                calc_anim(operand[i].number.inherited, start.inherited, pwr),
            };
            if (reset && pwr >= 1)
                spec->fields = (spec->fields & ~mask) | (base->fields & mask);
            else
                spec->fields |= mask;
        }
        return true;
    }
    if (property == DEC_GRADIENT) {
        if (!reset && (*name_end != '(' || tag_end <= name_end + 1 || tag_end[-1] != ')'))
            return false;
        MangetsuGradientLayer target;
        if (reset) {
            target = base->gradient;
        } else if (!parse_mangetsu_gradient_raw_args(state, (char *) name_end + 1,
                                                     tag_end - 1, &target, false)) {
            return false;
        }
        if (pwr >= 1) {
            spec->gradient = target;
            if (target.active)
                spec->gradient.segment_id = ++state->mangetsu_gradient_next_id;
        } else {
            uint32_t solid = spec->fields & (1u << DEC_COLOR) ?
                spec->colors[0] : decoration_inherited_color(state, DEC_COLOR);
            MangetsuGradientLayer current = spec->gradient;
            if (!current.active && !(spec->fields & (1u << DEC_COLOR)))
                current = decoration_inherited_gradient(state);
            if (!target.active) {
                target = (DecorationSpec) {0}.gradient;
                target.active = true;
                target.type = MANGETSU_GRADIENT_TYPE_LINEAR;
                target.n_stops = 1;
                target.stops[0].color = base->fields & (1u << DEC_COLOR) ?
                    base->colors[0] : decoration_inherited_color(state, DEC_COLOR);
            }
            if (!transform_mangetsu_gradient_layer(state, &current, &target, solid, pwr, false))
                return false;
            spec->gradient = current;
        }
        return true;
    }
    if (nargs > 1)
        return false;
    bool alpha = property == DEC_ALPHA || property == DEC_BORDER_ALPHA;
    unsigned index = property - DEC_COLOR;
    uint32_t inherit = decoration_inherited_color(state, property);
    uint32_t target;
    if (reset) {
        target = base->fields & bit ? base->colors[index] : inherit;
    } else if (!(alpha ? parse_decoration_alpha_arg(args[0], &target) :
                         parse_decoration_color_arg(args[0], &target))) {
        return false;
    }
    uint32_t start = spec->fields & bit ? spec->colors[index] : inherit;
    bool inherited = !(spec->fields & bit);
    spec->colors[index] = alpha ? mix_mangetsu_tag_alpha(start, target, pwr) :
        mix_mangetsu_tag_color(start, target, pwr);
    if (reset && pwr >= 1)
        spec->fields = (spec->fields & ~bit) | (base->fields & bit);
    else
        spec->fields |= bit;
    if (property == DEC_COLOR) {
        if (reset && pwr >= 1) {
            spec->gradient = base->gradient;
        } else if (pwr >= 1) {
            ass_mangetsu_gradient_layer_reset(&spec->gradient);
        } else {
            if (inherited && !spec->gradient.active)
                spec->gradient = decoration_inherited_gradient(state);
            MangetsuGradientLayer flat = spec->gradient;
            for (int i = 0; i < flat.n_stops; i++)
                flat.stops[i].color = target;
            if (flat.active)
                transform_mangetsu_gradient_layer(state, &spec->gradient, &flat, start, pwr, false);
        }
    } else if (property == DEC_ALPHA) {
        if (pwr >= 1) {
            ass_mangetsu_gradient_layer_reset(&spec->alpha_transition);
        } else {
            if (inherited && !spec->alpha_transition.active)
                spec->alpha_transition = decoration_inherited_alpha(state);
            MangetsuGradientLayer flat = spec->alpha_transition;
            for (int i = 0; i < flat.n_stops; i++)
                flat.stops[i].color = target;
            if (flat.active)
                transform_mangetsu_gradient_layer(state, &spec->alpha_transition, &flat, start, pwr, true);
        }
    }
    return true;
}

static bool transform_gradient_vector(RenderContext *state, int target, bool alpha,
                                      struct arg *args, int nargs, double pwr)
{
    double width = gradient_slide_width(state, target, alpha);
    if (width < 0 || !nargs || !valid_vector_gradient_args(args, nargs, alpha))
        return false;
    if (!(pwr > 0))
        return true;
    GradientValues *vector;
    MangetsuGradientLayer *gradient;
    if (target == STYLE_PAINT_WAITING) {
        init_secondary_outline_paint(state);
        vector = &state->secondary_outline.vector;
        gradient = &state->secondary_outline.gradient;
    } else {
        style_paint_slots(state, target, alpha, &vector, &gradient);
    }
    uint32_t solid;
    if (target == STYLE_PAINT_WAITING) {
        solid = state->secondary_outline.color;
    } else if (target >= STYLE_PAINT_BOX) {
        BorderLayerState *border = &state->box_border_layers[target - STYLE_PAINT_BOX];
        solid = (alpha ? border->has_alpha : border->has_color) ?
            border->color : state->c[3];
    } else if (target >= STYLE_PAINT_BORDER) {
        int layer = target - STYLE_PAINT_BORDER;
        default_extra_border_color(state, layer);
        solid = state->border_layers[layer].color;
    } else {
        solid = state->c[target];
    }

    GradientValues values;
    ass_gradient_values_reset(&values, solid);
    if (alpha) {
        uint8_t alphas[4];
        if (!parse_vector_alpha_args(args, nargs, alphas))
            return false;
        ass_gradient_values_apply_alpha(&values, alphas, FFMIN(nargs, 4), 1);
        solid = _a(solid);
    } else {
        uint32_t colors[4];
        for (int i = 0; i < FFMIN(nargs, 4); i++)
            colors[i] = parse_color_tag(args[i]);
        ass_gradient_values_apply_color(&values, colors, FFMIN(nargs, 4), 1);
    }
    MangetsuGradientLayer endpoint = gradient_vector_endpoint(&values, alpha);
    if (pwr >= 1)
        ass_mangetsu_gradient_layer_reset(gradient);
    else if (!set_gradient_slide(state, gradient, &endpoint, vector, solid, width, pwr, alpha, target))
        return true;

    if (target == STYLE_PAINT_WAITING) {
        state->secondary_outline.type = pwr >= 1 ? KARAOKE_OUTLINE_VECTOR :
                                                   KARAOKE_OUTLINE_GRADIENT;
    } else if (target >= STYLE_PAINT_BOX) {
        state->box_paint_dirty = true;
    } else {
        if (target < 4) {
            disable_image_fill_layer(state, target);
            if (target < 2)
                disable_image_fill_layer(state, 1 - target);
        }
        if (!alpha) {
            if (target >= STYLE_PAINT_BORDER)
                replace_cycle_border_paint(state, target - STYLE_PAINT_BORDER, pwr);
            else
                replace_cycle_base_paint(state, target, -1, pwr);
        }
    }
    if (pwr >= 1) {
        if (alpha)
            copy_gradient_alpha(vector, &values);
        else
            copy_gradient_color(vector, &values);
    }
    if (target == 2)
        sync_layer1_border(state);
    mark_rgba_needed(state);
    return true;
}

/* Validate metadata more strictly than historical inline tags, then let the
 * normal override parser perform the actual rendering-state updates. This also
 * records explicitly specified values equal to the native defaults. */
static bool prepare_style_extension_tag(RenderContext *state, char *p,
                                         char *name_end, char *tag_end,
                                         struct arg *args, int nargs,
                                         bool has_backslash)
{
    if (has_backslash || (*name_end == '(' && tag_end[-1] != ')'))
        return false;
    int padding_axis = box_padding_axis(p, name_end);
    if (padding_axis >= 0) {
        struct arg inline_arg = {p + (padding_axis ? 5 : 4), name_end};
        rskip_spaces(&inline_arg.end, inline_arg.start);
        bool has_inline = inline_arg.start < inline_arg.end;
        if (has_inline && nargs) return false;
        BoxPadding value;
        if (!parse_box_padding(state, &state->box_padding, padding_axis, name_end, tag_end,
                               has_inline ? &inline_arg : args, has_inline ? 1 : nargs, &value))
            return false;
        const size_t sides[] = {offsetof(RenderContext, box_padding.left), offsetof(RenderContext, box_padding.right),
                                offsetof(RenderContext, box_padding.top), offsetof(RenderContext, box_padding.bottom)};
        int first = padding_axis == 2 ? 2 : 0;
        for (int i = first; i < first + (padding_axis ? 2 : 4); i++)
            select_extension_field(state, sides[i], 0);
        return true;
    }
    const StyleExtensionTag legacy_furipos = {
        "furipos", {offsetof(RenderContext, furi_offset_x),
                     offsetof(RenderContext, furi_offset_y), SIZE_MAX}, false, true,
    };
    bool legacy_position = tag_name_matches(p, name_end, "furipos");
    const StyleExtensionTag *spec = legacy_position ? &legacy_furipos :
        find_style_extension_tag(p, name_end);
    int layer = -1;
    struct arg inline_arg = {NULL, NULL};
    NumberedBorderTag border = BORDER_TAG_NONE;
    if (spec)
        inline_arg = (struct arg) {p + strlen(spec->name), name_end};
    else
        border = style_extension_border_tag(p, name_end, &layer, &inline_arg);
    rskip_spaces(&inline_arg.end, inline_arg.start);
    bool has_inline = inline_arg.start < inline_arg.end;
    if (has_inline && nargs)
        return false;
    struct arg arg = has_inline ? inline_arg :
                     nargs ? args[0] : (struct arg) {NULL, NULL};
    uint32_t color;
    bool rgb = border == BORDER_TAG_COLOR || border == BORDER_TAG_BOX_COLOR ||
               border == BORDER_TAG_SECONDARY_COLOR;
    bool alpha = border == BORDER_TAG_ALPHA || border == BORDER_TAG_BOX_ALPHA;
    if (rgb || alpha) {
        if (nargs > 1 || (arg.start && (rgb ?
                !parse_ass_color_arg_strict(arg, &color) :
                !parse_ass_alpha_arg_strict(arg, &color))))
            return false;
    } else {
        int count = has_inline ? 1 : nargs;
        if (spec && !strcmp(spec->name, "ta") && count != 1)
            return false;
        if (spec && (!strcmp(spec->name, "fshp") || !strcmp(spec->name, "ortho")) && count > 1)
            return false;
        if (spec && (legacy_position || !strcmp(spec->name, "furim")) && count && count != 2)
            return false;
        for (int i = 0; i < count; i++) {
            struct arg value = has_inline ? inline_arg : args[i];
            if (spec && spec->integer) {
                int32_t number;
                if (!parse_int32_arg_strict(value, &number) ||
                        (!strcmp(spec->name, "furistyle") && (number < 0 || number > 2)) ||
                        (!strcmp(spec->name, "box") && number != 0 && number != 1) ||
                        (!strcmp(spec->name, "ortho") && number != 0 && number != 1))
                    return false;
                if ((!strcmp(spec->name, "q") && (number < 0 || number > 3)) ||
                    (!strcmp(spec->name, "ta") && (number < 1 || number > 9)) ||
                    (!strcmp(spec->name, "vert") && number != 0 && number != 1) ||
                    (!strcmp(spec->name, "vtype") && (number < 0 || number > 3)) ||
                    (!strcmp(spec->name, "vdir") && (number < 0 || number > 2)))
                    return false;
            } else {
                NumericOperand operand;
                NumericDomain domain = spec && spec->signed_value ? NUM_SIGNED : NUM_NONNEGATIVE;
                if (!parse_numeric_operand(state, value, domain, true, &operand))
                    return false;
                if (spec)
                    for (int axis = 0; axis < 2; axis++) {
                        if (spec->fields[axis] == SIZE_MAX)
                            break;
                        double current;
                        memcpy(&current, (unsigned char *) state + spec->fields[axis],
                               sizeof(current));
                        if (!isfinite(resolve_numeric_operand(operand, current)))
                            return false;
                    }
            }
        }
    }
    if (spec) {
        if (legacy_position)
            return true;
        for (int i = 0; i < 3; i++)
            if (spec->fields[i] != SIZE_MAX)
                select_extension_field(state, spec->fields[i], 0);
        return true;
    }
    if (border == BORDER_TAG_SECONDARY_COLOR) {
        select_extension_field(state, offsetof(RenderContext, secondary_border.set), 1u << layer);
        select_extension_field(state, offsetof(RenderContext, secondary_border.color) +
                               layer * sizeof(uint32_t), 0xFFFFFF00u);
        if (!layer) {
            select_extension_field(state, offsetof(RenderContext, secondary_outline.type), 0);
            select_extension_field(state, offsetof(RenderContext, secondary_outline.color), 0xFFFFFF00u);
        }
        return true;
    }
    bool box = border == BORDER_TAG_BOX_SIZE || border == BORDER_TAG_BOX_COLOR ||
               border == BORDER_TAG_BOX_ALPHA;
    size_t base = (box ? offsetof(RenderContext, box_border_layers) :
                        offsetof(RenderContext, border_layers)) + layer * sizeof(BorderLayerState);
#define SELECT_BORDER(member, mask) \
    select_extension_field(state, base + offsetof(BorderLayerState, member), mask)
    if (rgb || alpha) {
        SELECT_BORDER(color, rgb ? 0xFFFFFF00u : 0xFFu);
        if (rgb) SELECT_BORDER(has_color, 0);
        else SELECT_BORDER(has_alpha, 0);
        if (!box && !layer)
            select_extension_field(state, offsetof(RenderContext, c[2]),
                                   rgb ? 0xFFFFFF00u : 0xFFu);
    } else if (border == BORDER_TAG_BLUR || border == BORDER_TAG_BE) {
        if (border == BORDER_TAG_BLUR) {
            SELECT_BORDER(blur, 0);
            SELECT_BORDER(has_blur, 0);
        } else {
            SELECT_BORDER(be, 0);
            SELECT_BORDER(has_be, 0);
        }
    } else {
        if (border != BORDER_TAG_SIZE_Y) SELECT_BORDER(size_x, 0);
        if (border != BORDER_TAG_SIZE_X) SELECT_BORDER(size_y, 0);
        SELECT_BORDER(enabled, 0);
        if (!box && !layer) {
            if (border != BORDER_TAG_SIZE_Y)
                select_extension_field(state, offsetof(RenderContext, border_x), 0);
            if (border != BORDER_TAG_SIZE_X)
                select_extension_field(state, offsetof(RenderContext, border_y), 0);
        }
    }
#undef SELECT_BORDER
    return true;
}

static const ASS_FuriganaStyle *furigana_defaults(const RenderContext *state)
{
    return state->furi_defaults ? state->furi_defaults : &ass_native_furigana_style;
}

static char *parse_tags(RenderContext *state, char *p, char *end, double pwr,
                        bool nested, ColorcodeTag ***tail, const ColorcodeBlock *replay)
{
    ASS_Renderer *render_priv = state ? state->renderer : NULL;
    const ColorcodeTag *token = replay ? replay->tags : NULL;
    GradientSlideSettings saved_slide;
    bool restore_slide = false;
    for (char *q; replay ? token != NULL : p < end; p = q) {
        // Store one extra element to be able to detect excess arguments
        struct arg args[MAX_VALID_NARGS + 1];
        int nargs = 0;
        bool has_backslash_arg = false;
        bool balanced_args = true;
        int empty_args = 0;
        for (int i = 0; i <= MAX_VALID_NARGS; ++i)
            args[i].start = args[i].end = "";

        char *name_end, *slide_arg;
        double *slide_setting = NULL;
        if (replay) {
            p = token->name;
            q = token->end;
            name_end = token->name_end;
            nargs = token->nargs;
            empty_args = token->empty_args;
            has_backslash_arg = token->has_backslash_arg;
            balanced_args = token->balanced_args;
            memcpy(args, token->args, nargs * sizeof(*args));
            slide_arg = name_end;
            slide_setting = gradient_slide_tag(state, p, name_end, &slide_arg);
            token = token->next;
        } else {
            while (*p != '\\' && p != end)
                ++p;
            if (*p != '\\')
                break;
            ++p;
            if (p != end)
                skip_spaces(&p);

            q = p;
            while (*q != '(' && *q != '\\' && q != end)
                ++q;
            if (q == p)
                continue;

            name_end = q;
            slide_arg = name_end;
            if (!tail)
                slide_setting = gradient_slide_tag(state, p, name_end, &slide_arg);

            // Reject whole unsupported tags, including nested transforms, before
            // any early handler can interpret them or execute their child tags.
            if (!tail && state->style_extension_parse && !slide_setting &&
                    !style_extension_name_allowed(p, name_end)) {
                if (*q == '(') {
                    int depth = 1;
                    for (q++; q < end && depth; q++) {
                        if (*q == '(') depth++;
                        else if (*q == ')') depth--;
                    }
                }
                ass_msg(render_priv->library, MSGL_V,
                        "Ignoring unsupported mangetsu-style tag: %.*s",
                        (int) (name_end - p), p);
                continue;
            }

            if (!tail && state->chat_side_only_parse &&
                !chat_structural_name_is(p, name_end, "msgleft") &&
                !chat_structural_name_is(p, name_end, "msgright")) {
                if (*q == '(') {
                    int depth = 1;
                    for (q++; q < end && depth; q++) {
                        if (*q == '(') depth++;
                        else if (*q == ')') depth--;
                    }
                }
                continue;
            }

            /* Scroll lists bypass the legacy bounded argument array. Consume the
             * complete tag even on failure, and publish state only after validation. */
            if (name_end - p >= 6 && !memcmp(p, "scroll", 6)) {
                char *scroll_end = name_end;
                while (scroll_end > p && (scroll_end[-1] == ' ' || scroll_end[-1] == '\t'))
                    scroll_end--;
                if (*q == '(') {
                    char *close = memchr(q + 1, ')', end - (q + 1));
                    if (!tail && scroll_end - p == 6 && close && !nested &&
                            !state->karaoke_only_parse && !state->colorcode_parse)
                        ass_scroll_start(state, q + 1, close);
                    q = close ? close + 1 : end;
                } else if (!tail && !nested && !state->karaoke_only_parse &&
                           !state->colorcode_parse) {
                    int32_t value;
                    if (scroll_end - p == 7 && p[6] == '0') {
                        state->scroll_id = 0;
                    } else if (name_end - p >= 8 && p[6] == 's' && p[7] == 'l') {
                        if (ass_scroll_integer(p + 8, name_end, &value) && value > 0) {
                            state->scroll_show_lines = value;
                            if (state->scroll_id)
                                state->scroll_contexts[state->scroll_id - 1].show_lines = value;
                        }
                    } else if (name_end - p >= 7 && p[6] == 't') {
                        if (ass_scroll_integer(p + 7, name_end, &value))
                            state->scroll_duration = value;
                    }
                }
                continue;
            }

            size_t name_len = name_end - p;
            bool is_transition = name_len == 1 && p[0] == 't';

            // Split parenthesized arguments. Do this for all tags and before
            // any non-parenthesized argument because that's what VSFilter does.
            if (*q == '(') {
                ++q;
                // Legacy argument splitting stops at the first close. A group
                // opener inside that first span opts into balanced splitting.
                char *first = q;
                if (!is_transition)
                    while (first < end && *first != '(' && *first != ')' && *first != '\\')
                        first++;
                bool grouped = !is_transition &&
                    ((first < end && *first == '(') ||
                     tag_name_matches(p, name_end, "furim"));
                const char *decoration_value;
                int decoration = decoration_tag(p, name_end, &decoration_value);
                grouped |= decoration >= 0 && decoration != DEC_EXTEND;
                if (is_transition || grouped) {
                    int depth = 1;
                    char *arg_start = q;
                    while (q != end && depth > 0) {
                        if (*q == '\\') {
                            has_backslash_arg = true;
                            if (grouped)
                                break;
                        }
                        if (*q == '(') {
                            depth++;
                        } else if (*q == ')') {
                            depth--;
                            if (depth == 0) {
                                int before = nargs;
                                push_arg(args, &nargs, arg_start, q);
                                empty_args += before == nargs;
                                ++q;
                                break;
                            }
                        } else if (*q == ',' && depth == 1) {
                            int before = nargs;
                            push_arg(args, &nargs, arg_start, q);
                            empty_args += before == nargs;
                            arg_start = q + 1;
                        }
                        ++q;
                    }
                    if (grouped && depth > 0)
                        continue;
                    balanced_args = depth == 0;
                    if (depth > 0 && arg_start < q)
                        push_arg(args, &nargs, arg_start, q);
                } else {
                    while (1) {
                        if (q != end)
                            skip_spaces(&q);

                        // Split on commas. If there is a backslash, ignore any
                        // commas following it and lump everything starting from
                        // the last comma, through the backslash and all the way
                        // to the end of the argument string into a single argument.

                        char *r = q;
                        while (*r != ',' && *r != '\\' && *r != ')' && r != end)
                            ++r;

                        if (*r == ',') {
                            push_arg(args, &nargs, q, r);
                            q = r + 1;
                        } else {
                            // Swallow the rest of the parenthesized string. This could
                            // be either a backslash-argument or simply the last argument.
                            if (*r == '\\') {
                                has_backslash_arg = true;
                                char *paren = memchr(r, ')', end - r);
                                if (paren)
                                    r = paren;
                                else
                                    r = end;
                            }
                            push_arg(args, &nargs, q, r);
                            q = r;
                            // The closing parenthesis could be missing.
                            if (q != end)
                                ++q;
                            break;
                        }
                    }
                }
            }

            if (tail) {
                size_t bytes = nargs * sizeof(*args);
                ColorcodeTag *tag = malloc(sizeof(*tag) + bytes);
                if (!tag)
                    return NULL;
                *tag = (ColorcodeTag) {
                    .name = p, .name_end = name_end, .end = q, .nargs = nargs,
                    .empty_args = empty_args, .has_backslash_arg = has_backslash_arg,
                    .balanced_args = balanced_args,
                };
                memcpy(tag->args, args, bytes);
                **tail = tag;
                *tail = &tag->next;
                continue;
            }
        }

        size_t name_len = name_end - p;
        if (slide_setting) {
            bool direction = slide_setting == &state->gradient_slide.direction.angle;
            if (!state->karaoke_only_parse && !state->chat_side_only_parse &&
                    (*name_end != '(' || (!direction && slide_arg == name_end))) {
                if (nested && !restore_slide) {
                    saved_slide = state->gradient_slide;
                    restore_slide = true;
                }
                if (direction)
                    apply_gradient_slide_direction(state, (struct arg) {slide_arg, name_end});
                else if (*name_end != '(')
                    apply_gradient_slide_setting(state, slide_setting,
                                                 (struct arg) {slide_arg, name_end});
                else if (q > name_end + 1 && q[-1] == ')' && !has_backslash_arg)
                    apply_gradient_slide_setting(state, slide_setting,
                                                 (struct arg) {name_end + 1, q - 1});
            }
            continue;
        }

        const char *decoration_value;
        int deco = decoration_tag(p, name_end, &decoration_value);
        if (deco >= 0 && deco != DEC_EXTEND) {
            if (state->karaoke_only_parse || state->chat_side_only_parse ||
                    (state->colorcode_parse && !state->style_extension_parse) || has_backslash_arg)
                continue;
            if (*name_end == '(') {
                if (!balanced_args || q <= name_end + 1 || q[-1] != ')' ||
                        (empty_args && nargs))
                    continue;
                while (decoration_value < name_end &&
                        (*decoration_value == ' ' || *decoration_value == '\t'))
                    decoration_value++;
                if (decoration_value != name_end)
                    continue;
            } else {
                push_arg(args, &nargs, (char *) decoration_value, name_end);
            }
            if (apply_decoration_tag(state, *p == 's', deco, args, nargs,
                                     name_end, q, pwr, nested)) {
                state->decoration_snapshot = NULL;
                if (!nested && !state->colorcode_parse)
                    ass_column_update_default(state, COLUMN_STYLE_ADVANCED_DECORATION);
            }
            continue;
        }
        StylePaintTag style_paint;
        if (state->style_extension_parse && style_paint_tag(p, name_end, &style_paint)) {
            compile_style_paint(state, &style_paint, name_end, q, args, nargs, has_backslash_arg);
            continue;
        }

        if (state->style_extension_parse &&
                !prepare_style_extension_tag(state, p, name_end, q, args, nargs,
                                             has_backslash_arg)) {
            ass_msg(render_priv->library, MSGL_V, "Ignoring malformed mangetsu-style tag");
            continue;
        }

#define tag(name) (mystrcmp(&p, (name)) && (push_arg(args, &nargs, p, name_end), 1))
#define complex_tag(name) mystrcmp(&p, (name))
#define column_default(fields) do { \
            if (!nested && !state->colorcode_parse) \
                ass_column_update_default(state, (fields)); \
        } while (0)

        /* New chat configuration is discrete, including receipt timing.
         * Consume outside chat as well so \readmark is not misread as \r. */
        bool left_style = chat_structural_name_is(p, name_end, "msgleft");
        bool right_style = chat_structural_name_is(p, name_end, "msgright");
        if (left_style || right_style) {
            if (state->chat_enabled && !nested && !state->karaoke_only_parse &&
                *name_end == '(' && q > name_end && q[-1] == ')' &&
                !has_backslash_arg) {
                int commas = 0;
                for (char *r = name_end + 1; r < q - 1; r++)
                    commas += *r == ',';
                if ((nargs == 12 && commas == 11) || (!nargs && !commas))
                    parse_chat_side_style(args, nargs, &state->chat_side[right_style]);
            }
            continue;
        }
        if (state->chat_side_only_parse)
            continue;
        if (tag_name_matches(p, name_end, "readmark") ||
            tag_name_matches(p, name_end, "readtime")) {
            if (state->chat_enabled && !nested && !state->karaoke_only_parse &&
                *name_end != '(') {
                bool mark = tag("readmark");
                if (!mark)
                    tag("readtime");
                int32_t value;
                if (nargs == 1 && parse_int32_arg_strict(args[0], &value) &&
                    value >= 0 && (!mark || value <= 2)) {
                    state->chat_receipt.enabled = true;
                    if (mark)
                        state->chat_receipt.mark = value;
                    else
                        state->chat_receipt.delay_ms = value;
                }
            }
            continue;
        }

        if (state->karaoke_only_parse) {
            if (state->column_group)
                continue;
            if (tag("kt")) {
                double val = nargs ? argtod(*args) * 10 : 0;
                apply_karaoke_reset_tag(state, val);
            } else if (tag("kf") || tag("K")) {
                double val = nargs ? argtod(*args) : 100;
                apply_karaoke_duration_tag(state, EF_KARAOKE_KF, val);
            } else if (tag("kO")) {
                double val = nargs ? argtod(*args) : 100;
                apply_karaoke_duration_tag(state, EF_KARAOKE_REVEAL, val);
            } else if (tag("ko")) {
                double val = nargs ? argtod(*args) : 100;
                apply_karaoke_duration_tag(state, EF_KARAOKE_KO, val);
            } else if (tag("k")) {
                double val = nargs ? argtod(*args) : 100;
                apply_karaoke_duration_tag(state, EF_KARAOKE, val);
            }
            continue;
        }

        /* Chat structure was normalized before glyph parsing. Consume these
         * exact names here so libass's prefix tags (notably \c and \m) cannot
         * reinterpret them as visual overrides. Outside chat, keep the old
         * parser behavior byte for byte. */
        if (state->chat_enabled &&
            (chat_structural_name_is(p, name_end, "chatmode1") ||
             chat_structural_name_is(p, name_end, "chatmode2") ||
             chat_structural_name_is(p, name_end, "chatmode3") ||
             chat_structural_name_is(p, name_end, "msgtitle") ||
             chat_structural_name_is(p, name_end, "msgm") ||
             chat_structural_name_is(p, name_end, "msgshowname0") ||
             chat_structural_name_is(p, name_end, "msgshowname1") ||
             chat_structural_name_is(p, name_end, "msgstartcount") ||
             chat_structural_name_is(p, name_end, "msgtime") ||
             chat_structural_name_is(p, name_end, "msganim") ||
             chat_structural_name_is(p, name_end, "msg")))
            continue;

        if ((size_t) (name_end - p) >= 9 && !memcmp(p, "pgrdalpha", 9)) {
            if (name_end - p == 9)
                apply_positioned_alpha_tag(state, name_end, q, pwr, nested);
            continue;
        }
        // New tags introduced in vsfilter 2.39
        int numbered_border_layer = -1;
        struct arg numbered_border_arg = { NULL, NULL };
        NumberedBorderTag numbered_border_tag =
            parse_numbered_border_tag(p, name_end, &numbered_border_layer,
                                      &numbered_border_arg);
        int mangetsu_fill_layer = -1;
        MangetsuGradientTarget mangetsu_fill_target =
            MANGETSU_GRADIENT_TARGET_COLOR;
        struct arg mangetsu_fill_arg = { NULL, NULL };
        bool mangetsu_fill_tag =
            parse_mangetsu_fill_gradient_tag(p, name_end,
                                             &mangetsu_fill_layer,
                                             &mangetsu_fill_target,
                                             &mangetsu_fill_arg);
        int mangetsu_positioned_layer = -1;
        MangetsuGradientTarget mangetsu_positioned_target =
            MANGETSU_GRADIENT_TARGET_COLOR;
        bool mangetsu_positioned_tag = parse_mangetsu_positioned_gradient_tag(
            p, name_end, &mangetsu_positioned_layer, &mangetsu_positioned_target);
        bool secondary_outline_color_tag =
            tag_name_matches(p, name_end, "3sc");
        bool secondary_outline_vector_tag =
            tag_name_matches(p, name_end, "3svc");
        bool secondary_outline_gradient_tag =
            tag_name_matches(p, name_end, "3sgrd");
        bool vector_color = secondary_outline_vector_tag ||
            tag_name_matches(p, name_end, "vc") || tag_name_matches(p, name_end, "1vc") ||
            tag_name_matches(p, name_end, "2vc") || tag_name_matches(p, name_end, "3vc") ||
            tag_name_matches(p, name_end, "4vc");
        bool vector_alpha = tag_name_matches(p, name_end, "va") ||
            tag_name_matches(p, name_end, "1va") || tag_name_matches(p, name_end, "2va") ||
            tag_name_matches(p, name_end, "3va") || tag_name_matches(p, name_end, "4va");
        if ((vector_color || vector_alpha) &&
                ((*name_end == '(' && (q <= name_end + 1 || q[-1] != ')')) ||
                 !valid_vector_gradient_args(args, nargs, vector_alpha)))
            continue;
        if (nested && *name_end == '(' && q > name_end + 1 && q[-1] == ')' &&
                (vector_color || vector_alpha ||
                 numbered_border_tag == BORDER_TAG_COLOR_GRADIENT ||
                 numbered_border_tag == BORDER_TAG_ALPHA_GRADIENT ||
                 numbered_border_tag == BORDER_TAG_BOX_VCOLOR ||
                 numbered_border_tag == BORDER_TAG_BOX_VALPHA ||
                 tag_name_matches(p, name_end, "bbvc") ||
                 tag_name_matches(p, name_end, "bbva")) &&
                style_paint_tag(p, name_end, &style_paint) && style_paint.vector &&
                transform_gradient_vector(state, style_paint.target, style_paint.alpha,
                                          args, nargs, pwr))
            continue;
        if (!state->colorcode_parse &&
            parse_text_pattern_tag(state, p, name_end, args, nargs,
                                   *name_end == '(' && q > name_end + 1 &&
                                   q[-1] == ')', nested, pwr)) {
            continue;
        } else if (numbered_border_tag == BORDER_TAG_IGNORE) {
            continue;
        } else if (numbered_border_tag != BORDER_TAG_NONE) {
            if (state->colorcode_parse && !state->style_extension_parse &&
                    !colorcode_numbered_border_tag_allowed(numbered_border_tag))
                continue;
            apply_numbered_border_tag(state, numbered_border_tag,
                                      numbered_border_layer, args, nargs,
                                      numbered_border_arg, name_end, q, pwr,
                                      nested);
        } else if (state->colorcode_parse && !state->style_extension_parse &&
                   !colorcode_tag_allowed(p, name_end)) {
            continue;
        } else if (secondary_outline_color_tag) {
            push_arg(args, &nargs, p + strlen("3sc"), name_end);
            apply_secondary_outline_color(state, args, nargs, pwr, nested);
        } else if (secondary_outline_vector_tag) {
            push_arg(args, &nargs, p + strlen("3svc"), name_end);
            apply_secondary_outline_vector(state, args, nargs, pwr);
        } else if (secondary_outline_gradient_tag) {
            push_arg(args, &nargs, p + strlen("3sgrd"), name_end);
            apply_secondary_outline_gradient(state, name_end, q, args, nargs,
                                             pwr, nested);
        } else if (tag("vert")) {
            /* Layout controls are fixed before the first visible event unit.
             * Recursive \t parsing and mid-event changes cannot reflow it. */
            if (!nested && !state->text_info.length) {
                int32_t value = nargs ? argtoi32(*args) : 0;
                if (value == 0 || value == 1) {
                    state->native_vertical = value != 0;
                    if (!state->style_extension_parse)
                        ass_update_font(state);
                }
            }
        } else if (tag("vts")) {
            /* Unlike event-wide vertical settings, VTS can change between
             * visible characters. Do not animate structural boundaries. */
            int32_t value;
            if (!nested && nargs == 1 &&
                    parse_int32_arg_strict(*args, &value)) {
                if (value == 0)
                    state->vertical_stop_group = 0;
                else if (value == 1 && !state->vertical_stop_group)
                    state->vertical_stop_group = state->text_info.length + 1;
            }
        } else if (tag("vtype")) {
            if (!nested && !state->text_info.length) {
                int32_t value = nargs ? argtoi32(*args) : 0;
                if (value >= 0 && value <= 3)
                    state->vertical_profile = value;
            }
        } else if (tag("vdir")) {
            if (!nested && !state->text_info.length) {
                int32_t value = nargs ? argtoi32(*args) : 0;
                if (value >= 0 && value <= 2)
                    state->vertical_direction = value;
            }
        } else if (tag("vcolsp")) {
            if (!nested && !state->text_info.length)
                state->vertical_column_spacing = nargs ?
                    numeric_argtod(state, *args, 0.0, NUM_SIGNED) : 0.0;
        } else if (tag("vsp")) {
            if (!nested && !state->text_info.length)
                state->vertical_spacing = nargs ?
                    numeric_argtod(state, *args, 0.0, NUM_SIGNED) : 0.0;
        } else if (tag("ctan")) {
            if (!nested && !state->curved_text_align) {
                int32_t value;
                if (nargs == 1 && parse_int32_arg_strict(*args, &value) &&
                        value >= 1 && value <= 9)
                    state->curved_text_align = value;
            }
        } else if (tag("wtan")) {
            if (!nested && !state->warp_text_alignment) {
                int32_t value;
                if (nargs == 1 && parse_int32_arg_strict(*args, &value) &&
                        value >= 1 && value <= 9)
                    state->warp_text_alignment = value;
            }
        } else if (tag("ctx")) {
            double target;
            if (nargs == 1 && numeric_arg_strict(state, *args, state->curved_text_x,
                                                  NUM_SIGNED, &target))
                state->curved_text_x = calc_anim(target,
                                                  state->curved_text_x, pwr);
        } else if (tag("cty")) {
            double target;
            if (nargs == 1 && numeric_arg_strict(state, *args, state->curved_text_y,
                                                  NUM_SIGNED, &target))
                state->curved_text_y = calc_anim(target,
                                                  state->curved_text_y, pwr);
        } else if (complex_tag("ct")) {
            /* Path morphing is deliberately not part of v1. */
            if (!nested && p == name_end && *name_end == '(' &&
                    !has_backslash_arg && nargs == 1)
                apply_curved_text_path(state, args[0]);
        } else if (tag("colsp")) {
            if (nargs) {
                double val;
                if (numeric_arg_strict(state, *args, ass_column_spacing(state),
                                       NUM_NONNEGATIVE, &val))
                    ass_column_set_spacing(state, val);
            }
        } else if (tag("colan")) {
            if (nargs) {
                int32_t val;
                if (parse_int32_arg_strict(*args, &val) && val >= 1 && val <= 9)
                    ass_column_set_align(state, val);
            }
        } else if (tag("col")) {
            if (nargs) {
                int32_t val;
                if (parse_int32_arg_strict(*args, &val) &&
                        val >= 0 && val <= MAX_COLUMN_GROUP)
                    ass_column_set_group(state, val);
            }
        } else if (tag("xbord")) {
            double val;
            if (nargs) {
                val = numeric_argtod(state, *args, state->border_x, NUM_NONNEGATIVE);
                val = state->border_x * (1 - pwr) + val * pwr;
                val = (val < 0) ? 0 : val;
            } else
                val = state->default_style.border_x;
            state->border_x = val;
            sync_layer1_border(state);
            column_default(COLUMN_STYLE_BORDER_X);
        } else if (tag("ybord")) {
            double val;
            if (nargs) {
                val = numeric_argtod(state, *args, state->border_y, NUM_NONNEGATIVE);
                val = state->border_y * (1 - pwr) + val * pwr;
                val = (val < 0) ? 0 : val;
            } else
                val = state->default_style.border_y;
            state->border_y = val;
            sync_layer1_border(state);
            column_default(COLUMN_STYLE_BORDER_Y);
        } else if (tag("xshad")) {
            state->box_paint_dirty = true;
            double val;
            if (nargs) {
                val = numeric_argtod(state, *args, state->shadow_x, NUM_SIGNED);
                val = state->shadow_x * (1 - pwr) + val * pwr;
            } else
                val = state->default_style.shadow_x;
            state->shadow_x = val;
            column_default(COLUMN_STYLE_SHADOW_X);
        } else if (tag("yshad")) {
            state->box_paint_dirty = true;
            double val;
            if (nargs) {
                val = numeric_argtod(state, *args, state->shadow_y, NUM_SIGNED);
                val = state->shadow_y * (1 - pwr) + val * pwr;
            } else
                val = state->default_style.shadow_y;
            state->shadow_y = val;
            column_default(COLUMN_STYLE_SHADOW_Y);
        } else if (tag("fax")) {
            double val;
            if (nargs) {
                val = numeric_argtod(state, *args, state->fax, NUM_SIGNED);
                state->fax =
                    val * pwr + state->fax * (1 - pwr);
            } else
                state->fax = 0.;
        } else if (tag("fay")) {
            double val;
            if (nargs) {
                val = numeric_argtod(state, *args, state->fay, NUM_SIGNED);
                state->fay =
                    val * pwr + state->fay * (1 - pwr);
            } else
                state->fay = 0.;
        } else if (complex_tag("rnds")) {
            struct arg value = nargs ? *args : (struct arg) {p, name_end};
            skip_spaces(&value.start);
            rskip_spaces(&value.end, value.start);
            int32_t seed = 0;
            if (value.start < value.end) {
                mystrtoi32(&value.start, 16, &seed);
                state->rnd_seed = ass_rnd_truncate(calc_anim(seed, state->rnd_seed, pwr));
            } else
                state->rnd_seed = 0;
        } else if (complex_tag("rndx")) {
            struct arg value = nargs ? *args : (struct arg) {p, name_end};
            state->rnd_x = parse_rnd_amplitude(value, state->rnd_x, pwr);
        } else if (complex_tag("rndy")) {
            struct arg value = nargs ? *args : (struct arg) {p, name_end};
            state->rnd_y = parse_rnd_amplitude(value, state->rnd_y, pwr);
        } else if (complex_tag("rndz")) {
            struct arg value = nargs ? *args : (struct arg) {p, name_end};
            state->rnd_z = parse_rnd_amplitude(value, state->rnd_z, pwr);
        } else if (complex_tag("rnd")) {
            struct arg value = nargs ? *args : (struct arg) {p, name_end};
            state->rnd_x = parse_rnd_amplitude(value, state->rnd_x, pwr);
            state->rnd_y = parse_rnd_amplitude(value, state->rnd_y, pwr);
            state->rnd_z = parse_rnd_amplitude(value, state->rnd_z, pwr);
        } else if (name_end - p == 6 && !memcmp(p, "mpersp", 6)) {
            if (*name_end != '(' || q <= name_end + 1 || q[-1] != ')' ||
                    has_backslash_arg || state->colorcode_parse || !(pwr > 0))
                continue;

            int slots = 1;
            for (char *arg = name_end + 1; arg < q - 1; arg++)
                slots += *arg == ',';
            if (nargs && (nargs != 8 || slots != 8))
                continue;
            if (!nargs && slots != 1)
                continue;

            ASS_DVector pins[4];
            bool valid = true;
            for (int i = 0; i < 4; i++) {
                double u = i == 1 || i == 2, v = i >= 2;
                if (nargs && (!parse_double_arg_strict(args[2 * i], &u) ||
                             !parse_double_arg_strict(args[2 * i + 1], &v))) {
                    valid = false;
                    break;
                }
                pins[i].x = calc_anim(u, state->perspective_pins[i].x, pwr);
                pins[i].y = calc_anim(v, state->perspective_pins[i].y, pwr);
                valid &= isfinite(pins[i].x) && isfinite(pins[i].y);
            }
            if (valid) {
                memcpy(state->perspective_pins, pins, sizeof(pins));
                state->perspective_set = true;
            }
        } else if (complex_tag("distort")) {
            if (*name_end != '(' || has_backslash_arg)
                continue;

            // ASS keeps its historical P1, P2, P3 order; P0 is appended.
            double current[8] = {
                state->distort.u1, state->distort.v1,
                state->distort.u2, state->distort.v2,
                state->distort.u3, state->distort.v3,
                state->distort.u0, state->distort.v0,
            };
            double target[8] = {0};
            char *raw_start = name_end + 1;
            char *raw_end = q;
            if (raw_start >= raw_end)
                continue;
            if (raw_end[-1] == ')')
                raw_end--;

            // Count raw slots: push_arg drops empty coordinates. Only the
            // new eight-slot form changes parsing; all other counts retain
            // the legacy six-slot parser (including its trailing comma).
            int slots = 1;
            for (char *scan = raw_start; scan < raw_end; scan++)
                slots += *scan == ',';
            int count = slots == 8 ? 8 : 6;
            char *ptr = raw_start;
            bool ok = true;
            for (int i = 0; i < count; i++) {
                if (ptr < raw_end)
                    skip_spaces(&ptr);
                char *next = memchr(ptr, ',', raw_end - ptr);
                if (i < count - 1 && !next) {
                    ok = false;
                    break;
                }
                char *tok_end = next ? next : raw_end;
                rskip_spaces(&tok_end, ptr);
                if (tok_end < ptr)
                    tok_end = ptr;
                if (tok_end == ptr)
                    target[i] = current[i];
                else
                    target[i] = numeric_argtod(state, (struct arg){ptr, tok_end}, current[i], NUM_SIGNED);
                ptr = next ? next + 1 : raw_end;
            }
            skip_spaces(&ptr);
            if (ptr != raw_end)
                ok = false;

            if (!ok)
                continue;

            state->distort_enabled = true;
            // The form is discrete, just like other nonnumeric override state:
            // select the target form even at pwr=0; only the pins interpolate.
            state->distort_extended = count == 8;
            state->distort.u1 = calc_anim(target[0], state->distort.u1, pwr);
            state->distort.v1 = calc_anim(target[1], state->distort.v1, pwr);
            state->distort.u2 = calc_anim(target[2], state->distort.u2, pwr);
            state->distort.v2 = calc_anim(target[3], state->distort.v2, pwr);
            state->distort.u3 = calc_anim(target[4], state->distort.u3, pwr);
            state->distort.v3 = calc_anim(target[5], state->distort.v3, pwr);
            // A six-slot target resets P0, or animates it toward (0,0).
            state->distort.u0 = calc_anim(target[6], state->distort.u0, pwr);
            state->distort.v0 = calc_anim(target[7], state->distort.v0, pwr);
        } else if (complex_tag("iclip")) {
            apply_clip_tag(state, "iclip", true, name_end, q, end, pwr);
        } else if (tag("blur")) {
            double target = state->default_style.blur_x;
            double target_y = state->default_style.blur_y;
            if (nargs)
                numeric_argtod_pair(state, *args, state->blur_x, state->blur_y,
                                    NUM_NONNEGATIVE, &target, &target_y);
            double val_x = state->blur_x * (1 - pwr) + target * pwr;
            double val_y = state->blur_y * (1 - pwr) + target_y * pwr;

            val_x = (val_x < 0) ? 0 : val_x;
            val_x = (val_x > BLUR_MAX_RADIUS) ? BLUR_MAX_RADIUS : val_x;
            val_y = (val_y < 0) ? 0 : val_y;
            val_y = (val_y > BLUR_MAX_RADIUS) ? BLUR_MAX_RADIUS : val_y;

            state->blur_x = val_x;
            state->blur_y = val_y;
            column_default(COLUMN_STYLE_BLUR);
        } else if (tag("xblur")) {
            double val;
            if (nargs) {
                val = numeric_argtod(state, *args, state->blur_x, NUM_NONNEGATIVE);
                val = state->blur_x * (1 - pwr) + val * pwr;
                val = (val < 0) ? 0 : val;
                val = (val > BLUR_MAX_RADIUS) ? BLUR_MAX_RADIUS : val;
            } else
                val = 0.0;
            state->blur_x = val;
        } else if (tag("yblur")) {
            double val;
            if (nargs) {
                val = numeric_argtod(state, *args, state->blur_y, NUM_NONNEGATIVE);
                val = state->blur_y * (1 - pwr) + val * pwr;
                val = (val < 0) ? 0 : val;
                val = (val > BLUR_MAX_RADIUS) ? BLUR_MAX_RADIUS : val;
            } else
                val = 0.0;
            state->blur_y = val;
            // ASS standard tags
        } else if (tag("scale")) {
            double target = 1.0;
            if (nargs) {
                if (!numeric_arg_strict(state, *args, state->object_scale * 100, NUM_NONNEGATIVE, &target))
                    continue;
                target /= 100.0;
                if (!isfinite(target))
                    continue;
                target = FFMAX(target, 0.0);
            }
            state->object_scale = calc_anim(target, state->object_scale, pwr);
        } else if (tag("fscx")) {
            double val;
            if (nargs) {
                val = numeric_argtod(state, *args, state->scale_x * 100, NUM_NONNEGATIVE) / 100;
                val = state->scale_x * (1 - pwr) + val * pwr;
                val = (val < 0) ? 0 : val;
            } else
                val = state->style->ScaleX;
            state->scale_x = val;
        } else if (tag("fscy")) {
            double val;
            if (nargs) {
                val = numeric_argtod(state, *args, state->scale_y * 100, NUM_NONNEGATIVE) / 100;
                val = state->scale_y * (1 - pwr) + val * pwr;
                val = (val < 0) ? 0 : val;
            } else
                val = state->style->ScaleY;
            state->scale_y = val;
        } else if (tag("fsc")) {
            if (nargs) {
                double val = numeric_argtod(state, *args, state->soft_scale * 100,
                                            NUM_NONNEGATIVE) / 100;
                val = state->soft_scale * (1 - pwr) + val * pwr;
                state->soft_scale = val < 0 ? 0 : val;
            } else {
                state->soft_scale = 1.0;
            }
        } else if (tag("furiplaceauto")) {
            state->furi_place_auto = nargs ? argtoi32(*args) != 0 :
                                     furigana_defaults(state)->place_auto;
        } else if (tag("furichangepos")) {
            if (nargs) {
                int mode = argtoi32(*args);
                state->furi_change_pos = mode == 2 ? FURI_POSITION_STRICT :
                    mode ? FURI_POSITION_BLOCK : FURI_POSITION_COMPACT;
            } else {
                state->furi_change_pos = furigana_defaults(state)->change_pos;
            }
        } else if (tag_name_matches(p, name_end, "furim")) {
            const ASS_FuriganaStyle *defaults = furigana_defaults(state);
            double x = defaults->margin_x;
            double y = defaults->margin_y;
            if (pwr > 0 && balanced_args && empty_args <= !nargs &&
                    (!nargs || (nargs == 2 &&
                     numeric_arg_strict(state, args[0], state->furi_margin_x, NUM_SIGNED, &x) &&
                     numeric_arg_strict(state, args[1], state->furi_margin_y, NUM_SIGNED, &y)))) {
                state->furi_margin_x = calc_anim(x, state->furi_margin_x, pwr);
                state->furi_margin_y = calc_anim(y, state->furi_margin_y, pwr);
                if (nargs || pwr >= 1)
                    state->furi_margin_set = nargs || defaults->margin_set;
            }
        } else if (complex_tag("furipos")) {
            if (!(pwr > 0))
                continue;
            if (!nargs) {
                const struct ass_style_extension *patch = state->extension_defaults;
                bool legacy = patch && patch->has_legacy_furi_pos;
                state->furi_offset_x = legacy ? patch->legacy_furi_pos.x : 0;
                state->furi_offset_y = legacy ? patch->legacy_furi_pos.y : 0;
                state->furi_offset_mode = legacy ? FURI_OFFSET_LEGACY : FURI_OFFSET_MARGIN;
            } else if (nargs == 2) {
                state->furi_offset_x =
                    state->furi_offset_x * (1 - pwr) +
                    numeric_argtod(state, args[0], state->furi_offset_x, NUM_SIGNED) * pwr;
                state->furi_offset_y =
                    state->furi_offset_y * (1 - pwr) +
                    numeric_argtod(state, args[1], state->furi_offset_y, NUM_SIGNED) * pwr;
                state->furi_offset_mode = state->style_extension_parse ?
                    FURI_OFFSET_LEGACY : FURI_OFFSET_MANUAL;
            }
        } else if (tag("furifsp")) {
            double val = nargs ? numeric_argtod(state, *args, state->furi_hspacing, NUM_SIGNED) :
                                 furigana_defaults(state)->hspacing;
            state->furi_hspacing =
                state->furi_hspacing * (1 - pwr) + val * pwr;
        } else if (tag("furistyle")) {
            int32_t val = nargs ? argtoi32(*args) : furigana_defaults(state)->style;
            if (val >= 0 && val <= 2)
                state->furi_style = val;
        } else if (tag("furisx")) {
            double val = nargs ? numeric_argtod(state, *args, state->furi_scale_x, NUM_NONNEGATIVE) :
                                 furigana_defaults(state)->scale_x;
            val = state->furi_scale_x * (1 - pwr) + val * pwr;
            state->furi_scale_x = val < 0 ? 0 : val;
        } else if (tag("furisy")) {
            double val = nargs ? numeric_argtod(state, *args, state->furi_scale_y, NUM_NONNEGATIVE) :
                                 furigana_defaults(state)->scale_y;
            val = state->furi_scale_y * (1 - pwr) + val * pwr;
            state->furi_scale_y = val < 0 ? 0 : val;
        } else if (tag("furis")) {
            double val = furigana_defaults(state)->scale_x;
            double val_y = furigana_defaults(state)->scale_y;
            if (nargs)
                numeric_argtod_pair(state, *args, state->furi_scale_x, state->furi_scale_y,
                                    NUM_NONNEGATIVE, &val, &val_y);
            double x = state->furi_scale_x * (1 - pwr) + val * pwr;
            double y = state->furi_scale_y * (1 - pwr) + val_y * pwr;
            state->furi_scale_x = x < 0 ? 0 : x;
            state->furi_scale_y = y < 0 ? 0 : y;
        } else if (tag("furiap")) {
            int32_t val = nargs ? argtoi32(*args) : furigana_defaults(state)->auto_placement;
            state->furi_auto_placement = val != 0;
        } else if (tag("furi")) {
            int32_t val = nargs ? argtoi32(*args) : furigana_defaults(state)->enabled;
            state->furi_enabled = val != 0;
        } else if (tag("fsp")) {
            double val;
            if (nargs) {
                val = numeric_argtod(state, *args, state->hspacing, NUM_SIGNED);
                state->hspacing =
                    state->hspacing * (1 - pwr) + val * pwr;
            } else
                state->hspacing = state->style->Spacing;
        } else if (tag("fsvp")) {
            double val;
            if (nargs)
                val = state->fsvp * (1 - pwr) + numeric_argtod(state, *args, state->fsvp, NUM_SIGNED) * pwr;
            else
                val = 0;
            state->fsvp = val;
        } else if (tag("fshp")) {
            double val;
            if (nargs)
                val = state->fshp * (1 - pwr) + numeric_argtod(state, *args, state->fshp, NUM_SIGNED) * pwr;
            else
                val = state->default_style.fshp;
            state->fshp = val;
        } else if (tag("fs")) {
            double val = 0;
            if (nargs) {
                val = numeric_argtod(state, *args, state->font_size, NUM_NONNEGATIVE);
                val = state->font_size * (1 - pwr) + val * pwr;
            }
            if (val <= 0)
                val = state->default_style.font_size;
            state->font_size = val;
            column_default(COLUMN_STYLE_FONT_SIZE);
        } else if (tag("bord")) {
            double val, val_y, xval, yval;
            if (nargs) {
                numeric_argtod_pair(state, *args, state->border_x, state->border_y,
                                    NUM_NONNEGATIVE, &val, &val_y);
                xval = state->border_x * (1 - pwr) + val * pwr;
                yval = state->border_y * (1 - pwr) + val_y * pwr;
                xval = (xval < 0) ? 0 : xval;
                yval = (yval < 0) ? 0 : yval;
            } else {
                xval = state->default_style.border_x;
                yval = state->default_style.border_y;
            }
            state->border_x = xval;
            state->border_y = yval;
            sync_layer1_border(state);
            column_default(COLUMN_STYLE_BORDER_X | COLUMN_STYLE_BORDER_Y);
        } else if (complex_tag("movevc")) {
            if (nargs == 2 || nargs == 4 || nargs == 6) {
                MoveVCState mv = { .active = true };
                mv.x1 = position_argtod(state, args[0], state->movevc.x1, POSITION_X);
                mv.y1 = position_argtod(state, args[1], state->movevc.y1, POSITION_Y);
                if (nargs >= 4) {
                    mv.x2 = position_argtod(state, args[2], state->movevc.x2, POSITION_X);
                    mv.y2 = position_argtod(state, args[3], state->movevc.y2, POSITION_Y);
                    mv.animated = true;
                } else {
                    mv.x2 = mv.x1;
                    mv.y2 = mv.y1;
                    mv.animated = false;
                }
                if (nargs == 6) {
                    mv.t1 = argtoi32(args[4]);
                    mv.t2 = argtoi32(args[5]);
                    if (mv.t1 > mv.t2) {
                        int32_t tmp = mv.t2;
                        mv.t2 = mv.t1;
                        mv.t1 = tmp;
                    }
                    mv.has_timing = true;
                }
                state->movevc = mv;
            } else if (!nargs) {
                state->movevc = (MoveVCState) {0};
            }
        } else if (complex_tag("mover")) {
            MotionState mv = { .type = MOTION_MOVER };
            if (nargs == 4 || nargs == 6 || nargs == 8 || nargs == 10) {
                mv.x1 = position_argtod(state, args[0], state->motion.x1, POSITION_X);
                mv.y1 = position_argtod(state, args[1], state->motion.y1, POSITION_Y);
                mv.x2 = position_argtod(state, args[2], state->motion.x2, POSITION_X);
                mv.y2 = position_argtod(state, args[3], state->motion.y2, POSITION_Y);
                if (nargs >= 8) {
                    mv.angle1 = numeric_argtod(state, args[4], state->motion.angle1, NUM_SIGNED);
                    mv.angle2 = numeric_argtod(state, args[5], state->motion.angle2, NUM_SIGNED);
                    mv.radius1 = numeric_argtod(state, args[6], state->motion.radius1, NUM_SIGNED);
                    mv.radius2 = numeric_argtod(state, args[7], state->motion.radius2, NUM_SIGNED);
                }
                if (nargs == 6 || nargs == 10) {
                    mv.has_timing = true;
                    mv.t1 = argtoi32(args[nargs - 2]);
                    mv.t2 = argtoi32(args[nargs - 1]);
                    normalize_motion_timing(&mv);
                }
                apply_motion(state, mv, pwr, true);
            }
        } else if (complex_tag("moves3")) {
            MotionState mv = { .type = MOTION_MOVES3 };
            if (nargs == 6 || nargs == 8) {
                mv.x1 = position_argtod(state, args[0], state->motion.x1, POSITION_X);
                mv.y1 = position_argtod(state, args[1], state->motion.y1, POSITION_Y);
                mv.x2 = position_argtod(state, args[2], state->motion.x2, POSITION_X);
                mv.y2 = position_argtod(state, args[3], state->motion.y2, POSITION_Y);
                mv.x3 = position_argtod(state, args[4], state->motion.x3, POSITION_X);
                mv.y3 = position_argtod(state, args[5], state->motion.y3, POSITION_Y);
                if (nargs == 8) {
                    mv.has_timing = true;
                    mv.t1 = argtoi32(args[6]);
                    mv.t2 = argtoi32(args[7]);
                    normalize_motion_timing(&mv);
                }
                apply_motion(state, mv, pwr, true);
            }
        } else if (complex_tag("moves4")) {
            MotionState mv = { .type = MOTION_MOVES4 };
            if (nargs == 8 || nargs == 10) {
                mv.x1 = position_argtod(state, args[0], state->motion.x1, POSITION_X);
                mv.y1 = position_argtod(state, args[1], state->motion.y1, POSITION_Y);
                mv.x2 = position_argtod(state, args[2], state->motion.x2, POSITION_X);
                mv.y2 = position_argtod(state, args[3], state->motion.y2, POSITION_Y);
                mv.x3 = position_argtod(state, args[4], state->motion.x3, POSITION_X);
                mv.y3 = position_argtod(state, args[5], state->motion.y3, POSITION_Y);
                mv.x4 = position_argtod(state, args[6], state->motion.x4, POSITION_X);
                mv.y4 = position_argtod(state, args[7], state->motion.y4, POSITION_Y);
                if (nargs == 10) {
                    mv.has_timing = true;
                    mv.t1 = argtoi32(args[8]);
                    mv.t2 = argtoi32(args[9]);
                    normalize_motion_timing(&mv);
                }
                apply_motion(state, mv, pwr, true);
            }
        } else if (complex_tag("move")) {
            MotionState mv = { .type = MOTION_MOVE };
            if (nargs == 4 || nargs == 6) {
                if (!move_coordinate(state, args[0], state->motion.x1, POSITION_X, &mv.x1) ||
                        !move_coordinate(state, args[1], state->motion.y1, POSITION_Y, &mv.y1) ||
                        !move_coordinate(state, args[2], state->motion.x2, POSITION_X, &mv.x2) ||
                        !move_coordinate(state, args[3], state->motion.y2, POSITION_Y, &mv.y2))
                    continue;
                if (nargs == 6) {
                    mv.has_timing = true;
                    if (!time_arg(state, args[4], false, true, &mv.t1) ||
                            !time_arg(state, args[5], false, true, &mv.t2))
                        continue;
                    normalize_motion_timing(&mv);
                }
                apply_motion(state, mv, pwr, false);
            }
        } else if (tag("frx")) {
            double val;
            if (nargs) {
                val = numeric_argtod(state, *args, state->frx, NUM_SIGNED);
                state->frx =
                    val * pwr + state->frx * (1 - pwr);
            } else
                state->frx = 0.;
        } else if (tag("fry")) {
            double val;
            if (nargs) {
                val = numeric_argtod(state, *args, state->fry, NUM_SIGNED);
                state->fry =
                    val * pwr + state->fry * (1 - pwr);
            } else
                state->fry = 0.;
        } else if (tag("frs")) {
            double val;
            if (nargs) {
                val = numeric_argtod(state, *args, state->frs, NUM_SIGNED);
                state->frs = val * pwr + state->frs * (1 - pwr);
            } else
                state->frs = 0.;
        } else if (tag("frz") || tag("fr")) {
            double val;
            if (nargs) {
                val = numeric_argtod(state, *args, state->frz, NUM_SIGNED);
                state->frz =
                    val * pwr + state->frz * (1 - pwr);
            } else
                state->frz =
                    state->style->Angle;
        } else if (tag("z")) {
            double val;
            if (nargs) {
                val = numeric_argtod(state, *args, state->z, NUM_SIGNED);
                val = state->z * (1 - pwr) + val * pwr;
                if (!isfinite(val))
                    val = 0.0;
            } else
                val = 0.0;
            state->z = val;
        } else if (tag("ortho")) {
            int32_t val = argtoi32(*args);
            if (!nargs || !(val == 0 || val == 1))
                val = state->default_style.ortho;
            state->ortho = !!val;
        } else if (tag("fn")) {
            char *start = args->start;
            if (nargs && strncmp(start, "0", args->end - start)) {
                skip_spaces(&start);
                state->family.str = start;
                state->family.len = args->end - start;
            } else {
                state->family = state->default_style.family;
            }
            ass_update_font(state);
            column_default(COLUMN_STYLE_FONT_NAME);
        } else if (tag("alpha")) {
            int i;
            if (nargs) {
                uint32_t a;
                if (!parse_alpha_tag(args[0], &a))
                    continue;
                for (i = 0; i < 4; ++i) {
                    if (!slide_gradient_to_solid(state, i, true, _a(state->c[i]),
                                                 a, pwr, nested))
                        change_alpha(&state->c[i], a, pwr);
                }
                if (nested && pwr > 0) {
                    for (i = 1; i < ASS_BORDER_LAYERS_MAX; ++i) {
                        if (gradient_slide_width(state, style_border_target(i), true) >= 0 &&
                                (state->mangetsu_gradient.border_alpha[i].active ||
                                 state->border_layers[i].gradient.alpha_enabled)) {
                            default_extra_border_color(state, i);
                            BorderLayerState *border = &state->border_layers[i];
                            if (!slide_gradient_to_solid(state, style_border_target(i), true,
                                                         _a(border->color), a, pwr, true)) {
                                change_alpha(&border->color, a, pwr);
                                ass_gradient_values_disable_alpha(&border->gradient, a, 1);
                                border->has_alpha = true;
                            }
                        }
                    }
                }
                if (state->chat_enabled) {
                    change_alpha(&state->chat_bubble.fill, a, pwr);
                    change_alpha(&state->chat_bubble.border, a, pwr);
                }
            } else {
                change_alpha(&state->c[0],
                             _a(state->default_style.c[0]), 1);
                change_alpha(&state->c[1],
                             _a(state->default_style.c[1]), 1);
                change_alpha(&state->c[2],
                             _a(state->default_style.c[2]), 1);
                change_alpha(&state->c[3],
                             _a(state->default_style.c[3]), 1);
                if (state->chat_enabled) {
                    uint32_t a = _a(state->default_style.c[2]);
                    change_alpha(&state->chat_bubble.fill, a, 1);
                    change_alpha(&state->chat_bubble.border, a, 1);
                }
            }
            for (i = 0; i < 4; ++i)
                ass_gradient_disable_alpha(&state->gradient, i,
                                           _a(state->c[i]), pwr);
            if (!nested && pwr > 0.0) {
                disable_mangetsu_alpha_gradient_layer(state, 0);
                disable_mangetsu_alpha_gradient_layer(state, 1);
                disable_mangetsu_alpha_gradient_layer(state, 3);
                for (i = 0; i < MANGETSU_GRADIENT_BORDER_LAYERS; i++)
                    disable_mangetsu_border_alpha_gradient_layer(state, i);
            }
            sync_layer1_border(state);
            column_default(COLUMN_STYLE_ALL_ALPHAS);
            // FIXME: simplify
        } else if (tag("an")) {
            int32_t val = argtoi32(*args);
            if ((state->parsed_tags & PARSED_A) == 0) {
                if (val >= 1 && val <= 9)
                    state->alignment = numpad2align(val);
                else
                    state->alignment =
                        state->style->Alignment;
                if ((state->parsed_tags & PARSED_TAN) == 0)
                    state->text_alignment = state->alignment;
                else
                    state->text_alignment = (state->alignment & ~3) |
                                             (state->text_alignment & 3);
                state->parsed_tags |= PARSED_A;
            }
        } else if (tag("tan")) {
            int32_t val = argtoi32(*args);
            if ((state->parsed_tags & PARSED_TAN) == 0 &&
                    val >= 1 && val <= 9) {
                state->text_alignment = (state->alignment & ~3) |
                                         (numpad2align(val) & 3);
                state->parsed_tags |= PARSED_TAN;
            }
        } else if (tag("ta")) {
            int32_t val;
            if (!nested && nargs == 1 &&
                    parse_int32_arg_strict(*args, &val) &&
                    val >= 1 && val <= 9) {
                if (state->style_extension_parse)
                    state->inherited_line_alignment = numpad2align(val);
                else
                    ass_select_line_alignment(state, numpad2align(val));
            }
        } else if (tag("a")) {
            int32_t val = argtoi32(*args);
            if ((state->parsed_tags & PARSED_A) == 0) {
                if (val >= 1 && val <= 11)
                    // take care of a vsfilter quirk:
                    // handle illegal \a8 and \a4 like \a5
                    state->alignment = ((val & 3) == 0) ? 5 : val;
                else
                state->alignment =
                        state->style->Alignment;
                if ((state->parsed_tags & PARSED_TAN) == 0)
                    state->text_alignment = state->alignment;
                else
                    state->text_alignment = (state->alignment & ~3) |
                                             (state->text_alignment & 3);
                state->parsed_tags |= PARSED_A;
            }
        } else if (complex_tag("pos")) {
            NumericOperand x, y;
            if (nargs == 2) {
                if (!parse_numeric_operand(state, args[0], NUM_SIGNED, false, &x) ||
                        !parse_numeric_operand(state, args[1], NUM_SIGNED, false, &y))
                    continue;
            } else
                continue;
            bool relative = x.relative || y.relative;
            if (state->pos_transform_context) {
                append_pos_transform(state, x, y);
            } else if (relative) {
                if (pwr > 0)
                    apply_relative_position(state, x, y);
            } else if ((state->evt_type & EVENT_POSITIONED) ||
                       state->motion.type != MOTION_NONE) {
                ass_msg(render_priv->library, MSGL_V, "Subtitle has a new \\pos "
                       "after \\move or \\pos, ignoring");
            } else {
                MotionState mv = {
                    .type = MOTION_POS, .x1 = x.value, .y1 = y.value,
                };
                apply_motion(state, mv, pwr, false);
            }
        } else if (tag("jitter0")) {
            state->jitter = ass_jitter_default_state();
        } else if (complex_tag("jitter")) {
            if (!nargs) {
                state->jitter = ass_jitter_default_state();
            } else if (nargs >= 4) {
                JitterState jit = ass_jitter_default_state();
                jit.enabled = true;
                jit.left = jitter_extent_from_arg(state, args[0], state->jitter.left);
                jit.right = jitter_extent_from_arg(state, args[1], state->jitter.right);
                jit.up = jitter_extent_from_arg(state, args[2], state->jitter.up);
                jit.down = jitter_extent_from_arg(state, args[3], state->jitter.down);
                if (nargs >= 5) {
                    double period_ms = fabs(numeric_argtod(state, args[4],
                        state->jitter.period / 10000.0, NUM_NONNEGATIVE));
                    jit.period = period_ms * 10000.0;
                    jit.has_period = true;
                    if (nargs >= 6) {
                        jit.seed = (uint32_t) argtoi32(args[5]);
                        jit.has_seed = true;
                    }
                }
                apply_jitter(state, jit, pwr);
            }
        } else if (complex_tag("fade")) {
            int32_t a1, a2, a3;
            int32_t t1, t2, t3, t4;
            if (nargs == 7) {
                // 7-argument version (\fade)
                a1 = argtoi32(args[0]);
                a2 = argtoi32(args[1]);
                a3 = argtoi32(args[2]);
                t1 = argtoi32(args[3]);
                t2 = argtoi32(args[4]);
                t3 = argtoi32(args[5]);
                t4 = argtoi32(args[6]);
            } else
                continue;
            if (t1 == -1 && t4 == -1) {
                t1 = 0;
                t4 = state->event->Duration;
                t3 = (uint32_t) t4 - t3;
            }
            if ((state->parsed_tags & PARSED_FADE) == 0) {
                state->fade =
                    interpolate_alpha(render_priv->time -
                            state->event->Start, t1, t2,
                            t3, t4, a1, a2, a3);
                state->parsed_tags |= PARSED_FADE;
            }
        } else if (complex_tag("fad")) {
            char *raw_start = name_end < q && *name_end == '(' ?
                              name_end + 1 : NULL;
            char *raw_end = q;
            if (raw_start && raw_end > raw_start && raw_end[-1] == ')')
                raw_end--;

            int32_t t1, t2, t3, t4;
            int fade_in, fade_out;
            FadColorArg start_color, end_color;
            if (!raw_start || !parse_extended_fad(raw_start, raw_end,
                                                  &fade_in, &fade_out,
                                                  &start_color, &end_color))
                continue;
            t1 = 0;
            t2 = fade_in;
            t4 = state->event->Duration;
            t3 = (uint32_t) t4 - fade_out;

            if ((state->parsed_tags & PARSED_FADE) == 0) {
                int a1 = start_color.alpha_fade ? 0xFF : 0;
                int a2 = 0;
                int a3 = end_color.alpha_fade ? 0xFF : 0;
                long long now = render_priv->time - state->event->Start;
                state->fade = interpolate_alpha(now, t1, t2, t3, t4,
                                                a1, a2, a3);

                bool fade_in_side = false;
                double amount = interpolate_fad_color_amount(now, t1, t2,
                                                             t3, t4,
                                                             &fade_in_side);
                FadColorArg active =
                    fade_in_side ? start_color : end_color;
                if (active.has_color && amount > 0) {
                    state->fade_color = (FadeColorState) {
                        .active = true,
                        .color = active.color,
                        .amount = amount,
                    };
                } else {
                    state->fade_color = (FadeColorState) {0};
                }
                state->parsed_tags |= PARSED_FADE;
            }
        } else if (complex_tag("org")) {
            double v1, v2;
            if (nargs == 2) {
                if (ass_expr_candidate(args[0].start, args[0].end, false)) {
                    if (!dynamic_number(state, args[0], &v1))
                        continue;
                } else
                    v1 = argtod(args[0]);
                if (ass_expr_candidate(args[1].start, args[1].end, false)) {
                    if (!dynamic_number(state, args[1], &v2))
                        continue;
                } else
                    v2 = argtod(args[1]);
            } else
                continue;
            if (!state->have_origin) {
                state->org_x = v1;
                state->org_y = v2;
                state->have_origin = 1;
                state->detect_collisions = 0;
            }
        } else if (tag("blend")) {
            /* VSFilterMod treats blend modes as immediate discrete state,
             * including when this parser is entered recursively by \t(). */
            ASS_BlendMode mode = ASS_BLEND_NORMAL;
            if (nargs) {
                struct arg arg = args[0];
                size_t len = (size_t) (arg.end - arg.start);
                if (len > 2) {
                    if (arg_equals(arg, "over"))
                        mode = ASS_BLEND_OVERLAY;
                    else if (arg_equals(arg, "add"))
                        mode = ASS_BLEND_ADD;
                    else if (arg_equals(arg, "sub"))
                        mode = ASS_BLEND_SUBSTRACT;
                    else if (arg_equals(arg, "mult"))
                        mode = ASS_BLEND_MULTIPLY;
                    else if (arg_equals(arg, "scr"))
                        mode = ASS_BLEND_SCREEN;
                    else if (arg_equals(arg, "diff"))
                        mode = ASS_BLEND_DIFFERENCE;
                    else if (arg_equals(arg, "rsub"))
                        mode = ASS_BLEND_SUBSTRACT_REVERSE;
                    else if (arg_equals(arg, "isub"))
                        mode = ASS_BLEND_SUBSTRACT_INVERSE;
                } else {
                    mode = (ASS_BlendMode) argtoi32(arg);
                }
            }
            state->blend_mode = mode;
            if (state->blend_mode != ASS_BLEND_NORMAL)
                state->needs_rgba = true;
        } else if (complex_tag("t")) {
            double accel = 1;
            int cnt = nargs - 1;
            int32_t t1 = 0, t2 = 0;
            double k;
            if (cnt < 0 || cnt > 3 || state->expression_baseline)
                continue;
            // A non-terminal nested transform cannot recurse without
            // discarding the outer transform's interpolation factor. Upstream
            // only supports a terminal nested transform through tail-call
            // elimination, so treat other nested transforms as unsupported
            // tags and continue applying the enclosing transform.
            if (nested && args[cnt].end < end)
                continue;
            // VSFilter compatibility (because we can): parse the
            // timestamps differently depending on argument count.
            bool expr_timing = false;
            bool expr_end = false;
            if (cnt >= 2) {
                expr_end = ass_expr_candidate(args[1].start, args[1].end, true);
                expr_timing = expr_end || ass_expr_candidate(args[0].start, args[0].end, true);
                if (!time_arg(state, args[0], true, cnt == 3, &t1) ||
                        !time_arg(state, args[1], true, cnt == 3, &t2))
                    continue;
            }
            bool expr_accel = false;
            if (cnt == 1 || cnt == 3) {
                struct arg arg = args[cnt - 1];
                expr_accel = ass_expr_candidate(arg.start, arg.end, true);
                if (expr_accel) {
                    if (!dynamic_number(state, arg, &accel))
                        continue;
                } else {
                    accel = argtod(arg);
                }
            }
            if ((expr_timing || expr_accel) && (!balanced_args || empty_args))
                continue;
            if (t2 == 0 && !expr_end)
                t2 = state->event->Duration;
            int64_t now = render_priv->time - state->event->Start;
            int32_t t = now;
            int32_t delta_t = (uint32_t) t2 - t1;
            if ((expr_timing ? now : t) < t1)
                k = 0.;
            else if ((expr_timing ? now : t) >= t2)
                k = 1.;
            else {
                assert(delta_t != 0.);
                double progress = expr_timing ? (double) (now - t1) / ((int64_t) t2 - t1) :
                    (double) (int32_t) ((uint32_t) t - t1) / delta_t;
                k = pow(progress, accel);
            }
            if ((expr_timing || expr_accel) && !isfinite(k))
                continue;
            state->detect_collisions = 0;
            if (!has_backslash_arg)
                continue;
            if (nested)
                pwr = k;
            bool saved_context = state->pos_transform_context;
            int32_t saved_t1 = state->pos_transform_t1;
            int32_t saved_t2 = state->pos_transform_t2;
            double saved_accel = state->pos_transform_accel;
            state->pos_transform_context = true;
            state->pos_transform_t1 = t1;
            state->pos_transform_t2 = t2;
            state->pos_transform_accel = accel;
            ass_parse_tags(state, args[cnt].start, args[cnt].end, k, true);
            state->pos_transform_context = saved_context;
            state->pos_transform_t1 = saved_t1;
            state->pos_transform_t2 = saved_t2;
            state->pos_transform_accel = saved_accel;
        } else if (name_len == 7 && complex_tag("clippos")) {
            if (*name_end != '(' || q <= name_end + 1 || q[-1] != ')' ||
                    has_backslash_arg)
                continue;
            struct arg tokens[MAX_CLIP_TOKENS];
            bool empty;
            int count = split_clip_args(name_end + 1, q - 1, tokens, &empty);
            double x, y;
            if (count == 2 && !empty &&
                    position_arg_strict(state, tokens[0], state->clip_pos.x, POSITION_X, &x) &&
                    position_arg_strict(state, tokens[1], state->clip_pos.y, POSITION_Y, &y)) {
                state->clip_pos.x = calc_anim(x, state->clip_pos.x, pwr);
                state->clip_pos.y = calc_anim(y, state->clip_pos.y, pwr);
            }
        } else if (tag("clips")) {
            double scale;
            // NUM_SIGNED intentionally requires ~ for relative percentages.
            if (*name_end != '(' && nargs == 1 &&
                    numeric_arg_strict(state, *args, state->clip_scale, NUM_SIGNED, &scale) &&
                    scale >= 0)
                state->clip_scale = calc_anim(scale, state->clip_scale, pwr);
        } else if (complex_tag("clip")) {
            apply_clip_tag(state, "clip", false, name_end, q, end, pwr);
        } else if (tag("img") || tag("1img")) {
            apply_img_tag(state, 0, args, nargs, pwr);
        } else if (tag("2img")) {
            apply_img_tag(state, 1, args, nargs, pwr);
        } else if (tag("3img")) {
            apply_img_tag(state, 2, args, nargs, pwr);
        } else if (tag("4img")) {
            apply_img_tag(state, 3, args, nargs, pwr);
        } else if (mangetsu_positioned_tag) {
            apply_mangetsu_positioned_gradient_tag(
                state, mangetsu_positioned_target, mangetsu_positioned_layer,
                name_end, q, pwr, nested);
        } else if (mangetsu_fill_tag) {
            apply_mangetsu_gradient_tag(state, mangetsu_fill_target,
                                        mangetsu_fill_layer, name_end, q,
                                        args, nargs, mangetsu_fill_arg, pwr,
                                        nested);
        } else if (tag("vc") || tag("1vc")) {
            if (!nargs && !nested && pwr > 0 && restore_style_paint(state, 0, false))
                continue;
            if (nargs) {
                uint32_t vals[4];
                int cnt = FFMIN(nargs, 4);
                for (int i = 0; i < cnt; i++)
                    vals[i] = parse_color_tag(args[i]);
                ass_gradient_apply_color(&state->gradient, 0, vals, cnt, pwr);
                if (pwr > 0.0)
                    disable_mangetsu_gradient_layer(state, 0);
                disable_image_fill_layer(state, 0);
                disable_image_fill_layer(state, 1);
                state->needs_rgba = true;
                state->renderer->track->has_rgba = 1;
            } else {
                if (pwr > 0.0)
                    disable_mangetsu_gradient_layer(state, 0);
                ass_gradient_disable_color(&state->gradient, 0, state->c[0], pwr);
            }
            replace_cycle_base_paint(state, 0, -1, pwr);
        } else if (tag("2vc")) {
            if (!nargs && !nested && pwr > 0 && restore_style_paint(state, 1, false))
                continue;
            if (nargs) {
                uint32_t vals[4];
                int cnt = FFMIN(nargs, 4);
                for (int i = 0; i < cnt; i++)
                    vals[i] = parse_color_tag(args[i]);
                ass_gradient_apply_color(&state->gradient, 1, vals, cnt, pwr);
                if (pwr > 0.0)
                    disable_mangetsu_gradient_layer(state, 1);
                disable_image_fill_layer(state, 0);
                disable_image_fill_layer(state, 1);
                state->needs_rgba = true;
                state->renderer->track->has_rgba = 1;
            } else {
                if (pwr > 0.0)
                    disable_mangetsu_gradient_layer(state, 1);
                ass_gradient_disable_color(&state->gradient, 1, state->c[1], pwr);
            }
            replace_cycle_base_paint(state, 1, -1, pwr);
        } else if (tag("3vc")) {
            if (!nargs && !nested && pwr > 0 && restore_style_paint(state, 2, false))
                continue;
            if (nargs) {
                uint32_t vals[4];
                int cnt = FFMIN(nargs, 4);
                for (int i = 0; i < cnt; i++)
                    vals[i] = parse_color_tag(args[i]);
                ass_gradient_apply_color(&state->gradient, 2, vals, cnt, pwr);
                if (pwr > 0.0)
                    disable_mangetsu_border_gradient_layer(state, 0);
                disable_image_fill_layer(state, 2);
                state->needs_rgba = true;
                state->renderer->track->has_rgba = 1;
            } else {
                if (pwr > 0.0)
                    disable_mangetsu_border_gradient_layer(state, 0);
                ass_gradient_disable_color(&state->gradient, 2, state->c[2], pwr);
            }
            replace_cycle_base_paint(state, 2, -1, pwr);
        } else if (tag("4vc")) {
            if (!nargs && !nested && pwr > 0 && restore_style_paint(state, 3, false))
                continue;
            if (nargs) {
                uint32_t vals[4];
                int cnt = FFMIN(nargs, 4);
                for (int i = 0; i < cnt; i++)
                    vals[i] = parse_color_tag(args[i]);
                ass_gradient_apply_color(&state->gradient, 3, vals, cnt, pwr);
                if (pwr > 0.0)
                    disable_mangetsu_gradient_layer(state, 3);
                disable_image_fill_layer(state, 3);
                state->needs_rgba = true;
                state->renderer->track->has_rgba = 1;
            } else {
                if (pwr > 0.0)
                    disable_mangetsu_gradient_layer(state, 3);
                ass_gradient_disable_color(&state->gradient, 3, state->c[3], pwr);
            }
        } else if (tag("va") || tag("1va")) {
            if (!nargs && !nested && pwr > 0 && restore_style_paint(state, 0, true))
                continue;
            if (nargs) {
                uint8_t alpha_vals[4];
                if (!parse_vector_alpha_args(args, nargs, alpha_vals))
                    continue;
                int cnt = FFMIN(nargs, 4);
                ass_gradient_apply_alpha(&state->gradient, 0, alpha_vals, cnt, pwr);
                if (!nested && pwr > 0.0)
                    disable_mangetsu_alpha_gradient_layer(state, 0);
                disable_image_fill_layer(state, 0);
                disable_image_fill_layer(state, 1);
                state->needs_rgba = true;
                state->renderer->track->has_rgba = 1;
            } else {
                if (!nested && pwr > 0.0)
                    disable_mangetsu_alpha_gradient_layer(state, 0);
                ass_gradient_disable_alpha(&state->gradient, 0,
                                           _a(state->c[0]), pwr);
            }
        } else if (tag("2va")) {
            if (!nargs && !nested && pwr > 0 && restore_style_paint(state, 1, true))
                continue;
            if (nargs) {
                uint8_t alpha_vals[4];
                if (!parse_vector_alpha_args(args, nargs, alpha_vals))
                    continue;
                int cnt = FFMIN(nargs, 4);
                ass_gradient_apply_alpha(&state->gradient, 1, alpha_vals, cnt, pwr);
                if (!nested && pwr > 0.0)
                    disable_mangetsu_alpha_gradient_layer(state, 1);
                disable_image_fill_layer(state, 0);
                disable_image_fill_layer(state, 1);
                state->needs_rgba = true;
                state->renderer->track->has_rgba = 1;
            } else {
                if (!nested && pwr > 0.0)
                    disable_mangetsu_alpha_gradient_layer(state, 1);
                ass_gradient_disable_alpha(&state->gradient, 1,
                                           _a(state->c[1]), pwr);
            }
        } else if (tag("3va")) {
            if (!nargs && !nested && pwr > 0 && restore_style_paint(state, 2, true))
                continue;
            if (nargs) {
                uint8_t alpha_vals[4];
                if (!parse_vector_alpha_args(args, nargs, alpha_vals))
                    continue;
                int cnt = FFMIN(nargs, 4);
                ass_gradient_apply_alpha(&state->gradient, 2, alpha_vals, cnt, pwr);
                if (!nested && pwr > 0.0)
                    disable_mangetsu_border_alpha_gradient_layer(state, 0);
                disable_image_fill_layer(state, 2);
                state->needs_rgba = true;
                state->renderer->track->has_rgba = 1;
            } else {
                if (!nested && pwr > 0.0)
                    disable_mangetsu_border_alpha_gradient_layer(state, 0);
                ass_gradient_disable_alpha(&state->gradient, 2,
                                           _a(state->c[2]), pwr);
            }
        } else if (tag("4va")) {
            if (!nargs && !nested && pwr > 0 && restore_style_paint(state, 3, true))
                continue;
            if (nargs) {
                uint8_t alpha_vals[4];
                if (!parse_vector_alpha_args(args, nargs, alpha_vals))
                    continue;
                int cnt = FFMIN(nargs, 4);
                ass_gradient_apply_alpha(&state->gradient, 3, alpha_vals, cnt, pwr);
                if (!nested && pwr > 0.0)
                    disable_mangetsu_alpha_gradient_layer(state, 3);
                disable_image_fill_layer(state, 3);
                state->needs_rgba = true;
                state->renderer->track->has_rgba = 1;
            } else {
                if (!nested && pwr > 0.0)
                    disable_mangetsu_alpha_gradient_layer(state, 3);
                ass_gradient_disable_alpha(&state->gradient, 3,
                                           _a(state->c[3]), pwr);
            }
        } else if (tag("5c")) {
            if (nargs) {
                uint32_t val;
                if (parse_decoration_color_arg(*args, &val)) {
                    uint32_t old = mangetsu_solid_color_for_target(
                        state, MANGETSU_GRADIENT_TARGET_COLOR, 4);
                    if (slide_gradient_to_solid(state, 4, false, old, val, pwr, nested))
                        continue;
                    state->decoration_color = val;
                    state->decoration_color_set = true;
                    column_default(COLUMN_STYLE_DECORATION_COLOR);
                }
            } else {
                state->decoration_color_set = false;
                column_default(COLUMN_STYLE_DECORATION_COLOR);
            }
            if (!nested && pwr > 0.0)
                disable_mangetsu_gradient_layer(state, 4);
            if (!nargs && !nested && pwr > 0) restore_style_paint(state, 4, false);
        } else if (tag("c") || tag("1c")) {
            if (nargs) {
                uint32_t val = parse_color_tag(args[0]);
                if (slide_gradient_to_solid(state, 0, false, state->c[0], val, pwr, nested))
                    continue;
                change_color(&state->c[0], val, pwr);
            } else
                change_color(&state->c[0],
                             state->default_style.c[0], 1);
            ass_gradient_disable_color(&state->gradient, 0, state->c[0], pwr);
            if (!nested && pwr > 0.0)
                disable_mangetsu_gradient_layer(state, 0);
            if (pwr >= 1.0)
                disable_image_fill_layer(state, 0);
            replace_cycle_base_paint(state, 0, -1, pwr);
            column_default(COLUMN_STYLE_COLOR0);
            if (!nargs && !nested && pwr > 0) restore_style_paint(state, 0, false);
        } else if (tag("2c")) {
            if (nargs) {
                uint32_t val = parse_color_tag(args[0]);
                if (slide_gradient_to_solid(state, 1, false, state->c[1], val, pwr, nested))
                    continue;
                change_color(&state->c[1], val, pwr);
            } else
                change_color(&state->c[1],
                             state->default_style.c[1], 1);
            if (state->chat_enabled && (!nargs || pwr > 0.0)) {
                state->chat_title.text = state->c[1] & 0xFFFFFF00u;
                state->chat_title.has_text = true;
            }
            ass_gradient_disable_color(&state->gradient, 1, state->c[1], pwr);
            if (!nested && pwr > 0.0)
                disable_mangetsu_gradient_layer(state, 1);
            if (pwr >= 1.0)
                disable_image_fill_layer(state, 1);
            replace_cycle_base_paint(state, 1, -1, pwr);
            column_default(COLUMN_STYLE_COLOR1);
            if (!nargs && !nested && pwr > 0) restore_style_paint(state, 1, false);
        } else if (state->chat_enabled && tag("msgtitlegbc")) {
            if (nargs) {
                change_color(&state->chat_title.background,
                             parse_color_tag(args[0]), pwr);
                if (pwr > 0.0)
                    state->chat_title.has_background = true;
            } else if (pwr >= 1.0)
                state->chat_title.has_background = false;
        } else if (state->chat_enabled && tag("msgtitlec")) {
            if (nargs) {
                change_color(&state->chat_title.text,
                             parse_color_tag(args[0]), pwr);
                if (pwr > 0.0)
                    state->chat_title.has_text = true;
            } else if (pwr >= 1.0)
                state->chat_title.has_text = false;
        } else if (state->chat_enabled && tag("bubbc")) {
            uint32_t color = nargs ? parse_color_tag(args[0]) :
                state->default_style.c[2];
            change_color(&state->chat_bubble.border, color, pwr);
        } else if (state->chat_enabled && tag("bubba")) {
            uint32_t alpha = _a(state->default_style.c[2]);
            if (nargs && !parse_alpha_tag(args[0], &alpha))
                continue;
            change_alpha(&state->chat_bubble.border, alpha, pwr);
        } else if (state->chat_enabled && tag("bubbs")) {
            double size = nargs ? numeric_argtod(state, args[0],
                state->chat_bubble.border_size, NUM_SIGNED) : 0.0;
            if (isfinite(size)) {
                size = FFMINMAX(size, 0.0, 10000.0);
                state->chat_bubble.border_size = FFMAX(0.0,
                    state->chat_bubble.border_size * (1 - pwr) + size * pwr);
            }
        } else if (state->chat_enabled && tag("bubc")) {
            uint32_t color = nargs ? parse_color_tag(args[0]) :
                state->default_style.c[2];
            change_color(&state->chat_bubble.fill, color, pwr);
        } else if (state->chat_enabled && tag("buba")) {
            uint32_t alpha = _a(state->default_style.c[2]);
            if (nargs && !parse_alpha_tag(args[0], &alpha))
                continue;
            change_alpha(&state->chat_bubble.fill, alpha, pwr);
        } else if (state->chat_enabled && tag("bc")) {
            uint32_t color = nargs ? parse_color_tag(args[0]) :
                state->default_style.c[2];
            if (nargs && slide_gradient_to_solid(state, 2, false, state->c[2],
                                                 color, pwr, nested))
                continue;
            change_color(&state->c[2], color, pwr);
            ass_gradient_disable_color(&state->gradient, 2, state->c[2], pwr);
            if (!nested && pwr > 0.0)
                disable_mangetsu_border_gradient_layer(state, 0);
            if (pwr >= 1.0)
                disable_image_fill_layer(state, 2);
            replace_cycle_base_paint(state, 2, -1, pwr);
            sync_layer1_border(state);
        } else if (state->chat_enabled && tag("ba")) {
            uint32_t alpha = _a(state->default_style.c[2]);
            if (nargs && !parse_alpha_tag(args[0], &alpha))
                continue;
            apply_all_border_alpha(state, alpha, pwr, nested);
        } else if (state->chat_enabled && tag("bs")) {
            double size = nargs ? numeric_argtod(state, args[0], state->border_x,
                                                   NUM_SIGNED) :
                state->default_style.border_x;
            if (isfinite(size)) {
                size = FFMINMAX(size, 0.0, 10000.0);
                state->border_x = FFMAX(0.0,
                    state->border_x * (1 - pwr) + size * pwr);
                state->border_y = FFMAX(0.0,
                    state->border_y * (1 - pwr) + size * pwr);
                sync_layer1_border(state);
            }
        } else if (tag("3c")) {
            if (state->chat_enabled) {
                uint32_t color = nargs ? parse_color_tag(args[0]) :
                    state->default_style.c[2];
                change_color(&state->chat_bubble.fill, color, pwr);
            } else if (nargs) {
                uint32_t val = parse_color_tag(args[0]);
                if (slide_gradient_to_solid(state, 2, false, state->c[2], val, pwr, nested))
                    continue;
                change_color(&state->c[2], val, pwr);
            } else
                change_color(&state->c[2],
                             state->default_style.c[2], 1);
            if (!state->chat_enabled) {
                ass_gradient_disable_color(&state->gradient, 2, state->c[2], pwr);
                if (!nested && pwr > 0.0)
                    disable_mangetsu_border_gradient_layer(state, 0);
                if (pwr >= 1.0)
                    disable_image_fill_layer(state, 2);
                replace_cycle_base_paint(state, 2, -1, pwr);
                sync_layer1_border(state);
                column_default(COLUMN_STYLE_COLOR2);
            }
            if (!state->chat_enabled && !nargs && !nested && pwr > 0)
                restore_style_paint(state, 2, false);
        } else if (tag("4c")) {
            if (nargs) {
                uint32_t val = parse_color_tag(args[0]);
                if (slide_gradient_to_solid(state, 3, false, state->c[3], val, pwr, nested))
                    continue;
                change_color(&state->c[3], val, pwr);
            } else
                change_color(&state->c[3],
                             state->default_style.c[3], 1);
            ass_gradient_disable_color(&state->gradient, 3, state->c[3], pwr);
            if (!nested && pwr > 0.0)
                disable_mangetsu_gradient_layer(state, 3);
            if (pwr >= 1.0)
                disable_image_fill_layer(state, 3);
            column_default(COLUMN_STYLE_COLOR3);
            if (!nargs && !nested && pwr > 0) restore_style_paint(state, 3, false);
        } else if (tag("1a")) {
            if (nargs) {
                uint32_t val;
                if (!parse_alpha_tag(args[0], &val))
                    continue;
                if (slide_gradient_to_solid(state, 0, true, _a(state->c[0]), val, pwr, nested))
                    continue;
                change_alpha(&state->c[0], val, pwr);
            } else
                change_alpha(&state->c[0],
                             _a(state->default_style.c[0]), 1);
            ass_gradient_disable_alpha(&state->gradient, 0,
                                       _a(state->c[0]), pwr);
            if (!nested && pwr > 0.0)
                disable_mangetsu_alpha_gradient_layer(state, 0);
            column_default(COLUMN_STYLE_ALPHA0);
            if (!nargs && !nested && pwr > 0) restore_style_paint(state, 0, true);
        } else if (tag("2a")) {
            if (nargs) {
                uint32_t val;
                if (!parse_alpha_tag(args[0], &val))
                    continue;
                if (slide_gradient_to_solid(state, 1, true, _a(state->c[1]), val, pwr, nested))
                    continue;
                change_alpha(&state->c[1], val, pwr);
            } else
                change_alpha(&state->c[1],
                             _a(state->default_style.c[1]), 1);
            ass_gradient_disable_alpha(&state->gradient, 1,
                                       _a(state->c[1]), pwr);
            if (!nested && pwr > 0.0)
                disable_mangetsu_alpha_gradient_layer(state, 1);
            column_default(COLUMN_STYLE_ALPHA1);
            if (!nargs && !nested && pwr > 0) restore_style_paint(state, 1, true);
        } else if (tag("3a")) {
            uint32_t val;
            if (state->chat_enabled) {
                val = _a(state->default_style.c[2]);
                if (nargs && !parse_alpha_tag(args[0], &val))
                    continue;
                change_alpha(&state->chat_bubble.fill, val, pwr);
            } else if (nargs) {
                if (!parse_alpha_tag(args[0], &val))
                    continue;
                apply_all_border_alpha(state, val, pwr, nested);
            } else
                apply_all_border_alpha(state,
                                       _a(state->default_style.c[2]), 1,
                                       nested);
            if (!state->chat_enabled)
                column_default(COLUMN_STYLE_ALPHA2);
            if (!state->chat_enabled && !nargs && !nested && pwr > 0)
                restore_style_paint(state, 2, true);
        } else if (tag("4a")) {
            if (nargs) {
                uint32_t val;
                if (!parse_alpha_tag(args[0], &val))
                    continue;
                if (slide_gradient_to_solid(state, 3, true, _a(state->c[3]), val, pwr, nested))
                    continue;
                change_alpha(&state->c[3], val, pwr);
            } else
                change_alpha(&state->c[3],
                             _a(state->default_style.c[3]), 1);
            ass_gradient_disable_alpha(&state->gradient, 3,
                                       _a(state->c[3]), pwr);
            if (!nested && pwr > 0.0)
                disable_mangetsu_alpha_gradient_layer(state, 3);
            column_default(COLUMN_STYLE_ALPHA3);
            if (!nargs && !nested && pwr > 0) restore_style_paint(state, 3, true);
        } else if (tag("5a")) {
            if (nargs) {
                uint32_t val;
                if (!parse_decoration_alpha_arg(*args, &val))
                    continue;
                uint32_t old = mangetsu_solid_alpha_for_target(
                    state, MANGETSU_GRADIENT_TARGET_ALPHA, 4);
                if (slide_gradient_to_solid(state, 4, true, old, val, pwr, nested))
                    continue;
                state->decoration_alpha = val;
                state->decoration_alpha_set = true;
                column_default(COLUMN_STYLE_DECORATION_ALPHA);
            } else {
                state->decoration_alpha_set = false;
                column_default(COLUMN_STYLE_DECORATION_ALPHA);
            }
            if (!nested && pwr > 0.0)
                disable_mangetsu_alpha_gradient_layer(state, 4);
            if (!nargs && !nested && pwr > 0) restore_style_paint(state, 4, true);
        } else if (tag_name_matches(p, name_end, "bbvc") ||
                   tag_name_matches(p, name_end, "bbva") ||
                   tag_name_matches(p, name_end, "bbgrd") ||
                   tag_name_matches(p, name_end, "bbga")) {
            bool color_vector = tag_name_matches(p, name_end, "bbvc");
            bool alpha_vector = tag_name_matches(p, name_end, "bbva");
            bool color_stops = tag_name_matches(p, name_end, "bbgrd");
            NumberedBorderTag box_tag = color_vector ? BORDER_TAG_BOX_VCOLOR :
                alpha_vector ? BORDER_TAG_BOX_VALPHA :
                color_stops ? BORDER_TAG_BOX_GRADIENT : BORDER_TAG_BOX_ALPHA_GRADIENT;
            apply_box_gradient_tag(state, box_tag, 0, args, nargs,
                                   (struct arg) {p + (color_stops ? 5 : 4), name_end},
                                   name_end, q, pwr, nested);
        } else if (tag("bbs")) {
            struct arg arg = nargs ? args[0] : (struct arg) { NULL, NULL };
            apply_box_border_tag(state, BORDER_TAG_BOX_SIZE, 0, arg, pwr, nested);
        } else if (tag("bbc")) {
            struct arg arg = nargs ? args[0] : (struct arg) { NULL, NULL };
            apply_box_border_tag(state, BORDER_TAG_BOX_COLOR, 0, arg, pwr, nested);
        } else if (tag("bba")) {
            struct arg arg = nargs ? args[0] : (struct arg) { NULL, NULL };
            apply_box_border_tag(state, BORDER_TAG_BOX_ALPHA, 0, arg, pwr, nested);
        } else if (tag("boxpx")) {
            BoxPadding value;
            if (parse_box_padding(state, &state->box_padding, 1, name_end, q, args, nargs, &value)) {
                state->box_padding = value;
                state->box_paint_dirty = true;
            }
        } else if (tag("boxpy")) {
            BoxPadding value;
            if (parse_box_padding(state, &state->box_padding, 2, name_end, q, args, nargs, &value)) {
                state->box_padding = value;
                state->box_paint_dirty = true;
            }
        } else if (tag("boxp")) {
            BoxPadding value;
            if (parse_box_padding(state, &state->box_padding, 0, name_end, q, args, nargs, &value)) {
                state->box_padding = value;
                state->box_paint_dirty = true;
            }
        } else if (tag("boxr")) {
            state->box_paint_dirty = true;
            double val = 0;
            if (nargs && !numeric_arg_strict(state, *args, state->box_corner_radius,
                                             NUM_NONNEGATIVE, &val))
                continue;
            state->box_corner_radius = FFMAX(val, 0);
        } else if (tag("box")) {
            if (nargs) {
                int32_t val = argtoi32(*args);
                if (val == 0 || val == 1)
                    state->bs4_box_mode = val == 1;
            }
        } else if (tag("r")) {
            if (nargs) {
                int len = args->end - args->start;
                ASS_Style *style =
                    lookup_style_strict(render_priv->track, args->start, len);
                ass_reset_render_context_explicit(state, style, true);
            } else
                ass_reset_render_context(state, NULL);
        } else if (tag("bs")) {
            // BorderStyle override is line-level and is resolved before glyph parsing.
        } else if (tag("be")) {
            double dval;
            if (nargs) {
                int32_t val;
                dval = numeric_argtod(state, *args, state->be, NUM_NONNEGATIVE);
                // VSFilter always adds +0.5, even if the value is negative
                val = dtoi32(state->be * (1 - pwr) + dval * pwr + 0.5);
                // Clamp to a safe upper limit, since high values need excessive CPU
                val = (val < 0) ? 0 : val;
                val = (val > MAX_BE) ? MAX_BE : val;
                state->be = val;
            } else
                state->be = state->default_style.be;
            column_default(COLUMN_STYLE_BE);
        } else if (tag("b")) {
            int32_t val = argtoi32(*args);
            if (!nargs || !(val == 0 || val == 1 || val >= 100))
                val = state->default_style.bold;
            state->bold = val;
            ass_update_font(state);
            column_default(COLUMN_STYLE_BOLD);
        } else if (tag("i")) {
            int32_t val = argtoi32(*args);
            if (!nargs || !(val == 0 || val == 1))
                val = state->default_style.italic;
            state->italic = val;
            ass_update_font(state);
            column_default(COLUMN_STYLE_ITALIC);
        } else if (tag("kt")) {
            // v4++
            if (state->column_group)
                continue;
            double val = 0;
            if (nargs)
                val = argtod(*args) * 10;
            apply_karaoke_reset_tag(state, val);
        } else if (tag("kf") || tag("K")) {
            if (state->column_group)
                continue;
            double val = 100;
            if (nargs)
                val = argtod(*args);
            apply_karaoke_duration_tag(state, EF_KARAOKE_KF, val);
        } else if (tag("kO")) {
            if (state->column_group)
                continue;
            double val = 100;
            if (nargs)
                val = argtod(*args);
            apply_karaoke_duration_tag(state, EF_KARAOKE_REVEAL, val);
        } else if (tag("ko")) {
            if (state->column_group)
                continue;
            double val = 100;
            if (nargs)
                val = argtod(*args);
            apply_karaoke_duration_tag(state, EF_KARAOKE_KO, val);
        } else if (tag("k")) {
            if (state->column_group)
                continue;
            double val = 100;
            if (nargs)
                val = argtod(*args);
            apply_karaoke_duration_tag(state, EF_KARAOKE, val);
        } else if (tag("shad")) {
            state->box_paint_dirty = true;
            double val, val_y, xval, yval;
            if (nargs) {
                numeric_argtod_pair(state, *args, state->shadow_x, state->shadow_y,
                                    NUM_NONNEGATIVE, &val, &val_y);
                xval = state->shadow_x * (1 - pwr) + val * pwr;
                yval = state->shadow_y * (1 - pwr) + val_y * pwr;
                // VSFilter compatibility: clip for \shad but not for \[xy]shad
                xval = (xval < 0) ? 0 : xval;
                yval = (yval < 0) ? 0 : yval;
            } else {
                xval = state->default_style.shadow_x;
                yval = state->default_style.shadow_y;
            }
            state->shadow_x = xval;
            state->shadow_y = yval;
            column_default(COLUMN_STYLE_SHADOW_X | COLUMN_STYLE_SHADOW_Y);
        } else if (tag("ule") || tag("sle")) {
            unsigned flag = p[-3] == 'u' ? DECO_UNDERLINE : DECO_STRIKETHROUGH;
            int32_t value;
            if (!nargs && !nested && deco == DEC_EXTEND) {
                state->decoration_extension &= ~flag;
                state->decoration_extension |= state->default_decoration_extension & flag;
                state->has_decoration_extension |= state->decoration_extension != 0;
            } else if (nargs == 1 && parse_int32_arg_strict(*args, &value)) {
                if (value == 1) {
                    state->decoration_extension |= flag;
                    state->has_decoration_extension = true;
                } else if (value == 0) {
                    state->decoration_extension &= ~flag;
                }
            }
        } else if (tag("s")) {
            int32_t val = argtoi32(*args);
            if (!nargs || !(val == 0 || val == 1))
                val = !!(state->default_style.flags & DECO_STRIKETHROUGH);
            if (val)
                state->flags |= DECO_STRIKETHROUGH;
            else
                state->flags &= ~DECO_STRIKETHROUGH;
            column_default(COLUMN_STYLE_STRIKEOUT);
        } else if (tag("u")) {
            int32_t val = argtoi32(*args);
            if (!nargs || !(val == 0 || val == 1))
                val = !!(state->default_style.flags & DECO_UNDERLINE);
            if (val)
                state->flags |= DECO_UNDERLINE;
            else
                state->flags &= ~DECO_UNDERLINE;
            column_default(COLUMN_STYLE_UNDERLINE);
        } else if (tag("draw")) {
            int32_t val;
            if (!nested && nargs == 1 && parse_int32_arg_strict(*args, &val)) {
                if (val == 1 && !state->drawing_group) {
                    state->drawing_group = ++state->next_drawing_group;
                    state->drawing_tail = NULL;
                    state->drawing_scale = 0;
                } else if (val == 0 && state->drawing_group) {
                    state->drawing_group = 0;
                    state->drawing_tail = NULL;
                }
            }
        } else if (tag("pbo")) {
            double val = numeric_argtod(state, *args, state->pbo, NUM_SIGNED);
            state->pbo = val;
        } else if (tag("p")) {
            int32_t val = argtoi32(*args);
            val = (val < 0) ? 0 : val;
            if (val) {
                state->drawing_group = 0;
                state->drawing_tail = NULL;
            }
            state->drawing_scale = val;
        } else if (tag("q")) {
            int32_t val = argtoi32(*args);
            if (!nargs || !(val >= 0 && val <= 3))
                val = state->initial_wrap_style;
            state->wrap_style = val;
        } else if (tag("fe")) {
            int32_t val;
            if (nargs)
                val = argtoi32(*args);
            else
                val = state->style->Encoding;
            state->font_encoding = val;
        }
    }

    if (restore_slide)
        state->gradient_slide = saved_slide;
    return p;
}

char *ass_parse_tags(RenderContext *state, char *p, char *end, double pwr, bool nested)
{
    return parse_tags(state, p, end, pwr, nested, NULL, NULL);
}

static char *parse_override_block(RenderContext *state, char *start, char *end,
                                  bool karaoke_only)
{
    char *source_end = end;
    ASS_OverrideText *buffer;
    if (!ass_prepare_override_block(&start, &end, &buffer)) {
        ass_msg(state->renderer->library, MSGL_WARN,
                "Cannot allocate override annotation buffer");
        return source_end;
    }
    if (buffer) {
        // Font names, image paths and vector clips can borrow these bytes.
        buffer->next = state->override_buffers;
        state->override_buffers = buffer;
    }
    bool saved = state->karaoke_only_parse;
    state->karaoke_only_parse = karaoke_only;
    ass_parse_tags(state, start, end, 1.0, false);
    state->karaoke_only_parse = saved;
    return source_end;
}

char *ass_parse_override_block(RenderContext *state, char *start, char *end)
{
    return parse_override_block(state, start, end, false);
}

char *ass_parse_karaoke_override_block(RenderContext *state,
                                       char *start, char *end)
{
    return parse_override_block(state, start, end, true);
}

void ass_apply_transition_effects(RenderContext *state)
{
    ASS_Renderer *render_priv = state->renderer;
    int v[4];
    int cnt;
    ASS_Event *event = state->event;
    char *p = event->Effect;

    if (!p || !*p)
        return;

    cnt = 0;
    while (cnt < 4 && (p = strchr(p, ';'))) {
        p++;
        int32_t value = 0;
        ass_strtoi32_decimal(&p, &value);
        v[cnt++] = value;
    }

    ASS_Vector layout_res = ass_layout_res(render_priv);
    if (strncmp(event->Effect, "Banner;", 7) == 0) {
        double delay;
        if (cnt < 1) {
            ass_msg(render_priv->library, MSGL_V,
                    "Error parsing effect: '%s'", event->Effect);
            return;
        }
        if (cnt >= 2 && v[1])   // left-to-right
            state->scroll_direction = SCROLL_LR;
        else                    // right-to-left
            state->scroll_direction = SCROLL_RL;

        delay = v[0];
        // VSF works in storage coordinates, but scales delay to PlayRes canvas
        // before applying max(scaled_ delay, 1). This means, if scaled_delay < 1
        // (esp. delay=0) we end up with 1 ms per _storage pixel_ without any
        // PlayRes scaling.
        // The way libass deals with delay, it is automatically relative to the
        // PlayRes canvas, so we only want to "unscale" the small delay values.
        //
        // VSF also casts the scaled delay to int, which if not emulated leads to
        // easily noticeable deviations from VSFilter as the effect goes on.
        // To achieve both we need to keep our Playres-relative delay with high precision,
        // but must temporarily convert to storage-relative and truncate and take the
        // maxuimum there, before converting back.
        double scale_x = ((double) layout_res.x) / render_priv->track->PlayResX;
        delay = ((int) FFMAX(delay / scale_x, 1)) * scale_x;
        state->scroll_shift =
            (render_priv->time - event->Start) / delay;
        state->evt_type |= EVENT_HSCROLL;
        state->detect_collisions = 0;
        state->wrap_style = 2;
        return;
    }

    if (strncmp(event->Effect, "Scroll up;", 10) == 0) {
        state->scroll_direction = SCROLL_BT;
    } else if (strncmp(event->Effect, "Scroll down;", 12) == 0) {
        state->scroll_direction = SCROLL_TB;
    } else {
        ass_msg(render_priv->library, MSGL_DBG2,
                "Unknown transition effect: '%s'", event->Effect);
        return;
    }
    // parse scroll up/down parameters
    {
        double delay;
        int y0, y1;
        if (cnt < 3) {
            ass_msg(render_priv->library, MSGL_V,
                    "Error parsing effect: '%s'", event->Effect);
            return;
        }
        delay = v[2];
        // See explanation for Banner
        double scale_y = ((double) layout_res.y) / render_priv->track->PlayResY;
        delay = ((int) FFMAX(delay / scale_y, 1)) * scale_y;
        state->scroll_shift =
            (render_priv->time - event->Start) / delay;
        if (v[0] < v[1]) {
            y0 = v[0];
            y1 = v[1];
        } else {
            y0 = v[1];
            y1 = v[0];
        }
        state->scroll_y0 = y0;
        state->scroll_y1 = y1;
        state->evt_type |= EVENT_VSCROLL;
        state->detect_collisions = 0;
    }

}

/**
 * \brief determine karaoke effects
 * Karaoke effects cannot be calculated during parse stage (ass_get_next_char()),
 * so they are done in a separate step.
 * Parse stage: when karaoke style override is found, its parameters are stored in the next glyph's
 * (the first glyph of the karaoke word)'s effect_type and effect_timing.
 * This function:
 * 1. sets effect_type for all glyphs in the word (_karaoke_ word)
 * 2. sets effect_timing for all glyphs to x coordinate of the border line between the left and right karaoke parts
 * (left part is filled with PrimaryColour, right one - with SecondaryColour).
 * Events containing furigana use the explicit event-level segment table built
 * during parsing; ordinary events retain the legacy glyph-run algorithm below.
 */
void ass_process_karaoke_effects(RenderContext *state)
{
    TextInfo *text_info = &state->text_info;
    if (text_info->n_furi_groups && text_info->n_karaoke_segments) {
        process_unified_karaoke_effects(state);
        return;
    }
    long long tm_current = state->renderer->time - state->event->Start;

    int32_t timing = 0, skip_timing = 0;
    Effect effect_type = EF_NONE;
    GlyphInfo *last_boundary = NULL;
    bool has_reset = false;
    for (int i = 0; i <= text_info->length; i++) {
        if (i < text_info->length &&
            !text_info->glyphs[i].starts_new_run) {

            if (text_info->glyphs[i].reset_effect) {
                has_reset = true;
                skip_timing = 0;
            }

            // VSFilter compatibility: if we have \k12345\k0 without a run
            // break, subsequent text is still part of the same karaoke word,
            // the current word's starting and ending time stay unchanged,
            // but the starting time of the next karaoke word is advanced.
            skip_timing += (uint32_t) text_info->glyphs[i].effect_skip_timing;
            continue;
        }

        GlyphInfo *start = last_boundary;
        GlyphInfo *end = text_info->glyphs + i;
        last_boundary = end;
        if (!start)
            continue;

        if (start->effect_type != EF_NONE)
            effect_type = start->effect_type;
        if (effect_type == EF_NONE)
            continue;

        if (start->reset_effect)
            timing = 0;

        long long tm_start = timing + start->effect_skip_timing;
        long long tm_end = tm_start + start->effect_timing;
        timing = !has_reset * tm_end + skip_timing;
        skip_timing = 0;
        has_reset = false;

        if (effect_type != EF_KARAOKE_KF)
            tm_end = tm_start;

        int x, curved_x;
        bool reverse = false;
        if (tm_current < tm_start)
            x = -100000000;
        else if (tm_current >= tm_end)
            x = 100000000;
        else {
            GlyphInfo *first_visible = start, *last_visible = end - 1;
            while (first_visible < last_visible && first_visible->skip)
                ++first_visible;
            while (first_visible < last_visible && last_visible->skip)
                --last_visible;

            bool vertical = start->native_vertical;
            int x_start = vertical ? first_visible->pos.y : first_visible->pos.x;
            int x_end = vertical ?
                last_visible->pos.y + last_visible->cluster_advance.y :
                last_visible->pos.x + last_visible->advance.x;
            if (vertical)
                vertical_karaoke_bounds(start, end, &x_start, &x_end);
            double dt = (double) (tm_current - tm_start) / (tm_end - tm_start);
            /* Curved wipes use shaped distance and are rotated with the text.
             * Keep the legacy screen-X frontier untouched for flat fallback. */
            curved_x = state->curved_path_outline ?
                first_visible->pos.x + ass_lrint((last_visible->pos.x +
                    last_visible->cluster_advance.x - first_visible->pos.x) * dt) : 0;
            double frz = fmod(start->frz, 360);
            if (!vertical && frz > 90 && frz < 270) {
                // Fill from right to left
                reverse = true;
                dt = 1 - dt;
                for (GlyphInfo *info = start; info < end; info++) {
                    uint32_t tmp = info->c[0];
                    info->c[0] = info->c[1];
                    info->c[1] = tmp;
                }
            }
            x = x_start + ass_lrint((x_end - x_start) * dt);
        }

        if (tm_current < tm_start || tm_current >= tm_end)
            curved_x = x;

        for (GlyphInfo *info = start; info < end; info++) {
            info->effect_type = effect_type;
            info->effect_timing = x - (info->native_vertical ?
                                          info->pos.y : info->pos.x);
            if (state->curved_path_outline)
                info->curved_effect_timing = curved_x - info->pos.x;
            info->karaoke_reverse = reverse;
        }
    }
}


/**
 * \brief Get next ucs4 char from string, parsing UTF-8 and escapes
 * \param str string pointer
 * \return ucs4 code of the next char
 * On return str points to the unparsed part of the string
 */
unsigned ass_get_next_char(RenderContext *state, char **str)
{
    char *p = *str;
    unsigned chr;
    if (*p == '\t') {
        ++p;
        *str = p;
        return ' ';
    }
    if (*p == '\\') {
        if ((p[1] == 'N') || ((p[1] == 'n') &&
                              (state->wrap_style == 2))) {
            p += 2;
            *str = p;
            return '\n';
        } else if (p[1] == 'n') {
            p += 2;
            *str = p;
            return ' ';
        } else if (p[1] == 'h') {
            p += 2;
            *str = p;
            return NBSP;
        } else if (p[1] == '{') {
            p += 2;
            *str = p;
            return '{';
        } else if (p[1] == '}') {
            p += 2;
            *str = p;
            return '}';
        } else if (state->furi_enabled &&
                   (p[1] == '<' || p[1] == '>' ||
                    p[1] == '|' || p[1] == '\\')) {
            chr = (unsigned char) p[1];
            p += 2;
            *str = p;
            return chr;
        }
    }
    chr = ass_utf8_get_char((char **) &p);
    *str = p;
    return chr;
}

// Return 1 if the event contains tags that will apply overrides the selective
// style override code should not touch. Return 0 otherwise.
static int event_has_override_names(char *str, const char *const *names,
                                     size_t count, bool clip_transforms)
{
    // look for \pos and \move tags inside {...}
    // mirrors ass_get_next_char, but is faster and doesn't change any global state
    while (*str) {
        if (str[0] == '\\' && str[1] != '\0') {
            str += 2;
        } else if (str[0] == '{') {
            str++;
            char *end = strchr(str, '}');
            char *limit = end ? end : str + strlen(str);
            char *scan = str;
            bool found = false;
            while (scan < limit) {
                // Unmatched opening braces retain their original raw scan.
                if (end)
                    ass_override_peek(&scan, limit);
                if (scan == limit)
                    break;
                if (*scan == '\\') {
                    for (size_t i = 0; i < count; i++) {
                        char *p = scan + 1;
                        /* A global paint mask must not look like drawing \p
                         * to selective style overrides or margin placement. */
                        if (!strcmp(names[i], "p")) {
                            char *mask_name = p;
                            if (end ? ass_override_prefix(&mask_name, limit, "pgrdalpha") :
                                      mystrcmp(&mask_name, "pgrdalpha"))
                                continue;
                        }
                        if (end ? ass_override_prefix(&p, limit, names[i]) :
                                  mystrcmp(&p, names[i])) {
                            if (clip_transforms) {
                                unsigned char next = end ? ass_override_peek(&p, limit) : *p;
                                if (i == 0 ? next != '(' :
                                        !(next == '~' || next == '+' || next == '-' ||
                                          next == '.' || (next >= '0' && next <= '9')))
                                    continue;
                            }
                            found = true;
                            break;
                        }
                    }
                }
                if (found)
                    break;
                scan++;
            }
            if (found)
                return 1;
            str = end ? end + 1 : limit;
        } else {
            str++;
        }
    }
    return 0;
}

int ass_event_has_hard_overrides(char *str)
{
    static const char *const names[] = {
        "pos", "move", "mover", "moves3", "moves4", "jitter",
        "movevc", "clip", "iclip", "org", "pbo", "p",
    };
    return event_has_override_names(str, names, sizeof(names) / sizeof(names[0]), false);
}

bool ass_event_has_clip_transforms(char *str)
{
    // Scan the complete event so replacement geometry has the same semantics
    // whether these state tags appear before or after its declaration.
    static const char *const names[] = {"clippos", "clips"};
    return event_has_override_names(str, names, sizeof(names) / sizeof(names[0]), true);
}
