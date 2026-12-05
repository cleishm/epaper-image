/*
 * Tests for colour panels built at runtime (docs/design.md, "Colour panels from
 * inks"; src/epi_colour_panel.c).
 *
 * A successful init costs about 400,000 in-gamut tests, plus about 370,000
 * evaluations of the colour stages for its colour lookup table. This file also
 * runs under QEMU, so the few panels it builds are built once and shared. Each
 * panel uses about 300 KB of heap. Where the heap is too small
 * (EPI_TEST_INK_COLOUR_PANELS), the tests that build one are ignored. The ink sets
 * other than EL133UF1's are plausible measured inks, not calibrations.
 */
#include "epaper_image.h"
#include "epi_intent.h"
#include "epi_intent_stages.h"
#include "epi_math.h"
#include "epi_panel_tables.h"
#include "test_util.h"
#include "unity.h"

#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define INK(code, r, g, b)                                                                                             \
    {                                                                                                                  \
        (code), {(r), (g), (b)}, {                                                                                     \
            (r), (g), (b)                                                                                              \
        }                                                                                                              \
    }

/* The smallest kind of set that can pass: white and black, with three inks around
 * the neutral axis. */
static const epi_ink_t inks5[5] = {
    INK(0, 45, 45, 50),
    INK(1, 200, 200, 195),
    INK(2, 170, 50, 50),
    INK(3, 60, 140, 90),
    INK(4, 60, 80, 170),
};

/* 7-colour ACeP-like. */
static const epi_ink_t inks7[7] = {
    INK(0, 45, 45, 50),
    INK(1, 205, 205, 200),
    INK(2, 70, 130, 90),
    INK(3, 60, 80, 160),
    INK(4, 170, 60, 60),
    INK(5, 210, 190, 70),
    INK(6, 190, 120, 70),
};
#define INKS7_WHITE 1

/* The corners of a cube in linear sRGB, so a parallelepiped in XYZ. */
static const epi_ink_t cube8[8] = {
    INK(0, 40, 40, 40),
    INK(1, 220, 40, 40),
    INK(2, 40, 220, 40),
    INK(3, 40, 40, 220),
    INK(4, 220, 220, 40),
    INK(5, 220, 40, 220),
    INK(6, 40, 220, 220),
    INK(7, 220, 220, 220),
};

/* A panel's storage, on the heap. A colour panel's is about 300 KB. It is allocated on first use and never freed,
 * so a panel built in it stays valid. */
#define STORAGE_SIZE ((size_t)6 * EPI_LUT_NODES + EPI_LUT_FLAG_BYTES + 4096)

typedef struct {
    unsigned char* p;
} storage_t;

static unsigned char* bytes(storage_t* st) {
    if (st->p == NULL) {
        st->p = xmalloc(STORAGE_SIZE);
    }
    return st->p;
}

/* Built off alignment on purpose: the storage needs no particular alignment. */
static const epi_panel_t* build_cfg(storage_t* st, const epi_colour_panel_config_t* cfg) {
    size_t size = epi_colour_panel_size(cfg);
    TEST_ASSERT_NOT_EQUAL(0, size);
    TEST_ASSERT_TRUE(size + 3 <= STORAGE_SIZE);
    const epi_panel_t* p = NULL;
    TEST_ASSERT_EQUAL_INT(EPI_OK, epi_colour_panel_init(cfg, bytes(st) + 3, size, &p, NULL));
    TEST_ASSERT_NOT_NULL(p);
    return p;
}

static const epi_panel_t* build_neutral(
    storage_t* st,
    const epi_ink_t* inks,
    size_t n,
    float sigma,
    const epi_neutral_knot_t* knots,
    size_t knot_count
) {
    epi_colour_panel_config_t cfg = {"TEST", 640, 480, inks, n, sigma, NULL, NULL, knots, knot_count, NULL};
    return build_cfg(st, &cfg);
}

static const epi_panel_t* build(storage_t* st, const epi_ink_t* inks, size_t n, float sigma) {
    return build_neutral(st, inks, n, sigma, NULL, 0);
}

/* The knots of tools/panelgen/measurements/el133uf1-neutral-2026-11-05.json, which
 * panelgen derives the shipped table from. */
static const epi_neutral_knot_t el133_neutral[14] = {
    {36.0f, 0.0f, 0.0f},
    {39.4f, 0.0f, -1.2f},
    {42.7f, 0.6f, -5.1f},
    {46.8f, 1.0f, -6.5f},
    {51.9f, 1.6f, -9.7f},
    {57.7f, 4.7f, -13.5f},
    {61.0f, 6.5f, -11.7f},
    {64.4f, 4.3f, -9.8f},
    {71.3f, 3.8f, -8.6f},
    {78.2f, 2.7f, -8.5f},
    {81.0f, 2.0f, -6.2f},
    {86.0f, 2.0f, -4.8f},
    {91.0f, 0.8f, -2.3f},
    {93.4f, 0.0f, 0.0f},
};

/* The grid of tools/panelgen/measurements/el133uf1-cast-field-2026-11-27.json; its offsets are the generated
 * panel's, which test_colour_panel_el133uf1 holds to the JSON's by the ID. */
static const epi_cast_field_t* el133_field(void) {
    static epi_cast_field_t f = {30, -20, -50, 15, 15, 25, NULL};
    f.offsets = epi_colour_tables(epi_panel_el133uf1.tables)->cast_field.offsets;
    return &f;
}

/* The shipped panel's inputs, so its ID matches too. */
static const epi_panel_t* panel_el133(void) {
    static storage_t st;
    static const epi_panel_t* p;
    if (p == NULL) {
        const epi_panel_t* g = &epi_panel_el133uf1;
        const epi_colour_panel_config_t cfg = {
            g->name,
            g->width,
            g->height,
            g->inks,
            g->ink_count,
            g->detail_sigma,
            NULL,
            NULL,
            el133_neutral,
            14,
            el133_field()
        };
        p = build_cfg(&st, &cfg);
    }
    return p;
}

static const epi_panel_t* panel_inks7(void) {
    static storage_t st;
    static const epi_panel_t* p;
    if (p == NULL) {
        p = build(&st, inks7, 7, 5.0f);
    }
    return p;
}

static const epi_panel_t* panel_cube(void) {
    static storage_t st;
    static const epi_panel_t* p;
    if (p == NULL) {
        p = build(&st, cube8, 8, 1.0f);
    }
    return p;
}

/* ---- the structure of the config ---------------------------------------------- */

