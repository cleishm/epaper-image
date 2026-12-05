/* Converter: rings and push/pop (docs/design.md, "Rendering intent", "Streaming and output").
 *
 * Everything lives in the caller's workspace, carved in this order (each
 * block rounded up to EPI_WS_ALIGN; the converter is placed at the first
 * aligned address, so the size includes EPI_WS_ALIGN − 1 bytes of slack):
 *
 *   struct epi_converter   state, incl. the intent and dither contexts
 *   err                    dither error row, epi_dither_err_size(tables, W)
 *   target                 one row of target linear sRGB, W × 3 int32
 *                          (grey: target Y, W int32)
 *   hblur ring             2r+1 rows of horizontally blurred L*src, int16
 *   scratch                one int16 row: base at pop; with low_memory
 *                          (colour), also L*src at push
 *   source ring            r+1 rows of source sRGB8, for S1 again at pop
 *                          (grey: r+1 rows of L*src, int16, kept from the push,
 *                          since S1 is all grey needs from the source)
 *   L*src ring             colour, unless low_memory: r+1 rows of L*src, int16,
 *                          kept from the push (else S1 recomputes it)
 *   cache                  colour: epi_intent_cache_t
 *
 * Input row i goes to source (and L*src) slot i % (r+1) and hblur slot
 * i % (2r+1). Output row y needs source row y and hblur rows y−r..y+r,
 * clamped to [0, H−1] (the replicated edges are repeated row pointers), so it
 * is ready once min(y+r, H−1) has been pushed. A push is accepted only while
 * pushed − popped ≤ r: that keeps every row a pending output still needs in
 * every ring. Integer-only after init.
 */
#include "epaper_image.h"
#include "epi_dither.h"
#include "epi_intent.h"
#include "epi_math.h"
#include "epi_panel_tables.h"
#include "epi_srgb.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct epi_converter {
    const epi_panel_tables_t* tables;
    int32_t ink_lin[EPI_MAX_INKS][3]; /* grey: the levels' measured colours, linear Q16 */
    uint16_t width, height;
    uint32_t pushed; /* input rows accepted */
    uint32_t popped; /* output rows written */
    uint8_t code[EPI_MAX_INKS];
    bool undithered; /* which pop the rows came from, once popped > 0 */
    void* target;    /* colour: int32_t[W][3]; grey: int32_t[W] */
    int16_t* hblur;
    int16_t* scratch;
    void* source;              /* colour: epi_rgb_t rows; grey: int16_t rows of L*src */
    int16_t* lsrc;             /* colour: rows of L*src, or NULL (low_memory) */
    epi_intent_cache_t* cache; /* colour */
    epi_intent_ctx_t intent;
    epi_dither_ctx_t dither;
};

/* Tables as panelgen, epi_colour_panel_init or epi_grey_panel_init builds them, so the intent and the
 * ditherer can rely on them.
 * The kind must be one of the two and is trusted to match the object: it
 * selects the struct, so a relabelled table cannot be told from a real one.
 * Grey: 2..16 levels, level_y non-negative, strictly increasing and ending at
 * exactly 65536, and thresholds between consecutive levels.
 * Colour: the hull's face count, the neutral interval, white above black, a
 * cast field's grid and offsets pointer, if it has one, and the colour lookup
 * table's pointers.
 * Both: a midtone curve with a monotone knee (Fritsch-Carlson). */