void test_colour_panel_validation(void) {
    SKIP_UNLESS_INK_COLOUR_PANELS();
    static storage_t st;
    const epi_panel_t sentinel = {0};
    const epi_colour_panel_config_t ok = {"TEST", 800, 480, inks5, 5, 6.0f, NULL, NULL, NULL, 0, NULL};
    size_t size = epi_colour_panel_size(&ok);
    TEST_ASSERT_NOT_EQUAL(0, size);

    TEST_ASSERT_EQUAL_size_t(0, epi_colour_panel_size(NULL));
    const epi_panel_t* p = &sentinel;
    const char* why = "stale";
    TEST_ASSERT_EQUAL_INT(EPI_ERR_INVALID_ARG, epi_colour_panel_init(NULL, bytes(&st), size, &p, &why));
    TEST_ASSERT_NULL(p);
    TEST_ASSERT_EQUAL_STRING("config is NULL", why);
    p = &sentinel;
    why = "stale";
    TEST_ASSERT_EQUAL_INT(EPI_ERR_INVALID_ARG, epi_colour_panel_init(&ok, NULL, size, &p, &why));
    TEST_ASSERT_NULL(p);
    TEST_ASSERT_EQUAL_STRING("storage or out is NULL", why);
    why = "stale";
    TEST_ASSERT_EQUAL_INT(EPI_ERR_INVALID_ARG, epi_colour_panel_init(&ok, bytes(&st), size, NULL, &why));
    TEST_ASSERT_EQUAL_STRING("storage or out is NULL", why);
    /* An invalid config is reported as such even when the storage is NULL too. */
    const epi_colour_panel_config_t four_inks = {"TEST", 800, 480, inks5, 4, 6.0f, NULL, NULL, NULL, 0, NULL};
    why = "stale";
    TEST_ASSERT_EQUAL_INT(EPI_ERR_INVALID_ARG, epi_colour_panel_init(&four_inks, NULL, 0, &p, &why));
    TEST_ASSERT_EQUAL_STRING("a colour panel needs 5 to 16 inks", why);
    /* A NULL reason is accepted, on every kind of return. */
    TEST_ASSERT_EQUAL_INT(EPI_ERR_INVALID_ARG, epi_colour_panel_init(NULL, bytes(&st), size, &p, NULL));
    TEST_ASSERT_EQUAL_INT(EPI_ERR_INVALID_ARG, epi_colour_panel_init(&ok, bytes(&st), size, NULL, NULL));
    p = &sentinel;
    why = "stale";
    TEST_ASSERT_EQUAL_INT(EPI_ERR_WORKSPACE_TOO_SMALL, epi_colour_panel_init(&ok, bytes(&st), size - 1, &p, &why));
    TEST_ASSERT_NULL(p);
    TEST_ASSERT_NULL(why);
    why = "stale";
    TEST_ASSERT_EQUAL_INT(EPI_ERR_WORKSPACE_TOO_SMALL, epi_colour_panel_init(&ok, bytes(&st), 0, &p, &why));
    TEST_ASSERT_NULL(why);
    TEST_ASSERT_EQUAL_INT(EPI_ERR_WORKSPACE_TOO_SMALL, epi_colour_panel_init(&ok, bytes(&st), 0, &p, NULL));
    /* The structure is judged before the size, and the size before the inks. */
    epi_colour_panel_config_t dud = ok;
    dud.ink_count = 4;
    why = "stale";
    TEST_ASSERT_EQUAL_INT(EPI_ERR_INVALID_ARG, epi_colour_panel_init(&dud, bytes(&st), 0, &p, &why));
    TEST_ASSERT_EQUAL_STRING("a colour panel needs 5 to 16 inks", why);
    static const epi_ink_t same[5] = {
        INK(0, 100, 100, 100),
        INK(1, 100, 100, 100),
        INK(2, 100, 100, 100),
        INK(3, 100, 100, 100),
        INK(4, 100, 100, 100)
    };
    dud = ok;
    dud.inks = same;
    dud.ink_count = 5;
    why = "stale";
    TEST_ASSERT_EQUAL_INT(EPI_ERR_WORKSPACE_TOO_SMALL, epi_colour_panel_init(&dud, bytes(&st), 0, &p, &why));
    TEST_ASSERT_NULL(why);
    /* Success clears a stale reason. */
    why = "stale";
    TEST_ASSERT_EQUAL_INT(EPI_OK, epi_colour_panel_init(&ok, bytes(&st), size, &p, &why));
    TEST_ASSERT_NOT_NULL(p);
    TEST_ASSERT_NULL(why);

    static const char* const count_reason = "a colour panel needs 5 to 16 inks";
    static const char* const sigma_reason = "detail sigma outside (0, 10.5]";
    static const char* const knot_l_reason = "neutral knot L* outside [0, 100]";
    static const char* const knot_ab_reason = "neutral knot a* or b* outside [-30, 30]";
    static const char* const knot_order_reason = "neutral knot L* not strictly ascending";
    const float qnan = bits_f(0x7FC00000u), finf = bits_f(0x7F800000u);
    epi_neutral_knot_t knots[17];
    for (int i = 0; i < 17; i++) {
        knots[i] = (epi_neutral_knot_t){(float)(i * 6), 1.0f, -1.0f};
    }
    /* Two knots, one value of which breaks a rule. */
    const epi_neutral_knot_t bad_knots[][2] = {
        {{-0.1f, 0, 0}, {50, 0, 0}},
        {{0, 0, 0}, {100.1f, 0, 0}},
        {{qnan, 0, 0}, {50, 0, 0}},
        {{0, 0, 0}, {finf, 0, 0}},
        {{10, 30.1f, 0}, {50, 0, 0}},
        {{10, 0, 0}, {50, 0, -30.1f}},
        {{10, qnan, 0}, {50, 0, 0}},
        {{10, 0, -finf}, {50, 0, 0}},
        {{50, 0, 0}, {50, 0, 0}},
        {{50, 0, 0}, {40, 0, 0}},
    };
    const char* const bad_knot_reason[] = {
        knot_l_reason,
        knot_l_reason,
        knot_l_reason,
        knot_l_reason,
        knot_ab_reason,
        knot_ab_reason,
        knot_ab_reason,
        knot_ab_reason,
        knot_order_reason,
        knot_order_reason,
    };
    enum { NBAD_KNOTS = sizeof bad_knots / sizeof bad_knots[0] };
    /* Fields of 2 x 2 x 2 nodes, one value of which breaks a rule (a count is judged before the offsets are read). */
    static int16_t offsets[2 * 8];
    static const int16_t bad_offsets[][2] = {{0, -7681}, {7681, 0}, {INT16_MIN, 0}, {0, INT16_MAX}};
    const epi_cast_field_t field_ok = {0, -128, 127, 2, 2, 2, offsets};
    epi_cast_field_t bad_fields[13];
    const char* const bad_field_reason[13] = {
        "cast field count outside 2..32",
        "cast field count outside 2..32",
        "cast field count outside 2..32",
        "cast field count outside 2..32",
        "cast field count outside 2..32",
        "cast field count outside 2..32",
        "cast field L* origin outside [0, 95]",
        "cast field L* origin outside [0, 95]",
        "cast field offsets is NULL",
        "cast field offset outside [-30, 30]",
        "cast field offset outside [-30, 30]",
        "cast field offset outside [-30, 30]",
        "cast field offset outside [-30, 30]",
    };
    for (int i = 0; i < 13; i++) {
        bad_fields[i] = field_ok;
    }
    bad_fields[0].lstar_count = 1;
    bad_fields[1].lstar_count = 33;
    bad_fields[2].a_count = 1;
    bad_fields[3].a_count = 33;
    bad_fields[4].b_count = 0;
    bad_fields[5].b_count = 33;
    bad_fields[6].lstar0 = -1;
    bad_fields[7].lstar0 = 96;
    bad_fields[8].offsets = NULL;
    for (int i = 0; i < 4; i++) {
        bad_fields[9 + i].offsets = bad_offsets[i];
    }
    enum { NBAD_FIELDS = sizeof bad_fields / sizeof bad_fields[0] };
    const char* bad_reason[15 + NBAD_KNOTS + NBAD_FIELDS];
    epi_colour_panel_config_t bad[15 + NBAD_KNOTS + NBAD_FIELDS];
    size_t nbad = 0;
    bad_reason[nbad] = "name or inks is NULL";
    bad[nbad] = ok, bad[nbad++].name = NULL;
    bad_reason[nbad] = "name or inks is NULL";
    bad[nbad] = ok, bad[nbad++].inks = NULL;
    bad_reason[nbad] = "zero width or height";
    bad[nbad] = ok, bad[nbad++].width = 0;
    bad_reason[nbad] = "zero width or height";
    bad[nbad] = ok, bad[nbad++].height = 0;
    bad_reason[nbad] = count_reason;
    bad[nbad] = ok, bad[nbad++].ink_count = 0;
    bad_reason[nbad] = count_reason;
    bad[nbad] = ok, bad[nbad++].ink_count = 4;
    bad_reason[nbad] = count_reason;
    bad[nbad] = ok, bad[nbad++].ink_count = 17;
    bad_reason[nbad] = sigma_reason;
    bad[nbad] = ok, bad[nbad++].detail_sigma = 0.0f;
    bad_reason[nbad] = sigma_reason;
    bad[nbad] = ok, bad[nbad++].detail_sigma = -1.0f;
    bad_reason[nbad] = sigma_reason;
    bad[nbad] = ok, bad[nbad++].detail_sigma = 10.51f;
    bad_reason[nbad] = sigma_reason;
    bad[nbad] = ok, bad[nbad++].detail_sigma = bits_f(0x7F800000u); /* inf */
    bad_reason[nbad] = sigma_reason;
    bad[nbad] = ok, bad[nbad++].detail_sigma = bits_f(0x7FC00000u); /* NaN */
    bad_reason[nbad] = "more than 16 neutral knots";
    bad[nbad] = ok, bad[nbad].neutral = knots, bad[nbad++].neutral_count = 17;
    bad_reason[nbad] = "neutral knots and neutral count disagree";
    bad[nbad] = ok, bad[nbad++].neutral_count = 1;
    bad_reason[nbad] = "neutral knots and neutral count disagree";
    bad[nbad] = ok, bad[nbad++].neutral = knots;
    for (size_t i = 0; i < NBAD_KNOTS; i++) {
        bad_reason[nbad] = bad_knot_reason[i];
        bad[nbad] = ok, bad[nbad].neutral = bad_knots[i], bad[nbad++].neutral_count = 2;
    }
    for (size_t i = 0; i < NBAD_FIELDS; i++) {
        bad_reason[nbad] = bad_field_reason[i];
        bad[nbad] = ok, bad[nbad++].cast_field = &bad_fields[i];
    }
    TEST_ASSERT_EQUAL_size_t(sizeof bad / sizeof bad[0], nbad);
    for (size_t i = 0; i < nbad; i++) {
        TEST_ASSERT_EQUAL_size_t(0, epi_colour_panel_size(&bad[i]));
        p = &sentinel;
        why = "stale";
        TEST_ASSERT_EQUAL_INT(EPI_ERR_INVALID_ARG, epi_colour_panel_init(&bad[i], bytes(&st), STORAGE_SIZE, &p, &why));
        TEST_ASSERT_NULL(p);
        TEST_ASSERT_EQUAL_STRING(bad_reason[i], why);
    }

    /* The size doesn't look at the inks, and doesn't depend on the structure. */
    static const epi_ink_t all_black[5] = {
        INK(0, 0, 0, 0), INK(1, 0, 0, 0), INK(2, 0, 0, 0), INK(3, 0, 0, 0), INK(4, 0, 0, 0)
    };
    epi_colour_panel_config_t cfg = {"TEST", 1, 1, all_black, 5, FLT_TRUE_MIN, NULL, NULL, NULL, 0, NULL};
    TEST_ASSERT_EQUAL_size_t(size, epi_colour_panel_size(&cfg));
    cfg.detail_sigma = 10.5f;
    TEST_ASSERT_EQUAL_size_t(size, epi_colour_panel_size(&cfg));
    /* The knots' range ends, and the most knots. */
    const epi_neutral_knot_t ends[2] = {{0.0f, -30.0f, 30.0f}, {100.0f, 30.0f, -30.0f}};
    cfg.neutral = ends;
    cfg.neutral_count = 2;
    TEST_ASSERT_EQUAL_size_t(size, epi_colour_panel_size(&cfg));
    cfg.neutral = knots;
    cfg.neutral_count = 16;
    TEST_ASSERT_EQUAL_size_t(size, epi_colour_panel_size(&cfg));
    /* A field's range ends: the offsets' and L* origin's, and 32 nodes on each axis in turn. */
    offsets[0] = -7680;
    offsets[15] = 7680;
    cfg.cast_field = &field_ok;
    TEST_ASSERT_EQUAL_size_t(size, epi_colour_panel_size(&cfg));
    epi_cast_field_t f = field_ok;
    f.lstar0 = 95;
    cfg.cast_field = &f;
    TEST_ASSERT_EQUAL_size_t(size, epi_colour_panel_size(&cfg));
    int16_t* big = xmalloc(2 * 32 * 4 * sizeof *big);
    memset(big, 0, 2 * 32 * 4 * sizeof *big);
    for (int axis = 0; axis < 3; axis++) {
        f = field_ok;
        f.offsets = big;
        *(axis == 0 ? &f.lstar_count : axis == 1 ? &f.a_count : &f.b_count) = 32;
        TEST_ASSERT_EQUAL_size_t(size, epi_colour_panel_size(&cfg));
    }
    free(big);
}

/* ---- the presets ------------------------------------------------------------------ */

void test_colour_panel_presets(void) {
    TEST_ASSERT_EQUAL_size_t(epi_panel_el133uf1.preset_count, EPI_COLOUR_PRESET_COUNT);
    for (size_t i = 0; i < EPI_COLOUR_PRESET_COUNT; i++) {
        const epi_preset_t* a = &epi_colour_presets[i];
        const epi_preset_t* b = &epi_panel_el133uf1.presets[i];
        TEST_ASSERT_EQUAL_STRING(b->name, a->name);
        TEST_ASSERT_TRUE(a->intent->tone == b->intent->tone);
        TEST_ASSERT_TRUE(a->intent->detail == b->intent->detail);
        TEST_ASSERT_TRUE(a->intent->adapt == b->intent->adapt);
        TEST_ASSERT_TRUE(a->intent->vibrance == b->intent->vibrance);
        TEST_ASSERT_TRUE(a->intent->veil == b->intent->veil);
        TEST_ASSERT_TRUE(a->intent->lift == b->intent->lift);
    }
}

/* ---- EL133UF1 ---------------------------------------------------------------------- */

/* Every field of p's tables, exactly: const panels come from this derivation, so
 * this is where the generated tables and the runtime's meet on every target. */
static void assert_tables_equal_generated(const epi_panel_t* p) {
    const epi_colour_tables_t* t = epi_colour_tables(p->tables);
    const epi_colour_tables_t* r = epi_colour_tables(epi_panel_el133uf1.tables);
    TEST_ASSERT_EQUAL_UINT8(r->base.kind, t->base.kind);
    TEST_ASSERT_EQUAL_UINT8(r->base.ink_count, t->base.ink_count);
    TEST_ASSERT_EQUAL_UINT8(r->base.kernel_radius, t->base.kernel_radius);
    TEST_ASSERT_EQUAL_UINT16_ARRAY(r->base.kernel, t->base.kernel, 2 * EPI_MAX_KERNEL_RADIUS + 1);
    TEST_ASSERT_EQUAL_INT32_ARRAY(r->white_xyz, t->white_xyz, 3);
    TEST_ASSERT_EQUAL_INT32_ARRAY(r->black_xyz, t->black_xyz, 3);
    TEST_ASSERT_EQUAL_INT32_ARRAY(&r->lin_to_panel_adapt[0][0], &t->lin_to_panel_adapt[0][0], 9);
    TEST_ASSERT_EQUAL_INT32_ARRAY(&r->lin_to_panel_bpc[0][0], &t->lin_to_panel_bpc[0][0], 9);
    TEST_ASSERT_EQUAL_INT32_ARRAY(&r->xyz_to_lin[0][0], &t->xyz_to_lin[0][0], 9);
    TEST_ASSERT_EQUAL_INT32_ARRAY(&r->lin_to_lms[0][0], &t->lin_to_lms[0][0], 9);
    TEST_ASSERT_EQUAL_INT32_ARRAY(&r->lms_to_oklab[0][0], &t->lms_to_oklab[0][0], 9);
    TEST_ASSERT_EQUAL_UINT8(r->hull_face_count, t->hull_face_count);
    TEST_ASSERT_EQUAL_INT32_ARRAY(&r->hull_n[0][0], &t->hull_n[0][0], 3 * EPI_MAX_HULL_FACES);
    TEST_ASSERT_EQUAL_INT64_ARRAY(r->hull_d, t->hull_d, EPI_MAX_HULL_FACES);
    TEST_ASSERT_EQUAL_INT32(r->lstar_min, t->lstar_min);
    TEST_ASSERT_EQUAL_INT32(r->lstar_max, t->lstar_max);
    TEST_ASSERT_EQUAL_UINT16_ARRAY(r->cusp_lstar, t->cusp_lstar, 360);
    TEST_ASSERT_EQUAL_INT32_ARRAY(&r->ink_lin[0][0], &t->ink_lin[0][0], 3 * EPI_MAX_INKS);
    TEST_ASSERT_EQUAL_INT32_ARRAY(&r->ink_oklab[0][0], &t->ink_oklab[0][0], 3 * EPI_MAX_INKS);
    TEST_ASSERT_EQUAL_INT32_ARRAY(r->nhat, t->nhat, 3);
    TEST_ASSERT_EQUAL_UINT8(r->has_neutral, t->has_neutral);
    TEST_ASSERT_EQUAL_INT16_ARRAY(&r->neutral_q8[0][0], &t->neutral_q8[0][0], 2 * EPI_NEUTRAL_LEN);
    TEST_ASSERT_EQUAL_UINT8(r->has_cast_field, t->has_cast_field);
    const epi_cast_field_t *rf = &r->cast_field, *tf = &t->cast_field;
    TEST_ASSERT_EQUAL_INT8(rf->lstar0, tf->lstar0);
    TEST_ASSERT_EQUAL_INT8(rf->a0, tf->a0);
    TEST_ASSERT_EQUAL_INT8(rf->b0, tf->b0);
    TEST_ASSERT_EQUAL_UINT8(rf->lstar_count, tf->lstar_count);
    TEST_ASSERT_EQUAL_UINT8(rf->a_count, tf->a_count);
    TEST_ASSERT_EQUAL_UINT8(rf->b_count, tf->b_count);
    TEST_ASSERT_EQUAL_INT16_ARRAY(rf->offsets, tf->offsets, 2 * rf->lstar_count * rf->a_count * rf->b_count);
    /* The colour lookup table's nodes and flags. The flags are computed in init-time double, so this check is what
     * makes sure they are the same bits on every target. */
    TEST_ASSERT_EQUAL_INT16_ARRAY(r->lut_nodes, t->lut_nodes, 3 * EPI_LUT_NODES);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(r->lut_flags, t->lut_flags, EPI_LUT_FLAG_BYTES);
}