static bool tables_valid(const epi_panel_tables_t* base) {
    int32_t lmin;
    if (base->kind == EPI_PANEL_GREY) {
        const epi_grey_tables_t* t = epi_grey_tables(base);
        if (base->ink_count < 2 || base->ink_count > EPI_MAX_INKS || t->level_y[0] < 0 ||
            t->level_y[base->ink_count - 1] != EPI_Q16_ONE) {
            return false;
        }
        for (unsigned i = 0; i + 1 < base->ink_count; i++) {
            if (t->level_y[i + 1] <= t->level_y[i] || t->level_thr[i] < t->level_y[i] ||
                t->level_thr[i] >= t->level_y[i + 1]) {
                return false;
            }
        }
        lmin = epi_grey_lstar_q8(t->level_y[0]);
    } else if (base->kind == EPI_PANEL_COLOUR) {
        const epi_colour_tables_t* t = epi_colour_tables(base);
        if (t->hull_face_count > EPI_MAX_HULL_FACES || t->lstar_min < 0 || t->lstar_min >= t->lstar_max ||
            t->lstar_max > 100 * 256 || t->black_xyz[1] < 0 || t->black_xyz[1] >= t->white_xyz[1]) {
            return false;
        }
        if (t->has_cast_field && epi_cast_field_shape_why(&t->cast_field) != NULL) {
            return false;
        }
        if (t->lut_nodes == NULL || t->lut_flags == NULL) {
            return false;
        }
        for (int i = 0; i < 3; i++) {
            /* white ≥ 513 keeps the reciprocal in int32. */
            if (t->white_xyz[i] <= 512) {
                return false;
            }
        }
        lmin = t->lstar_min;
    } else {
        return false;
    }
    return epi_midtone_monotone(lmin);
}

/* Structural validation shared by workspace_size and init. The intent's
 * ranges are checked by epi_intent_init. */
static bool valid_config(const epi_config_t* cfg) {
    if (cfg == NULL || cfg->panel == NULL || cfg->width < 1 || cfg->height < 1) {
        return false;
    }
    const epi_panel_t* p = cfg->panel;
    const epi_panel_tables_t* t = p->tables;
    if (t == NULL || !tables_valid(t) || p->inks == NULL || p->ink_count < 1 || p->ink_count > EPI_MAX_INKS ||
        p->ink_count != t->ink_count || t->kernel_radius > EPI_MAX_KERNEL_RADIUS) {
        return false;
    }
    if (cfg->intent == NULL && (p->presets == NULL || p->preset_count < 1 || p->presets[0].intent == NULL)) {
        return false;
    }
    return true;
}

/* Block sizes, in carving order. */
typedef struct {
    size_t conv, err, target, hblur, scratch, source, lsrc, cache;
} ws_layout_t;

static ws_layout_t layout(const epi_config_t* cfg) {
    const size_t w = cfg->width, r = cfg->panel->tables->kernel_radius;
    const bool grey = cfg->panel->tables->kind == EPI_PANEL_GREY;
    ws_layout_t l;
    l.conv = epi_align_up(sizeof(struct epi_converter));
    l.err = epi_align_up(epi_dither_err_size(cfg->panel->tables, cfg->width));
    l.target = epi_align_up(w * (grey ? 1 : 3) * sizeof(int32_t));
    l.hblur = epi_align_up((2 * r + 1) * w * sizeof(int16_t));
    l.scratch = epi_align_up(w * sizeof(int16_t));
    l.source = epi_align_up((r + 1) * w * (grey ? sizeof(int16_t) : sizeof(epi_rgb_t)));
    l.lsrc = grey || cfg->low_memory ? 0 : epi_align_up((r + 1) * w * sizeof(int16_t));
    l.cache = grey ? 0 : epi_align_up(sizeof(epi_intent_cache_t));
    return l;
}

static size_t layout_size(const ws_layout_t* l) {
    return EPI_WS_ALIGN - 1 + l->conv + l->err + l->target + l->hblur + l->scratch + l->source + l->lsrc + l->cache;
}

size_t epi_converter_workspace_size(const epi_config_t* cfg) {
    if (!valid_config(cfg)) {
        return 0;
    }
    ws_layout_t l = layout(cfg);
    return layout_size(&l);
}