void test_colour_panel_el133uf1(void) {
    SKIP_UNLESS_INK_COLOUR_PANELS();
    const epi_panel_t* p = panel_el133();
    TEST_ASSERT_TRUE(p->presets == epi_colour_presets);
    TEST_ASSERT_EQUAL_size_t(EPI_COLOUR_PRESET_COUNT, p->preset_count);
    TEST_ASSERT_EQUAL_size_t(6, p->ink_count);
    TEST_ASSERT_EQUAL_MEMORY(epi_panel_el133uf1.inks, p->inks, 6 * sizeof p->inks[0]);
    assert_tables_equal_generated(p);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(epi_panel_el133uf1.id, p->id, sizeof p->id);
}

/* ---- the neutral cast ------------------------------------------------------------ */

void test_colour_panel_neutral(void) {
    SKIP_UNLESS_INK_COLOUR_PANELS();
    /* Each knot's offset lands at its L*, linear between knots, zero outside them. */
    static storage_t st;
    const epi_neutral_knot_t knots[3] = {{20.0f, 3.0f, -3.0f}, {40.0f, -6.0f, 9.5f}, {70.0f, 1.0f, 2.0f}};
    const epi_colour_tables_t* t = epi_colour_tables(build_neutral(&st, inks5, 5, 2.0f, knots, 3)->tables);
    TEST_ASSERT_EQUAL_UINT8(1, t->has_neutral);
    static const struct {
        int l;
        int16_t a, b;
    } want[] = {
        {20, 768, -768},   /* knot */
        {25, 192, 32},     /* (0.75, 0.125) */
        {30, -384, 832},   /* (-1.5, 3.25) */
        {40, -1536, 2432}, /* knot */
        {55, -640, 1472},  /* (-2.5, 5.75) */
        {70, 256, 512},    /* knot */
    };
    for (size_t i = 0; i < sizeof want / sizeof want[0]; i++) {
        TEST_ASSERT_EQUAL_INT16(want[i].a, t->neutral_q8[want[i].l][0]);
        TEST_ASSERT_EQUAL_INT16(want[i].b, t->neutral_q8[want[i].l][1]);
    }
    for (int l = 0; l < EPI_NEUTRAL_LEN; l++) {
        if (l < 20 || l > 70) {
            TEST_ASSERT_EQUAL_INT16(0, t->neutral_q8[l][0]);
            TEST_ASSERT_EQUAL_INT16(0, t->neutral_q8[l][1]);
        }
    }

    /* Without knots there is no table, and the stage leaves every colour as S4 made it. */
    const epi_panel_t* p = panel_inks7();
    const epi_colour_tables_t* t7 = epi_colour_tables(p->tables);
    TEST_ASSERT_EQUAL_UINT8(0, t7->has_neutral);
    for (int l = 0; l < EPI_NEUTRAL_LEN; l++) {
        TEST_ASSERT_EQUAL_INT16(0, t7->neutral_q8[l][0]);
        TEST_ASSERT_EQUAL_INT16(0, t7->neutral_q8[l][1]);
    }
    epi_intent_ctx_t ctx;
    TEST_ASSERT_EQUAL_INT(EPI_OK, epi_intent_init(&ctx, p->tables, p->presets[0].intent));
    for (int v = 0; v < 256; v += 17) {
        const epi_rgb_t cols[2] = {{(uint8_t)v, (uint8_t)v, (uint8_t)v}, {(uint8_t)v, 128, (uint8_t)(255 - v)}};
        for (int c = 0; c < 2; c++) {
            int16_t ls;
            int32_t target[3];
            epi_intent_stages_t stages;
            epi_intent_lstar_row(&cols[c], &ls, 1);
            epi_intent_pixel_stages(&ctx, &cols[c], ls, target, &stages);
            TEST_ASSERT_EQUAL_INT32_ARRAY(stages.lab_colour, stages.lab_neutral, 3);
        }
    }
}

/* ---- rejected inks -------------------------------------------------------------- */

static void assert_rejected(const epi_ink_t* inks, size_t n, const char* reason) {
    static storage_t st;
    /* Sizing doesn't look at the inks. */
    const epi_colour_panel_config_t cfg = {"TEST", 800, 480, inks, n, 6.0f, NULL, NULL, NULL, 0, NULL};
    TEST_ASSERT_NOT_EQUAL(0, epi_colour_panel_size(&cfg));
    const epi_panel_t sentinel = {0};
    const epi_panel_t* p = &sentinel;
    const char* public_reason = "stale";
    TEST_ASSERT_EQUAL_INT(
        EPI_ERR_INVALID_ARG, epi_colour_panel_init(&cfg, bytes(&st), STORAGE_SIZE, &p, &public_reason)
    );
    TEST_ASSERT_NULL(p);
    TEST_ASSERT_EQUAL_STRING(reason, public_reason);
}

/* A strongly tinted black: the neutral axis enters the hull above it, so hues
 * towards it peak in chroma at the very bottom of the neutral range. */
static const epi_ink_t tinted_black[5] =
    {INK(0, 0, 0, 120), INK(1, 240, 240, 240), INK(2, 230, 220, 40), INK(3, 200, 30, 30), INK(4, 30, 170, 40)};
#define TINTED_BLACK_REASON "a hue peaks too close to the end of the neutral range; often a strongly tinted black"

void test_colour_panel_rejections(void) {
    SKIP_UNLESS_INK_COLOUR_PANELS();
    /* In one plane through the origin: r = g throughout. */
    static const epi_ink_t coplanar[5] = {
        INK(0, 30, 30, 30),
        INK(1, 200, 200, 200),
        INK(2, 30, 30, 200),
        INK(3, 200, 200, 30),
        INK(4, 100, 100, 60),
    };
    assert_rejected(coplanar, 5, "inks do not span three dimensions");
    static const epi_ink_t duplicates[5] = {
        INK(0, 100, 100, 100),
        INK(1, 100, 100, 100),
        INK(2, 100, 100, 100),
        INK(3, 100, 100, 100),
        INK(4, 100, 100, 100)
    };
    assert_rejected(duplicates, 5, "inks do not span three dimensions");
    static const epi_ink_t collinear[5] = {
        INK(0, 30, 30, 30), INK(1, 100, 100, 100), INK(2, 150, 150, 150), INK(3, 200, 200, 200), INK(4, 60, 60, 60)
    };
    assert_rejected(collinear, 5, "inks do not span three dimensions");

    /* So dark that white's reciprocal wouldn't fit. */
    static const epi_ink_t too_dark[5] = {
        INK(0, 2, 2, 2), INK(1, 14, 14, 14), INK(2, 14, 4, 4), INK(3, 4, 4, 14), INK(4, 4, 14, 4)
    };
    assert_rejected(too_dark, 5, "white ink too dark");
    static const epi_ink_t white_no_blue[5] = {
        INK(0, 40, 40, 40), INK(1, 210, 210, 0), INK(2, 170, 40, 40), INK(3, 50, 70, 150), INK(4, 60, 130, 90)
    };
    assert_rejected(white_no_blue, 5, "white ink has a zero channel");
    /* The blue ink has far more short-wave light than the yellowish white. */
    static const epi_ink_t over_white[5] = {
        INK(0, 40, 40, 40), INK(1, 200, 230, 60), INK(2, 170, 40, 40), INK(3, 40, 70, 255), INK(4, 60, 130, 90)
    };
    assert_rejected(over_white, 5, "ink outside the range the white ink allows");

    /* Black just off the axis, to the far side: the axis meets the hull only at white. */
    static const epi_ink_t off_axis[5] = {
        INK(0, 40, 40, 41), INK(1, 200, 200, 200), INK(2, 170, 40, 40), INK(3, 205, 185, 50), INK(4, 190, 120, 45)
    };
    assert_rejected(off_axis, 5, "neutral axis misses the ink hull");
    /* The same light black as panelgen's test: a contrast of about 2:1. */
    static const epi_ink_t light_black[5] = {
        INK(0, 170, 170, 170),
        INK(1, 240, 240, 240),
        INK(2, 235, 170, 170),
        INK(3, 170, 180, 240),
        INK(4, 175, 235, 180)
    };
    assert_rejected(light_black, 5, "darkest neutral L* is too light for the tone curve");

    assert_rejected(tinted_black, 5, TINTED_BLACK_REASON);
}

/* ---- the white ink ---------------------------------------------------------------- */

/* INK with a nominal colour of its own. */
#define INKN(code, nr, ng, nb, r, g, b)                                                                                \
    {                                                                                                                  \
        (code), {(nr), (ng), (nb)}, {                                                                                  \
            (r), (g), (b)                                                                                              \
        }                                                                                                              \
    }

#define WHITE_REASON "lightest measured ink is not the white ink"

/* The black ink is the darkest measured; its nominal colour must be the darkest
 * nominal too. */
void test_colour_panel_black_is_darkest_nominal(void) {
    SKIP_UNLESS_INK_COLOUR_PANELS();
    /* A yellow measured dark and near neutral, just below the real black: accepted
     * without the check, with source black rendering almost entirely in yellow. */
    static const epi_ink_t dark_yellow[6] = {
        INKN(0, 0, 0, 0, 59, 62, 62),
        INKN(1, 255, 255, 255, 190, 200, 200),
        INKN(2, 255, 255, 0, 61, 61, 48),
        INKN(3, 255, 0, 0, 137, 50, 41),
        INKN(5, 0, 0, 255, 60, 108, 177),
        INKN(6, 0, 255, 0, 87, 125, 107),
    };
    assert_rejected(dark_yellow, 6, "darkest measured ink is not the black ink");
    /* The same inks with no nominal colours skip the check, as for white. */
    static const epi_ink_t no_nominals[6] = {
        INKN(0, 0, 0, 0, 59, 62, 62),
        INKN(1, 0, 0, 0, 190, 200, 200),
        INKN(2, 0, 0, 0, 61, 61, 48),
        INKN(3, 0, 0, 0, 137, 50, 41),
        INKN(5, 0, 0, 0, 60, 108, 177),
        INKN(6, 0, 0, 0, 87, 125, 107),
    };
    static storage_t st;
    build(&st, no_nominals, 6, 6.0f);
}

/* Why init rejected the inks; NULL if it accepted them. */
static const char* init_reason(storage_t* st, const epi_ink_t* inks, size_t n) {
    const epi_colour_panel_config_t cfg = {"TEST", 640, 480, inks, n, 6.0f, NULL, NULL, NULL, 0, NULL};
    const epi_panel_t* p = NULL;
    const char* why = NULL;
    epi_colour_panel_init(&cfg, bytes(st), STORAGE_SIZE, &p, &why);
    return why;
}

/* The white ink is the lightest measured; its nominal colour must be the lightest
 * nominal too. */
void test_colour_panel_white_is_lightest_nominal(void) {
    SKIP_UNLESS_INK_COLOUR_PANELS();
    /* A pale yellow, measured lighter than the white, nominally yellow. */
    static const epi_ink_t pale_yellow[5] = {
        INKN(0, 0, 0, 0, 40, 40, 40),
        INKN(1, 255, 255, 255, 204, 204, 204),
        INKN(2, 255, 255, 0, 216, 213, 183),
        INKN(3, 255, 0, 0, 170, 40, 40),
        INKN(4, 0, 0, 255, 50, 70, 150),
    };
    assert_rejected(pale_yellow, 5, WHITE_REASON);
    static const epi_ink_t bright_yellow[5] = {
        INKN(0, 0, 0, 0, 40, 40, 40),
        INKN(1, 255, 255, 255, 204, 204, 204),
        INKN(2, 255, 255, 0, 235, 225, 60),
        INKN(3, 255, 0, 0, 170, 40, 40),
        INKN(4, 0, 0, 255, 50, 70, 150),
    };
    assert_rejected(bright_yellow, 5, WHITE_REASON);

    /* With every nominal zeroed, or all equal, the check has nothing to compare. */
    epi_ink_t zeroed[5], equal[5];
    memcpy(zeroed, pale_yellow, sizeof zeroed);
    memcpy(equal, pale_yellow, sizeof equal);
    for (int i = 0; i < 5; i++) {
        zeroed[i].nominal = (epi_rgb_t){0, 0, 0};
        equal[i].nominal = (epi_rgb_t){255, 255, 255};
    }
    static storage_t st;
    const char* why = init_reason(&st, zeroed, 5);
    TEST_ASSERT_TRUE(why == NULL || strcmp(why, WHITE_REASON) != 0);
    why = init_reason(&st, equal, 5);
    TEST_ASSERT_TRUE(why == NULL || strcmp(why, WHITE_REASON) != 0);

    /* The white is the lightest nominal too: accepted. */
    static const epi_ink_t consistent[5] = {
        INKN(0, 0, 0, 0, 45, 45, 50),
        INKN(1, 255, 255, 255, 200, 200, 195),
        INKN(2, 255, 0, 0, 170, 50, 50),
        INKN(3, 0, 255, 0, 60, 140, 90),
        INKN(4, 0, 0, 255, 60, 80, 170),
    };
    build(&st, consistent, 5, 6.0f);
}