epi_err_t epi_converter_init(const epi_config_t* cfg, void* workspace, size_t size, epi_converter_t** out) {
    if (out != NULL) {
        *out = NULL;
    }
    if (workspace == NULL || out == NULL || !valid_config(cfg)) {
        return EPI_ERR_INVALID_ARG;
    }
    ws_layout_t l = layout(cfg);
    if (size < layout_size(&l)) {
        return EPI_ERR_WORKSPACE_TOO_SMALL;
    }
    const epi_panel_t* p = cfg->panel;
    const epi_intent_t* intent = cfg->intent != NULL ? cfg->intent : p->presets[0].intent;

    uint8_t* mem = epi_align_ptr(workspace, EPI_WS_ALIGN);
    struct epi_converter* c = (struct epi_converter*)(void*)mem;
    memset(c, 0, sizeof *c);

    epi_err_t e = epi_intent_init(&c->intent, p->tables, intent);
    if (e != EPI_OK) {
        return e;
    }

    mem += l.conv;
    void* err_mem = mem;
    mem += l.err;
    c->target = mem;
    mem += l.target;
    c->hblur = (int16_t*)(void*)mem;
    mem += l.hblur;
    c->scratch = (int16_t*)(void*)mem;
    mem += l.scratch;
    c->source = mem;
    mem += l.source;
    c->lsrc = l.lsrc != 0 ? (int16_t*)(void*)mem : NULL;
    mem += l.lsrc;
    c->cache = l.cache != 0 ? (epi_intent_cache_t*)(void*)mem : NULL;

    c->tables = p->tables;
    c->width = cfg->width;
    c->height = cfg->height;
    for (size_t i = 0; i < p->ink_count; i++) {
        c->code[i] = p->inks[i].code;
        if (p->tables->kind == EPI_PANEL_GREY) {
            const epi_rgb_t m = p->inks[i].measured;
            c->ink_lin[i][0] = (int32_t)epi_srgb_to_lin_q16[m.r];
            c->ink_lin[i][1] = (int32_t)epi_srgb_to_lin_q16[m.g];
            c->ink_lin[i][2] = (int32_t)epi_srgb_to_lin_q16[m.b];
        }
    }
    epi_dither_init(&c->dither, p->tables, cfg->width, err_mem);

    *out = c;
    return EPI_OK;
}

epi_err_t epi_converter_push(epi_converter_t* c, const epi_rgb_t* row) {
    if (c == NULL || row == NULL) {
        return EPI_ERR_INVALID_ARG;
    }
    if (c->pushed >= c->height) {
        return EPI_ERR_FINISHED;
    }
    const uint32_t r = c->tables->kernel_radius;
    /* Caller did not drain: accepting this row would overwrite one a
     * pending output row still needs. */
    if (c->pushed - c->popped > r) {
        assert(!"epi_converter_push: pop until not OK after every push");
        return EPI_ERR_NOT_DRAINED;
    }
    const size_t w = c->width;
    const uint32_t i = c->pushed;
    const size_t slot = (size_t)(i % (r + 1)) * w;
    const bool grey = c->tables->kind == EPI_PANEL_GREY;
    int16_t* lrow = grey ? (int16_t*)c->source + slot : c->lsrc != NULL ? c->lsrc + slot : c->scratch;
    if (!grey) {
        memcpy((epi_rgb_t*)c->source + slot, row, w * sizeof *row);
    }
    epi_intent_lstar_row(row, lrow, c->width);
    epi_blur_h(c->tables, lrow, c->hblur + (size_t)(i % (2 * r + 1)) * w, c->width);
    c->pushed = i + 1;
    return EPI_OK;
}

/* The ditherer leaves palette indices in the row; these become ink codes in place. */
static void indices_to_codes(const epi_converter_t* c, uint8_t* row) {
    const size_t w = c->width;
    for (size_t x = 0; x < w; x++) {
        row[x] = c->code[row[x]];
    }
}

/* S2's vertical pass, S1 again (colour) and S3–S6 for the next output
 * row, into c->target; EPI_OK, or why the row cannot be made yet. */
static epi_err_t next_target(epi_converter_t* c) {
    if (c->popped >= c->height) {
        return EPI_ERR_FINISHED;
    }
    const int32_t r = c->tables->kernel_radius, last = (int32_t)c->height - 1;
    const int32_t y = (int32_t)c->popped;
    const int32_t need = y + r < last ? y + r : last;
    if ((int32_t)c->pushed <= need) {
        return EPI_ERR_NOT_READY;
    }
    const size_t w = c->width;
    const uint32_t hslots = (uint32_t)(2 * r + 1);
    const int16_t* rows[2 * EPI_MAX_KERNEL_RADIUS + 1];
    for (int32_t j = 0; j <= 2 * r; j++) {
        int32_t yy = y + j - r;
        yy = yy < 0 ? 0 : (yy > last ? last : yy);
        rows[j] = c->hblur + (size_t)((uint32_t)yy % hslots) * w;
    }
    epi_blur_v(c->tables, rows, c->scratch, c->width);
    const size_t slot = (size_t)(c->popped % (uint32_t)(r + 1)) * w;
    if (c->tables->kind == EPI_PANEL_GREY) {
        epi_intent_grey_row(&c->intent, (int16_t*)c->source + slot, c->scratch, c->target, c->width);
    } else {
        epi_intent_row(
            &c->intent,
            (epi_rgb_t*)c->source + slot,
            c->lsrc != NULL ? c->lsrc + slot : NULL,
            c->scratch,
            c->cache,
            c->target,
            c->width
        );
    }
    return EPI_OK;
}