/* ---- the progress callback ------------------------------------------------------- */

typedef struct {
    const void* self; /* the ctx the callback must be given */
    unsigned calls;
    unsigned cancel_at; /* the done at which to return false; 0 never */
    unsigned bad;       /* calls whose done, total or ctx was wrong */
} probe_t;

static bool probe_progress(void* ctx, unsigned done, unsigned total) {
    probe_t* pr = ctx;
    if (ctx != pr->self || done != pr->calls + 1 || total != EPI_COLOUR_PROGRESS_TOTAL) {
        pr->bad++;
    }
    pr->calls++;
    return done != pr->cancel_at;
}

static epi_err_t init_probed(
    storage_t* st,
    const epi_ink_t* inks,
    size_t n,
    float sigma,
    const epi_neutral_knot_t* knots,
    size_t knot_count,
    const epi_cast_field_t* field,
    probe_t* pr,
    const epi_panel_t** p,
    const char** why
) {
    epi_colour_panel_config_t cfg = {"TEST", 640, 480, inks, n, sigma, probe_progress, pr, knots, knot_count, field};
    pr->self = pr;
    pr->calls = 0;
    pr->bad = 0;
    *p = (const epi_panel_t*)st; /* stale, to see it cleared */
    *why = "stale";
    return epi_colour_panel_init(&cfg, bytes(st) + 3, epi_colour_panel_size(&cfg), p, why);
}

/* Two full derivations: the counting build and the cancel on the last step. The
 * early cancels are first, so the build is also an init into storage that a cancel
 * left behind. */
void test_colour_panel_progress(void) {
    SKIP_UNLESS_INK_COLOUR_PANELS();
    static storage_t st;
    const epi_ink_t* inks = epi_panel_el133uf1.inks;
    const size_t n = epi_panel_el133uf1.ink_count;
    const float sigma = epi_panel_el133uf1.detail_sigma;
    probe_t pr = {0};
    const epi_panel_t* p;
    const char* why;

    pr.cancel_at = 1;
    TEST_ASSERT_EQUAL_INT(
        EPI_ERR_CANCELLED, init_probed(&st, inks, n, sigma, el133_neutral, 14, el133_field(), &pr, &p, &why)
    );
    TEST_ASSERT_NULL(p);
    TEST_ASSERT_NULL(why);
    TEST_ASSERT_EQUAL_UINT(1, pr.calls);
    TEST_ASSERT_EQUAL_UINT(0, pr.bad);

    /* The first step of the colour lookup table, after the cusp search's 360. */
    pr.cancel_at = 361;
    TEST_ASSERT_EQUAL_INT(
        EPI_ERR_CANCELLED, init_probed(&st, inks, n, sigma, el133_neutral, 14, el133_field(), &pr, &p, &why)
    );
    TEST_ASSERT_NULL(p);
    TEST_ASSERT_NULL(why);
    TEST_ASSERT_EQUAL_UINT(361, pr.calls);
    TEST_ASSERT_EQUAL_UINT(0, pr.bad);

    /* Counts to the end, then the same panel as the generated one. */
    pr.cancel_at = 0;
    TEST_ASSERT_EQUAL_INT(EPI_OK, init_probed(&st, inks, n, sigma, el133_neutral, 14, el133_field(), &pr, &p, &why));
    TEST_ASSERT_NOT_NULL(p);
    TEST_ASSERT_NULL(why);
    TEST_ASSERT_EQUAL_UINT(EPI_COLOUR_PROGRESS_TOTAL, pr.calls);
    TEST_ASSERT_EQUAL_UINT(0, pr.bad); /* done 1..total in order, the same total each time, ctx given */
    assert_tables_equal_generated(p);

    /* A false on the last call cancels too. */
    pr.cancel_at = EPI_COLOUR_PROGRESS_TOTAL;
    TEST_ASSERT_EQUAL_INT(
        EPI_ERR_CANCELLED, init_probed(&st, inks, n, sigma, el133_neutral, 14, el133_field(), &pr, &p, &why)
    );
    TEST_ASSERT_NULL(p);
    TEST_ASSERT_NULL(why);
    TEST_ASSERT_EQUAL_UINT(EPI_COLOUR_PROGRESS_TOTAL, pr.calls);
    TEST_ASSERT_EQUAL_UINT(0, pr.bad);
}

/* Inks that are rejected: none of it, or part of it, is reported, and the reason
 * is the usual one. */
void test_colour_panel_progress_rejected(void) {
    SKIP_UNLESS_INK_COLOUR_PANELS();
    static storage_t st;
    probe_t pr = {0};
    const epi_panel_t* p;
    const char* why;

    static const epi_ink_t identical[5] = {
        INK(0, 100, 100, 100),
        INK(1, 100, 100, 100),
        INK(2, 100, 100, 100),
        INK(3, 100, 100, 100),
        INK(4, 100, 100, 100)
    };
    TEST_ASSERT_EQUAL_INT(EPI_ERR_INVALID_ARG, init_probed(&st, identical, 5, 6.0f, NULL, 0, NULL, &pr, &p, &why));
    TEST_ASSERT_NULL(p);
    TEST_ASSERT_EQUAL_STRING("inks do not span three dimensions", why);
    TEST_ASSERT_EQUAL_UINT(0, pr.calls);

    TEST_ASSERT_EQUAL_INT(EPI_ERR_INVALID_ARG, init_probed(&st, tinted_black, 5, 6.0f, NULL, 0, NULL, &pr, &p, &why));
    TEST_ASSERT_NULL(p);
    TEST_ASSERT_EQUAL_STRING(TINTED_BLACK_REASON, why);
    TEST_ASSERT_TRUE(pr.calls < 360); /* within the cusp search */
    TEST_ASSERT_EQUAL_UINT(0, pr.bad);
}

/* ---- properties of a panel that isn't EL133UF1 ----------------------------------- */

/* The codes of a flat image of one colour, all of which must be `want`. */
static void assert_flat(const epi_panel_t* p, const epi_intent_t* intent, epi_rgb_t colour, uint8_t want) {
    enum { W = 12, H = 12 };
    epi_config_t c = config(p, W, H);
    c.intent = intent;
    size_t need = epi_converter_workspace_size(&c);
    TEST_ASSERT_NOT_EQUAL(0, need);
    void* ws = xmalloc(need);
    epi_converter_t* cv = NULL;
    TEST_ASSERT_EQUAL_INT(EPI_OK, epi_converter_init(&c, ws, need, &cv));
    epi_rgb_t row[W];
    uint8_t out[W];
    for (int x = 0; x < W; x++) {
        row[x] = colour;
    }
    int got = 0;
    for (int y = 0; y < H; y++) {
        TEST_ASSERT_EQUAL_INT(EPI_OK, epi_converter_push(cv, row));
        while (epi_converter_pop(cv, out) == EPI_OK) {
            got++;
            for (int x = 0; x < W; x++) {
                TEST_ASSERT_EQUAL_UINT8(want, out[x]);
            }
        }
    }
    TEST_ASSERT_EQUAL_INT(H, got);
    free(ws);
}

/* ---- pure black ------------------------------------------------------------------- */

/* A (0, 0, 0) black is a panel like any other: accepted, and it converts under
 * every preset, a grey ramp and a saturated hue sweep. */
void test_colour_panel_pure_black(void) {
    SKIP_UNLESS_INK_COLOUR_PANELS();
    static const epi_ink_t pure_black[5] = {
        INK(0, 0, 0, 0), INK(1, 200, 200, 200), INK(2, 170, 40, 40), INK(3, 60, 140, 90), INK(4, 50, 70, 150)
    };
    static storage_t st;
    const epi_panel_t* p = build(&st, pure_black, 5, 4.0f);
    TEST_ASSERT_TRUE(epi_colour_tables(p->tables)->lstar_min >= 0);
    TEST_ASSERT_EQUAL_size_t(EPI_COLOUR_PRESET_COUNT, p->preset_count);

    enum { W = 64, H = 40 };
    for (size_t k = 0; k < p->preset_count; k++) {
        epi_config_t c = config(p, W, H);
        c.intent = p->presets[k].intent;
        size_t need = epi_converter_workspace_size(&c);
        TEST_ASSERT_NOT_EQUAL(0, need);
        void* ws = xmalloc(need);
        epi_converter_t* cv = NULL;
        TEST_ASSERT_EQUAL_INT(EPI_OK, epi_converter_init(&c, ws, need, &cv));
        epi_rgb_t row[W];
        uint8_t out[W];
        int got = 0;
        for (int y = 0; y < H; y++) {
            for (int x = 0; x < W; x++) {
                if (y < H / 2) { /* grey ramp, from (0, 0, 0) */
                    const uint8_t v = (uint8_t)(x * 255 / (W - 1));
                    row[x] = (epi_rgb_t){v, v, v};
                } else { /* saturated hues: one channel at 255, one at 0, one sweeping */
                    const uint8_t v = (uint8_t)(x * 255 / (W - 1));
                    const int h = (y - H / 2) % 3;
                    row[x] = h == 0 ? (epi_rgb_t){255, v, 0} : h == 1 ? (epi_rgb_t){0, 255, v} : (epi_rgb_t){v, 0, 255};
                }
            }
            TEST_ASSERT_EQUAL_INT(EPI_OK, epi_converter_push(cv, row));
            while (epi_converter_pop(cv, out) == EPI_OK) {
                got++;
                for (int x = 0; x < W; x++) {
                    size_t i = 0;
                    while (i < p->ink_count && p->inks[i].code != out[x]) {
                        i++;
                    }
                    TEST_ASSERT_TRUE(i < p->ink_count);
                }
            }
        }
        TEST_ASSERT_EQUAL_INT(H, got);
        free(ws);
        assert_flat(p, p->presets[k].intent, (epi_rgb_t){0, 0, 0}, pure_black[0].code);
    }
}

/* What the derivation lowers each hull offset for: q(M·lin, 16), from libm here. */
static int32_t ink_xyz_q16(epi_rgb_t m, int row) {
    static const double M[3][3] = {{0.4124, 0.3576, 0.1805}, {0.2126, 0.7152, 0.0722}, {0.0193, 0.1192, 0.9505}};
    const uint8_t u[3] = {m.r, m.g, m.b};
    double v = 0.0;
    for (int c = 0; c < 3; c++) {
        const double x = u[c] / 255.0;
        v += M[row][c] * (x <= 0.04045 ? x / 12.92 : pow((x + 0.055) / 1.055, 2.4));
    }
    return (int32_t)floor(v * 65536.0 + 0.5);
}

void test_colour_panel_properties(void) {
    SKIP_UNLESS_INK_COLOUR_PANELS();
    const epi_panel_t* p = panel_inks7();
    const epi_colour_tables_t* t = epi_colour_tables(p->tables);

    /* Every ink tests inside the Q16 hull, in the integer arithmetic of S5. */
    TEST_ASSERT_TRUE(t->hull_face_count >= 4);
    for (size_t i = 0; i < p->ink_count; i++) {
        const int32_t xyz[3] = {
            ink_xyz_q16(inks7[i].measured, 0), ink_xyz_q16(inks7[i].measured, 1), ink_xyz_q16(inks7[i].measured, 2)
        };
        for (unsigned f = 0; f < t->hull_face_count; f++) {
            TEST_ASSERT_TRUE(epi_dot3(t->hull_n[f], xyz) + t->hull_d[f] <= 0);
        }
    }
    TEST_ASSERT_EQUAL_INT32_ARRAY(((const int32_t[]){65536, 0, 0}), t->ink_oklab[INKS7_WHITE], 3);
    /* M_adapt's rows sum exactly to W − B. */
    for (int r = 0; r < 3; r++) {
        TEST_ASSERT_EQUAL_INT64(
            (int64_t)t->white_xyz[r] - t->black_xyz[r],
            (int64_t)t->lin_to_panel_adapt[r][0] + t->lin_to_panel_adapt[r][1] + t->lin_to_panel_adapt[r][2]
        );
    }
    for (int hue = 0; hue < 360; hue++) {
        TEST_ASSERT_TRUE(t->cusp_lstar[hue] >= t->lstar_min + EPI_CUSP_MARGIN_Q8);
        TEST_ASSERT_TRUE(t->cusp_lstar[hue] <= t->lstar_max - EPI_CUSP_MARGIN_Q8);
    }

    /* The white ink code passes through a flat-white image, under every preset. */
    const epi_rgb_t white = {255, 255, 255};
    for (size_t i = 0; i < p->preset_count; i++) {
        assert_flat(p, p->presets[i].intent, white, inks7[INKS7_WHITE].code);
    }
}

void test_colour_panel_cube(void) {
    SKIP_UNLESS_INK_COLOUR_PANELS();
    const epi_panel_t* p = panel_cube();
    /* Coplanar inks: every triple of a square face merges into one face. */
    TEST_ASSERT_EQUAL_UINT8(6, epi_colour_tables(p->tables)->hull_face_count);
    assert_flat(p, NULL, (epi_rgb_t){255, 255, 255}, cube8[7].code);
}

/* ---- running a converter ----------------------------------------------------------- */

static void convert_small(const epi_panel_t* p) {
    enum { W = 64, H = 40 };
    const epi_config_t c = config(p, W, H);
    size_t need = epi_converter_workspace_size(&c);
    TEST_ASSERT_NOT_EQUAL(0, need);
    void* ws = xmalloc(need);
    epi_converter_t* cv = NULL;
    TEST_ASSERT_EQUAL_INT(EPI_OK, epi_converter_init(&c, ws, need, &cv));
    epi_rgb_t row[W];
    uint8_t out[W];
    int got = 0;
    unsigned used = 0;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            row[x] = (epi_rgb_t){(uint8_t)(x * 4), (uint8_t)(y * 6), (uint8_t)(255 - x * 3)};
        }
        TEST_ASSERT_EQUAL_INT(EPI_OK, epi_converter_push(cv, row));
        while (epi_converter_pop(cv, out) == EPI_OK) {
            got++;
            for (int x = 0; x < W; x++) {
                size_t i = 0;
                while (i < p->ink_count && p->inks[i].code != out[x]) {
                    i++;
                }
                TEST_ASSERT_TRUE(i < p->ink_count);
                used |= 1u << i;
            }
        }
    }
    TEST_ASSERT_EQUAL_INT(H, got);
    TEST_ASSERT_TRUE(used & (used - 1)); /* more than one ink */
    free(ws);
}