epi_err_t epi_converter_pop(epi_converter_t* c, uint8_t* out_row) {
    if (c == NULL || out_row == NULL || (c->popped > 0 && c->undithered)) {
        return EPI_ERR_INVALID_ARG;
    }
    const epi_err_t e = next_target(c);
    if (e != EPI_OK) {
        return e;
    }
    if (c->tables->kind == EPI_PANEL_GREY) {
        epi_dither_grey_row(&c->dither, c->target, out_row);
    } else {
        epi_dither_row(&c->dither, c->target, out_row);
    }
    indices_to_codes(c, out_row);
    c->popped++;
    return EPI_OK;
}

/* Linear sRGB Q16 to sRGB8 by the preview's rule, after clamping to [0, 1]. */
static uint8_t lin_to_srgb8(int32_t lin) {
    return epi_srgb8_from_lin_q16((uint32_t)(lin < 0 ? 0 : lin > EPI_Q16_ONE ? EPI_Q16_ONE : lin));
}

/* The grey target as a colour: the ditherer's coverage toe, then the two
 * adjacent levels' measured linear colours mixed by the coverage. */
static epi_rgb_t grey_colour(const epi_converter_t* c, const epi_grey_tables_t* tb, int32_t t) {
    const unsigned n = tb->base.ink_count;
    int32_t tp = epi_dither_grey_toe(&c->dither, t);
    /* Beyond the end levels the mix gives that level's colour exactly. */
    tp = tp < tb->level_y[0] ? tb->level_y[0] : tp > tb->level_y[n - 1] ? tb->level_y[n - 1] : tp;
    unsigned g = 0;
    while (g + 2 < n && tp >= tb->level_y[g + 1]) {
        g++;
    }
    const int64_t gap = tb->level_y[g + 1] - tb->level_y[g];
    const int64_t k = tp - tb->level_y[g]; /* coverage k / gap of level g + 1 */
    uint8_t out[3];
    for (int ch = 0; ch < 3; ch++) {
        const int64_t l0 = c->ink_lin[g][ch], l1 = c->ink_lin[g + 1][ch];
        /* A mix of two values in [0, 1]: no clamp needed. */
        out[ch] = epi_srgb8_from_lin_q16((uint32_t)((l0 * (gap - k) + l1 * k + gap / 2) / gap));
    }
    return (epi_rgb_t){out[0], out[1], out[2]};
}

epi_err_t epi_converter_pop_undithered(epi_converter_t* c, epi_rgb_t* out_row) {
    if (c == NULL || out_row == NULL || (c->popped > 0 && !c->undithered)) {
        return EPI_ERR_INVALID_ARG;
    }
    const epi_err_t e = next_target(c);
    if (e != EPI_OK) {
        return e;
    }
    const size_t w = c->width;
    if (c->tables->kind == EPI_PANEL_GREY) {
        const epi_grey_tables_t* tb = epi_grey_tables(c->tables);
        const int32_t* t = c->target;
        for (size_t x = 0; x < w; x++) {
            out_row[x] = grey_colour(c, tb, t[x]);
        }
    } else {
        /* The target is linear sRGB in the inks' own space (an ink's is
         * epi_srgb_to_lin_q16 of its measured colour). */
        const int32_t (*t)[3] = c->target;
        for (size_t x = 0; x < w; x++) {
            out_row[x] = (epi_rgb_t){lin_to_srgb8(t[x][0]), lin_to_srgb8(t[x][1]), lin_to_srgb8(t[x][2])};
        }
    }
    c->undithered = true;
    c->popped++;
    return EPI_OK;
}