void test_colour_panel_converter(void) {
    SKIP_UNLESS_INK_COLOUR_PANELS();
    static storage_t st;
    convert_small(panel_el133());
    convert_small(panel_inks7());
    convert_small(panel_cube());
    convert_small(build(&st, inks5, 5, 2.0f));
}

/* ---- FNV-1a 64 of the tables, field by field, with no padding --------------------- */

static uint64_t hash_u64(uint64_t h, uint64_t v, unsigned bytes) {
    for (unsigned i = 0; i < bytes; i++) {
        h ^= (v >> (8 * i)) & 0xFFu;
        h *= UINT64_C(0x100000001B3);
    }
    return h;
}

static uint64_t hash_i32s(uint64_t h, const int32_t* v, size_t n) {
    for (size_t i = 0; i < n; i++) {
        h = hash_u64(h, (uint64_t)(uint32_t)v[i], 4);
    }
    return h;
}

static uint64_t hash_tables(const epi_colour_tables_t* t) {
    uint64_t h = UINT64_C(0xCBF29CE484222325);
    h = hash_u64(h, t->base.kind, 1);
    h = hash_u64(h, t->base.ink_count, 1);
    h = hash_u64(h, t->base.kernel_radius, 1);
    for (int i = 0; i < 2 * EPI_MAX_KERNEL_RADIUS + 1; i++) {
        h = hash_u64(h, t->base.kernel[i], 2);
    }
    h = hash_i32s(h, t->white_xyz, 3);
    h = hash_i32s(h, t->black_xyz, 3);
    h = hash_i32s(h, &t->lin_to_panel_adapt[0][0], 9);
    h = hash_i32s(h, &t->lin_to_panel_bpc[0][0], 9);
    h = hash_i32s(h, &t->xyz_to_lin[0][0], 9);
    h = hash_i32s(h, &t->lin_to_lms[0][0], 9);
    h = hash_i32s(h, &t->lms_to_oklab[0][0], 9);
    h = hash_u64(h, t->hull_face_count, 1);
    h = hash_i32s(h, &t->hull_n[0][0], 3 * EPI_MAX_HULL_FACES);
    for (int f = 0; f < EPI_MAX_HULL_FACES; f++) {
        h = hash_u64(h, (uint64_t)t->hull_d[f], 8);
    }
    h = hash_i32s(h, &t->lstar_min, 1);
    h = hash_i32s(h, &t->lstar_max, 1);
    for (int i = 0; i < 360; i++) {
        h = hash_u64(h, t->cusp_lstar[i], 2);
    }
    h = hash_i32s(h, &t->ink_lin[0][0], 3 * EPI_MAX_INKS);
    h = hash_i32s(h, &t->ink_oklab[0][0], 3 * EPI_MAX_INKS);
    h = hash_i32s(h, t->nhat, 3);
    for (size_t i = 0; i < 3 * (size_t)EPI_LUT_NODES; i++) {
        h = hash_u64(h, (uint64_t)(uint16_t)t->lut_nodes[i], 2);
    }
    for (size_t i = 0; i < EPI_LUT_FLAG_BYTES; i++) {
        h = hash_u64(h, t->lut_flags[i], 1);
    }
    return h;
}

void test_colour_panel_reinit_from_own_inks(void) {
    SKIP_UNLESS_INK_COLOUR_PANELS();
    static storage_t st;
    const epi_panel_t* p = build(&st, inks5, 5, 2.0f);
    const uint64_t before = hash_tables(epi_colour_tables(p->tables));
    const epi_panel_t* again = build(&st, p->inks, p->ink_count, 2.0f);
    TEST_ASSERT_TRUE(again == p);
    TEST_ASSERT_EQUAL_MEMORY(inks5, again->inks, sizeof inks5);
    TEST_ASSERT_TRUE(before == hash_tables(epi_colour_tables(again->tables)));
}

#define FP_EL133 UINT64_C(0xa5a3ec5a06c185a6)
#define FP_INKS7 UINT64_C(0x97a00235d0edcc47)
#define FP_CUBE UINT64_C(0x86da45be81980c42)

void test_colour_panel_fingerprint(void) {
    SKIP_UNLESS_INK_COLOUR_PANELS();
    const uint64_t el133 = hash_tables(epi_colour_tables(panel_el133()->tables));
    const uint64_t i7 = hash_tables(epi_colour_tables(panel_inks7()->tables));
    const uint64_t cube = hash_tables(epi_colour_tables(panel_cube()->tables));
    printf(
        "fingerprint colour tables el133uf1 0x%016" PRIx64 ", inks7 0x%016" PRIx64 ", cube 0x%016" PRIx64 "\n",
        el133,
        i7,
        cube
    );
    TEST_ASSERT_TRUE(el133 == FP_EL133);
    TEST_ASSERT_TRUE(i7 == FP_INKS7);
    TEST_ASSERT_TRUE(cube == FP_CUBE);
}

/* ---- the cusp margin: cusp_move's arithmetic, in exact integers -------------------- */

typedef struct {
    int64_t k;
    uint64_t e1;  /* e1² fits int64 iff e1 ≤ E1_MAX */
    uint64_t kld; /* 2·k·|ld| */
} cusp_arith_t;

#define E1_MAX UINT64_C(3037000499) /* ⌊sqrt(2^63 − 1)⌋ */

static cusp_arith_t cusp_arith(int64_t lmin, int64_t lmax, int64_t lc, int64_t l, int64_t c) {
    const int64_t span = lmax - lmin, ld = l - lc;
    const int64_t k = 2 * (ld > 0 ? lmax - lc : lc - lmin);
    const int64_t ald = ld < 0 ? -ld : ld;
    const uint64_t num = (uint64_t)c * (uint64_t)span, den = (uint64_t)(20 * k);
    cusp_arith_t a = {k, (uint64_t)(k / 2 + ald) + (num + den / 2) / den, 2 * (uint64_t)k * (uint64_t)ald};
    return a;
}

/* The bound in epi_panel_tables.h: widest span, the margin, the largest c. */
void test_colour_panel_cusp_margin(void) {
    const int64_t lmin = 0, lmax = (int64_t)100 << 16;
    const int64_t c = (INT64_C(1) << 29) - 1;
    const int64_t margin = EPI_CUSP_MARGIN_Q8 << 8;
    const int64_t centres[3] = {margin, lmax / 2, lmax - margin};
    for (int i = 0; i < 3; i++) {
        const int64_t lc = centres[i];
        const int64_t ls[5] = {lmin, lc - 1, lc, lc + 1, lmax};
        for (int j = 0; j < 5; j++) {
            const cusp_arith_t a = cusp_arith(lmin, lmax, lc, ls[j], c);
            TEST_ASSERT_TRUE(a.k >= 1 << 16);
            TEST_ASSERT_TRUE(a.e1 <= E1_MAX);
            TEST_ASSERT_TRUE(a.kld < UINT64_C(1) << 63);
        }
    }
    /* Half the margin is not enough: the check is not vacuous. */
    TEST_ASSERT_TRUE(cusp_arith(lmin, lmax, margin / 2, lmin, c).e1 > E1_MAX);
}
