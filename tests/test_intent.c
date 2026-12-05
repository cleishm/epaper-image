/*
 * Tests for the rendering intent, stages S1–S6 (src/epi_intent.h):
 * structural checks on the EL133UF1 panel.
 */
#include "epaper_image.h"
#include "epi_intent.h"
#include "epi_intent_stages.h"
#include "epi_math.h"
#include "epi_panel_tables.h"
#include "test_util.h"
#include "unity.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static const epi_panel_tables_t* tables(void) {
    return epi_panel_el133uf1.tables;
}

static const epi_colour_tables_t* colour_tables(void) {
    return epi_colour_tables(tables());
}

static const epi_intent_t* preset(size_t i) {
    return epi_panel_el133uf1.presets[i].intent;
}

static int hull_inside(const int32_t xyz[3]) {
    const epi_colour_tables_t* t = colour_tables();
    for (int f = 0; f < t->hull_face_count; f++) {
        int64_t s = (int64_t)t->hull_n[f][0] * xyz[0] + (int64_t)t->hull_n[f][1] * xyz[1] +
            (int64_t)t->hull_n[f][2] * xyz[2] + t->hull_d[f];
        if (s > 0) {
            return 0;
        }
    }
    return 1;
}

/* One flat pixel: base = L*src (as the blur of a flat image gives). */
typedef struct {
    epi_intent_stages_t st;
    int32_t target[3];
} pixel_t;

static pixel_t run_pixel_on(const epi_panel_tables_t* tb, const epi_intent_t* in, epi_rgb_t rgb) {
    epi_intent_ctx_t ctx;
    TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(&ctx, tb, in));
    pixel_t p;
    int16_t ls;
    epi_intent_lstar_row(&rgb, &ls, 1);
    epi_intent_pixel_stages(&ctx, &rgb, ls, p.target, &p.st);
    TEST_ASSERT_EQUAL_INT32(ls, p.st.lsrc); /* S1 is recomputed identically */
    /* The production row call agrees with the staged one. */
    int32_t row_target[1][3];
    epi_intent_row(&ctx, &rgb, NULL, &ls, NULL, row_target, 1);
    TEST_ASSERT_EQUAL_INT32_ARRAY(p.target, row_target[0], 3);
    return p;
}

static pixel_t run_pixel(const epi_intent_t* in, epi_rgb_t rgb) {
    return run_pixel_on(tables(), in, rgb);
}

/* The EL133UF1's tables with every cell of the colour lookup table flagged, so every pixel uses the exact path (the
 * full calculation, epi_colour_target). The stages are as the panel has them. */
static epi_colour_tables_t* exact(void) {
    epi_colour_tables_t* t = xmalloc(sizeof *t);
    *t = *colour_tables();
    t->lut_flags = all_flagged();
    return t;
}

/* exact()'s tables without the cast field, and without the neutral cast too unless neutral. */
static epi_colour_tables_t* cleared(int neutral) {
    epi_colour_tables_t* t = exact();
    TEST_ASSERT_EQUAL_UINT8(1, t->has_cast_field);
    t->has_cast_field = 0;
    t->has_neutral = (uint8_t)(neutral && t->has_neutral);
    return t;
}

void test_intent_init_validation(void) {
    epi_intent_ctx_t ctx;
    const epi_intent_t ok = *preset(0);
    TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(&ctx, tables(), &ok));

    for (size_t i = 0; i < epi_panel_el133uf1.preset_count; i++) {
        TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(&ctx, tables(), preset(i)));
    }

    const float nan = bits_f(0x7fc00000u);
    const float inf = bits_f(0x7f800000u);
    const float bad01[] = {-0.001f, 1.001f, nan, inf, -inf};
    const float bad03[] = {-0.001f, 3.001f, nan, inf, -inf};
    for (size_t i = 0; i < sizeof bad01 / sizeof bad01[0]; i++) {
        epi_intent_t in = ok;
        in.tone = bad01[i];
        TEST_ASSERT_EQUAL(EPI_ERR_INVALID_ARG, epi_intent_init(&ctx, tables(), &in));
        in = ok;
        in.detail = bad01[i];
        TEST_ASSERT_EQUAL(EPI_ERR_INVALID_ARG, epi_intent_init(&ctx, tables(), &in));
        in = ok;
        in.adapt = bad01[i];
        TEST_ASSERT_EQUAL(EPI_ERR_INVALID_ARG, epi_intent_init(&ctx, tables(), &in));
        in = ok;
        in.vibrance = bad03[i];
        TEST_ASSERT_EQUAL(EPI_ERR_INVALID_ARG, epi_intent_init(&ctx, tables(), &in));
        in = ok;
        in.veil = bad03[i];
        TEST_ASSERT_EQUAL(EPI_ERR_INVALID_ARG, epi_intent_init(&ctx, tables(), &in));
    }
    const float bad20[] = {-0.1f, 20.1f, nan};
    for (size_t i = 0; i < sizeof bad20 / sizeof bad20[0]; i++) {
        epi_intent_t in = ok;
        in.lift = bad20[i];
        TEST_ASSERT_EQUAL(EPI_ERR_INVALID_ARG, epi_intent_init(&ctx, tables(), &in));
    }
    /* The range ends are valid. */
    epi_intent_t lo = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    epi_intent_t hi = {1.0f, 1.0f, 1.0f, 3.0f, 3.0f, 20.0f};
    TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(&ctx, tables(), &lo));
    TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(&ctx, tables(), &hi));
}

/* Source white lands on paper white (D = 1 at L*src 100) in every preset. */
void test_intent_white(void) {
    const epi_colour_tables_t* t = colour_tables();
    const epi_rgb_t white = {255, 255, 255};
    for (size_t i = 0; i < epi_panel_el133uf1.preset_count; i++) {
        pixel_t p = run_pixel(preset(i), white);
        TEST_ASSERT_EQUAL_INT32(100 * 256, p.st.lsrc);
        TEST_ASSERT_EQUAL_INT32(65536, p.st.d);
        TEST_ASSERT_EQUAL_INT32(100 * 256, p.st.lab_panel[0]);
        TEST_ASSERT_EQUAL_INT32(0, p.st.lab_panel[1]);
        TEST_ASSERT_EQUAL_INT32(0, p.st.lab_panel[2]);
        TEST_ASSERT_EQUAL_INT32_ARRAY(p.st.lab_panel, p.st.lab_colour, 3);
        TEST_ASSERT_EQUAL_UINT8(0, p.st.moved);
        /* Exactly the white ink: zero diffusion error on white. */
        TEST_ASSERT_EQUAL_INT32_ARRAY(t->white_xyz, p.st.xyz, 3);
        TEST_ASSERT_EQUAL_INT32_ARRAY(t->ink_lin[1], p.target, 3);
    }
}

/* Source black: L*src 0, tone below L*min, so the cusp move lifts it onto
 * the bottom of the neutral interval, near the black ink. */
void test_intent_black(void) {
    const epi_colour_tables_t* t = colour_tables();
    const epi_rgb_t black = {0, 0, 0};
    for (size_t i = 0; i < epi_panel_el133uf1.preset_count; i++) {
        epi_intent_ctx_t ctx;
        TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(&ctx, &t->base, preset(i)));
        pixel_t p = run_pixel(preset(i), black);
        TEST_ASSERT_EQUAL_INT32(0, p.st.lsrc);
        TEST_ASSERT_EQUAL_INT32(ctx.adapt_q16, p.st.d);
        TEST_ASSERT_EQUAL_INT32(ctx.tone_t_q8[0], p.st.lab_tone[0]);
        TEST_ASSERT_TRUE(hull_inside(p.st.xyz));
        for (int c = 0; c < 3; c++) {
            TEST_ASSERT_INT32_WITHIN(200, t->ink_lin[0][c], p.target[c]); /* ±.003 linear */
        }
    }
}

/* A mid grey: L* is the tone table's value, a* and b* the D = adapt tint;
 * well inside the hull, so S5 leaves it alone. */
void test_intent_mid_grey(void) {
    const epi_rgb_t grey = {119, 119, 119}; /* L*src ≈ 50 */
    for (size_t i = 0; i < epi_panel_el133uf1.preset_count; i++) {
        epi_intent_ctx_t ctx;
        TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(&ctx, tables(), preset(i)));
        pixel_t p = run_pixel(preset(i), grey);
        TEST_ASSERT_INT32_WITHIN(64, 50 * 256, p.st.lsrc);
        TEST_ASSERT_EQUAL_INT32(ctx.adapt_q16, p.st.d);
        int32_t k = p.st.lsrc >> 6, fr = p.st.lsrc & 63;
        int32_t tv = ctx.tone_t_q8[k] + ((ctx.tone_t_q8[k + 1] - ctx.tone_t_q8[k]) * fr + 32) / 64;
        TEST_ASSERT_INT32_WITHIN(1, tv, p.st.lab_tone[0]);
        TEST_ASSERT_EQUAL_INT32_ARRAY(&p.st.lab_panel[1], &p.st.lab_tone[1], 2);
        TEST_ASSERT_INT32_WITHIN(3 * 256, 0, p.st.lab_panel[1]); /* a mild tint only */
        TEST_ASSERT_INT32_WITHIN(3 * 256, 0, p.st.lab_panel[2]);
        TEST_ASSERT_EQUAL_UINT8(0, p.st.moved);
        TEST_ASSERT_TRUE(hull_inside(p.st.xyz));
    }
}

/* Saturated sources far outside the hull end exactly inside it, at
 * reduced chroma and with their hue roughly kept; with the cast field too, whose
 * colour may need no move. */
void test_intent_saturated_ends_inside(void) {
    const epi_rgb_t cols[] = {
        {0, 0, 255}, {255, 0, 0}, {0, 255, 0}, {255, 0, 255}, {0, 255, 255}, {255, 255, 0}, {40, 0, 90}
    };
    epi_colour_tables_t* nofield = cleared(1);
    for (size_t i = 0; i < epi_panel_el133uf1.preset_count; i++) {
        for (size_t j = 0; j < sizeof cols / sizeof cols[0]; j++) {
            pixel_t p = run_pixel_on(&nofield->base, preset(i), cols[j]);
            TEST_ASSERT_EQUAL_UINT8(1, p.st.moved);
            TEST_ASSERT_TRUE(hull_inside(p.st.xyz));
            TEST_ASSERT_TRUE(hull_inside(run_pixel(preset(i), cols[j]).st.xyz));
        }
    }
    free(nofield);
    /* Vibrance only changes chroma, so a neutral is unaffected and a
     * saturated colour gains chroma before the move. */
    epi_intent_t viv = *preset(0);
    viv.vibrance = 1.3f;
    pixel_t n = run_pixel(&viv, (epi_rgb_t){119, 119, 119});
    TEST_ASSERT_EQUAL_INT32_ARRAY(n.st.lab_tone, n.st.lab_colour, 3);
    pixel_t s = run_pixel(&viv, (epi_rgb_t){60, 90, 160});
    TEST_ASSERT_TRUE(s.st.lab_colour[2] < s.st.lab_tone[2]);
}

void test_intent_blur_constant(void) {
    const epi_panel_tables_t* t = tables();
    const int r = t->kernel_radius;
    const uint16_t widths[] = {1, 5, 37, 300};
    int16_t in[300], h[300], out[300];
    const int16_t* rows[2 * EPI_MAX_KERNEL_RADIUS + 1];
    const int16_t values[] = {0, 1, 12345, 25600, -7};
    for (size_t vi = 0; vi < sizeof values / sizeof values[0]; vi++) {
        for (size_t wi = 0; wi < sizeof widths / sizeof widths[0]; wi++) {
            uint16_t w = widths[wi];
            for (int x = 0; x < w; x++) {
                in[x] = values[vi];
            }
            epi_blur_h(t, in, h, w);
            for (int j = 0; j <= 2 * r; j++) {
                rows[j] = h;
            }
            epi_blur_v(t, rows, out, w);
            for (int x = 0; x < w; x++) {
                TEST_ASSERT_EQUAL_INT16(values[vi], h[x]);
                TEST_ASSERT_EQUAL_INT16(values[vi], out[x]);
            }
        }
    }
}

/* Mirroring the input mirrors the output (symmetric kernel, symmetric
 * edge replication, rounding half away from zero). */
void test_intent_blur_symmetry(void) {
    const epi_panel_tables_t* t = tables();
    const int r = t->kernel_radius;
    enum { W = 101 };
    int16_t in[W], rev[W], out[W], out_rev[W];
    uint32_t s = 12345u;
    for (int x = 0; x < W; x++) {
        s = s * 1103515245u + 12345u;
        in[x] = (int16_t)((s >> 16) % 25601u);
        rev[W - 1 - x] = in[x];
    }
    epi_blur_h(t, in, out, W);
    epi_blur_h(t, rev, out_rev, W);
    for (int x = 0; x < W; x++) {
        TEST_ASSERT_EQUAL_INT16(out[x], out_rev[W - 1 - x]);
    }
    /* An impulse spreads into the kernel itself (rounded). */
    int16_t imp[W] = {0};
    imp[50] = 25600;
    epi_blur_h(t, imp, out, W);
    for (int j = -r; j <= r; j++) {
        int32_t want = (int32_t)(((int64_t)t->kernel[j + r] * 25600 + 16384) >> 15);
        TEST_ASSERT_EQUAL_INT16(want, out[50 + j]);
    }
    /* Vertical: reversed row pointers give the same output. */
    static int16_t img[2 * EPI_MAX_KERNEL_RADIUS + 1][W];
    const int16_t* rows[2 * EPI_MAX_KERNEL_RADIUS + 1];
    const int16_t* rows_rev[2 * EPI_MAX_KERNEL_RADIUS + 1];
    for (int j = 0; j <= 2 * r; j++) {
        for (int x = 0; x < W; x++) {
            s = s * 1103515245u + 12345u;
            img[j][x] = (int16_t)((s >> 16) % 25601u);
        }
        rows[j] = img[j];
        rows_rev[2 * r - j] = img[j];
    }
    epi_blur_v(t, rows, out, W);
    epi_blur_v(t, rows_rev, out_rev, W);
    TEST_ASSERT_EQUAL_INT16_ARRAY(out, out_rev, W);
}

/* Every pixel of a row matches the pixel computed on its own. */
static void assert_row_matches_pixels(
    const epi_intent_ctx_t* ctx,
    const epi_rgb_t* src,
    const int16_t* base,
    int32_t (*row)[3],
    int w
) {
    for (int x = 0; x < w; x++) {
        int32_t target[3];
        epi_intent_stages_t st;
        epi_intent_pixel_stages(ctx, &src[x], base[x], target, &st);
        TEST_ASSERT_EQUAL_INT32_ARRAY(target, row[x], 3);
    }
}

/* A row reuses its left neighbour's target only when both the colour and base repeat: every pixel of a row with
 * repeats, and with neighbours differing in one channel or in base alone, matches the pixel computed on its own. */
void test_intent_row_repeats(void) {
    enum { W = 12 };
    const epi_rgb_t a = {200, 30, 40}, b = {30, 90, 210};
    const epi_rgb_t src[W] = {a, a, a, {240, 30, 40}, {240, 80, 40}, {240, 80, 120}, a, a, b, b, b, a};
    int16_t ls[W];
    epi_intent_lstar_row(src, ls, W);
    ls[2] += 1; /* same colour as its neighbour, different base */
    ls[10] -= 1;
    ls[3] = ls[4] = ls[5] = ls[2]; /* one channel differs from the neighbour, same base */
    for (size_t i = 0; i < epi_panel_el133uf1.preset_count; i++) {
        epi_intent_ctx_t ctx;
        TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(&ctx, tables(), preset(i)));
        int32_t row[W][3];
        epi_intent_row(&ctx, src, NULL, ls, NULL, row, W);
        assert_row_matches_pixels(&ctx, src, ls, row, W);
    }
}

/* With a cache, a row reuses S1's results only for a source colour it has seen and a target only for a colour after
 * S4 it has seen: every pixel matches the pixel computed on its own, with L*src passed or recomputed and from a dirty
 * cache. One colour over many bases gives colours after S4 that differ in L* alone; a palette larger than the caches,
 * met twice in another order, evicts and reuses entries. */
void test_intent_row_cache(void) {
    enum { RUN = 64, PAL = 96, W = RUN + 2 * PAL };
    epi_rgb_t* src = xmalloc(W * sizeof *src);
    int16_t* ls = xmalloc(W * sizeof *ls);
    int16_t* base = xmalloc(W * sizeof *base);
    int32_t (*row)[3] = xmalloc(W * sizeof *row);
    epi_intent_cache_t* cache = xmalloc(sizeof *cache);
    for (int x = 0; x < RUN; x++) {
        src[x] = (epi_rgb_t){180, 60, 90};
    }
    fill_noise(src + RUN, PAL, 0x2545f491u);
    for (int i = 0; i < PAL; i++) {
        src[RUN + PAL + i] = src[RUN + (i * 37) % PAL];
    }
    epi_intent_lstar_row(src, ls, W);
    for (int x = 0; x < W; x++) {
        const int32_t off = x < RUN ? (x - RUN / 2) * 128 : (x % 3 - 1) * 64;
        const int32_t b = ls[x] + off;
        base[x] = (int16_t)(b < 0 ? 0 : b > 25600 ? 25600 : b);
    }
    for (size_t i = 0; i < epi_panel_el133uf1.preset_count; i++) {
        epi_intent_ctx_t ctx;
        TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(&ctx, tables(), preset(i)));
        for (int k = 0; k < 2; k++) {
            memset(cache, 0xa5, sizeof *cache);
            epi_intent_row(&ctx, src, k ? ls : NULL, base, cache, row, W);
            assert_row_matches_pixels(&ctx, src, base, row, W);
        }
    }
    free(cache);
    free(row);
    free(base);
    free(ls);
    free(src);
}

/* Same input and intent → identical context and output; prints an FNV-1a
 * fingerprint of a synthetic image's targets for cross-target comparison. */
void test_intent_deterministic(void) {
    enum { W = 64 };
    epi_rgb_t src[W];
    int16_t ls[W];
    int32_t a[W][3], b[W][3];
    for (int x = 0; x < W; x++) {
        src[x] = (epi_rgb_t){(uint8_t)(x * 4), (uint8_t)(255 - x * 3), (uint8_t)((x * 37) & 255)};
    }
    uint64_t hash = 0xcbf29ce484222325u;
    for (size_t i = 0; i < epi_panel_el133uf1.preset_count; i++) {
        epi_intent_ctx_t c1, c2;
        memset(&c1, 0xa5, sizeof c1);
        memset(&c2, 0xa5, sizeof c2); /* same fill: padding bytes compare equal */
        TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(&c1, tables(), preset(i)));
        TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(&c2, tables(), preset(i)));
        TEST_ASSERT_EQUAL_MEMORY(&c1, &c2, sizeof c1);
        epi_intent_lstar_row(src, ls, W);
        epi_intent_row(&c1, src, NULL, ls, NULL, a, W);
        epi_intent_row(&c2, src, NULL, ls, NULL, b, W);
        TEST_ASSERT_EQUAL_MEMORY(a, b, sizeof a);
        for (int x = 0; x < W; x++) {
            for (int c = 0; c < 3; c++) {
                uint32_t u = (uint32_t)a[x][c];
                for (int k = 0; k < 4; k++) {
                    hash = (hash ^ ((u >> (8 * k)) & 0xffu)) * 0x100000001b3u;
                }
            }
        }
    }
    printf("intent fingerprint 0x%016llx\n", (unsigned long long)hash);
}

/* Veil: source white sits f below paper white, and stays neutral. */
void test_intent_veil(void) {
    epi_intent_t in = *preset(0);
    in.veil = 2.0f;
    pixel_t p = run_pixel(&in, (epi_rgb_t){255, 255, 255});
    TEST_ASSERT_EQUAL_INT32(100 * 256 - 2 * 256, p.st.lab_colour[0]);
    TEST_ASSERT_EQUAL_INT32(0, p.st.lab_colour[1]);
    TEST_ASSERT_EQUAL_INT32(0, p.st.lab_colour[2]);
    TEST_ASSERT_EQUAL_UINT8(0, p.st.moved);
    /* Below L* 90 the veil does nothing. */
    pixel_t g = run_pixel(&in, (epi_rgb_t){119, 119, 119});
    TEST_ASSERT_EQUAL_INT32_ARRAY(g.st.lab_tone, g.st.lab_colour, 3);
}

/* Lift: the tone curve becomes T(P(L)), the source colour rises with it, and
 * black, white, the highlights and saturated colours are left alone. */
void test_intent_lift(void) {
    epi_intent_t off = *preset(0);
    off.lift = 0.0f;
    epi_intent_t in = off;
    in.lift = 8.0f;
    epi_intent_ctx_t c0, c8;
    TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(&c0, tables(), &off));
    TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(&c8, tables(), &in));

    /* L* 35..45 has full weight, so T(40) at lift 8 is T(48) at lift 0; 1/4-L* knots. */
    TEST_ASSERT_EQUAL_INT32(c0.tone_t_q8[48 * 4], c8.tone_t_q8[40 * 4]);
    /* Black and everything from L* 82 up keep their curve. */
    TEST_ASSERT_EQUAL_INT32(c0.tone_t_q8[0], c8.tone_t_q8[0]);
    for (int i = 82 * 4; i < EPI_TONE_TABLE_LEN; i++) {
        TEST_ASSERT_EQUAL_INT32(c0.tone_t_q8[i], c8.tone_t_q8[i]);
    }
    /* The curve's falling slope around L* 60 is mostly kept out of local contrast by detail 0.75. */
    TEST_ASSERT_TRUE(c8.tone_g_q16[60 * 4] > 55000);

    /* A muted colour comes out lighter and more colourful; S1's L* and D don't move. */
    const epi_rgb_t muted = {120, 100, 90};
    pixel_t m0 = run_pixel(&off, muted);
    pixel_t m8 = run_pixel(&in, muted);
    TEST_ASSERT_TRUE(m8.st.lab_tone[0] > m0.st.lab_tone[0]);
    TEST_ASSERT_EQUAL_INT32(m0.st.lsrc, m8.st.lsrc);
    TEST_ASSERT_EQUAL_INT32(m0.st.d, m8.st.d);
    TEST_ASSERT_TRUE(
        epi_hypot_q(m8.st.lab_tone[1], m8.st.lab_tone[2]) > epi_hypot_q(m0.st.lab_tone[1], m0.st.lab_tone[2])
    );

    /* A saturated red takes none of it, so it doesn't climb above its ink in white dots. */
    pixel_t r0 = run_pixel(&off, (epi_rgb_t){170, 30, 30});
    pixel_t r8 = run_pixel(&in, (epi_rgb_t){170, 30, 30});
    TEST_ASSERT_EQUAL_INT32_ARRAY(r0.st.lab_tone, r8.st.lab_tone, 3);
    TEST_ASSERT_EQUAL_INT32_ARRAY(r0.target, r8.target, 3);

    /* Source white, source black and highlights are unchanged. */
    const epi_rgb_t fixed[] = {{255, 255, 255}, {0, 0, 0}, {215, 215, 215}};
    for (size_t i = 0; i < sizeof fixed / sizeof fixed[0]; i++) {
        pixel_t p0 = run_pixel(&off, fixed[i]);
        pixel_t p8 = run_pixel(&in, fixed[i]);
        TEST_ASSERT_EQUAL_INT32_ARRAY(p0.st.lab_tone, p8.st.lab_tone, 3);
        TEST_ASSERT_EQUAL_INT32_ARRAY(p0.target, p8.target, 3);
    }

    /* At the cap the curve is monotone, and colours driven past the source range end in the hull. */
    epi_intent_t cap = off;
    cap.lift = 20.0f;
    cap.vibrance = 3.0f;
    epi_intent_ctx_t c20;
    TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(&c20, tables(), &cap));
    for (int i = 1; i < EPI_TONE_TABLE_LEN; i++) {
        TEST_ASSERT_TRUE(c20.tone_t_q8[i] >= c20.tone_t_q8[i - 1]);
    }
    for (int r = 0; r < 256; r += 51) {
        for (int g = 0; g < 256; g += 51) {
            for (int b = 0; b < 256; b += 51) {
                pixel_t p = run_pixel(&cap, (epi_rgb_t){(uint8_t)r, (uint8_t)g, (uint8_t)b});
                TEST_ASSERT_TRUE(hull_inside(p.st.xyz));
            }
        }
    }
}

/* The panel's offset at L* (Q8), interpolated as the intent does, rounding half away from zero. */
static void neutral_offset(const epi_colour_tables_t* t, int32_t l, int32_t out[2]) {
    l = l < 0 ? 0 : (l > 100 * 256 ? 100 * 256 : l);
    const int32_t i = l >> 8, fr = l & 255;
    for (int c = 0; c < 2; c++) {
        out[c] = t->neutral_q8[i][c];
        if (i < 100) {
            const int32_t d = (t->neutral_q8[i + 1][c] - t->neutral_q8[i][c]) * fr;
            out[c] += d >= 0 ? (d + 128) >> 8 : -((-d + 128) >> 8);
        }
    }
}

/* Neutral cast: a grey takes the panel's offset at its final L* in full; a saturated colour takes none; L* and S4's
 * own output are unchanged. */
void test_intent_neutral_cast(void) {
    epi_colour_tables_t* t = cleared(1);
    TEST_ASSERT_EQUAL_UINT8(1, t->has_neutral);
    epi_colour_tables_t* off = cleared(0);
    epi_intent_ctx_t* ctx_off = xmalloc(sizeof *ctx_off);
    TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(ctx_off, &off->base, preset(0)));

    int32_t most_b = 0;
    for (int v = 0; v < 256; v += 5) {
        const epi_rgb_t grey = {(uint8_t)v, (uint8_t)v, (uint8_t)v};
        pixel_t p = run_pixel_on(&t->base, preset(0), grey);
        TEST_ASSERT_EQUAL_INT32_ARRAY(p.st.lab_tone, p.st.lab_colour, 3);
        TEST_ASSERT_TRUE(epi_hypot_q(p.st.lab_colour[1], p.st.lab_colour[2]) <= 12 * 256); /* full share */
        int32_t n[2];
        neutral_offset(t, p.st.lab_colour[0], n);
        TEST_ASSERT_EQUAL_INT32(p.st.lab_colour[0], p.st.lab_neutral[0]);
        TEST_ASSERT_EQUAL_INT32(p.st.lab_colour[1] + n[0], p.st.lab_neutral[1]);
        TEST_ASSERT_EQUAL_INT32(p.st.lab_colour[2] + n[1], p.st.lab_neutral[2]);
        most_b = n[1] < most_b ? n[1] : most_b;

        /* S5 maps the shifted colour: without the table the target differs wherever the offset isn't zero. */
        int16_t ls;
        int32_t target_off[3];
        epi_intent_stages_t st_off;
        epi_intent_lstar_row(&grey, &ls, 1);
        epi_intent_pixel_stages(ctx_off, &grey, ls, target_off, &st_off);
        TEST_ASSERT_EQUAL_INT32_ARRAY(p.st.lab_colour, st_off.lab_colour, 3);
        TEST_ASSERT_EQUAL_INT32_ARRAY(st_off.lab_colour, st_off.lab_neutral, 3);
        if (n[0] == 0 && n[1] == 0) {
            TEST_ASSERT_EQUAL_INT32_ARRAY(target_off, p.target, 3);
        } else {
            TEST_ASSERT_FALSE(
                target_off[0] == p.target[0] && target_off[1] == p.target[1] && target_off[2] == p.target[2]
            );
        }
    }
    TEST_ASSERT_TRUE(most_b < -10 * 256); /* the sweep crosses the strongest correction */

    const epi_rgb_t saturated[] = {{170, 30, 30}, {30, 60, 170}, {40, 140, 60}, {230, 200, 40}};
    for (size_t i = 0; i < sizeof saturated / sizeof saturated[0]; i++) {
        for (size_t k = 0; k < epi_panel_el133uf1.preset_count; k++) {
            pixel_t p = run_pixel_on(&t->base, preset(k), saturated[i]);
            TEST_ASSERT_TRUE(epi_hypot_q(p.st.lab_colour[1], p.st.lab_colour[2]) >= 32 * 256);
            TEST_ASSERT_EQUAL_INT32_ARRAY(p.st.lab_colour, p.st.lab_neutral, 3);
        }
    }
    free(ctx_off);
    free(off);
    free(t);
}

/* x / d rounded half away from zero, d > 0. */
static int64_t div_round(int64_t x, int64_t d) {
    return x >= 0 ? (x + d / 2) / d : -((-x + d / 2) / d);
}

/* The panel's cast field at q, written out from epi_cast_field_t: the node grid by floor division, clamped to its
 * edge; a* and b* reduced by C* 2 first. */
static void field_offset(const epi_colour_tables_t* t, const int32_t q[3], int32_t g[2]) {
    const int64_t c = epi_hypot_q(q[1], q[2]);
    const int64_t v[3] = {q[0], div_round(q[1] * (c - 512), c), div_round(q[2] * (c - 512), c)};
    const epi_cast_field_t* f = &t->cast_field;
    const int32_t origin[3] = {f->lstar0, f->a0, f->b0};
    const int32_t count[3] = {f->lstar_count, f->a_count, f->b_count};
    int32_t cell[3], fr[3];
    for (int k = 0; k < 3; k++) {
        int64_t pos = v[k] - origin[k] * 256;
        pos = pos < 0 ? 0 : (pos > (count[k] - 1) * 1280 ? (count[k] - 1) * 1280 : pos);
        cell[k] = (int32_t)(pos / 1280 < count[k] - 1 ? pos / 1280 : count[k] - 2);
        fr[k] = (int32_t)div_round((pos - cell[k] * 1280) * 65536, 1280);
    }
    for (int c2 = 0; c2 < 2; c2++) {
        int32_t at[2][2];
        for (int dl = 0; dl < 2; dl++) {
            for (int da = 0; da < 2; da++) {
                const size_t i =
                    (((size_t)(cell[0] + dl) * count[1] + (size_t)(cell[1] + da)) * count[2] + cell[2]) * 2;
                const int32_t lo = f->offsets[i + c2], hi = f->offsets[i + 2 + c2];
                at[dl][da] = lo + epi_mul_q16(fr[2], hi - lo);
            }
        }
        const int32_t l0 = at[0][0] + epi_mul_q16(fr[1], at[0][1] - at[0][0]);
        const int32_t l1 = at[1][0] + epi_mul_q16(fr[1], at[1][1] - at[1][0]);
        g[c2] = l0 + epi_mul_q16(fr[0], l1 - l0);
    }
}

static int32_t between(int32_t x, int32_t a, int32_t b) {
    return a <= b ? a <= x && x <= b : b <= x && x <= a;
}

/* The cast field on colours whose S4 colour c0 is inside the hull, so that q = c0: a colour of C* 2 or less is
 * rendered as without the field; P = q + n(L*q) + g(q) inside the hull is the target's CIELAB exactly; and a P
 * outside gives the target without the field, or (where that one needed no move) a CIELAB between it and P. All on
 * the exact path. */
void test_intent_cast_field(void) {
    epi_colour_tables_t* t = exact();
    epi_colour_tables_t* none = cleared(0);
    epi_colour_tables_t* nofield = cleared(1);
    epi_intent_ctx_t* ctx = xmalloc(3 * sizeof *ctx);
    TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(&ctx[0], &t->base, preset(0)));
    TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(&ctx[1], &nofield->base, preset(0)));
    TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(&ctx[2], &none->base, preset(0)));
    int dead = 0, inside = 0, far = 0, soft = 0;
    for (int r = 0; r < 256; r += 17) {
        for (int gr = 0; gr < 256; gr += 17) {
            for (int b = 0; b < 256; b += 17) {
                const epi_rgb_t rgb = {(uint8_t)r, (uint8_t)gr, (uint8_t)b};
                int16_t ls;
                epi_intent_lstar_row(&rgb, &ls, 1);
                pixel_t p[3];
                for (int k = 0; k < 3; k++) {
                    epi_intent_pixel_stages(&ctx[k], &rgb, ls, p[k].target, &p[k].st);
                }
                if (p[2].st.moved) {
                    continue; /* q is c0's cusp move */
                }
                const int32_t* q = p[0].st.lab_colour;
                const int64_t c2 = (int64_t)q[1] * q[1] + (int64_t)q[2] * q[2];
                if (c2 <= 512 * 512) {
                    TEST_ASSERT_EQUAL_INT32_ARRAY(p[1].st.lab_neutral, p[0].st.lab_neutral, 3);
                    TEST_ASSERT_EQUAL_INT32_ARRAY(p[1].target, p[0].target, 3);
                    dead++;
                    continue;
                }
                int32_t g[2], n[2];
                field_offset(t, q, g);
                neutral_offset(t, q[0], n);
                const int32_t pl[3] = {q[0], q[1] + n[0] + g[0], q[2] + n[1] + g[1]};
                const int32_t* got = p[0].st.lab_neutral;
                if (!p[0].st.moved && got[0] == pl[0] && got[1] == pl[1] && got[2] == pl[2]) {
                    inside++;
                } else if (
                    got[0] == p[1].st.lab_neutral[0] && got[1] == p[1].st.lab_neutral[1] &&
                    got[2] == p[1].st.lab_neutral[2]
                ) {
                    TEST_ASSERT_EQUAL_INT32_ARRAY(p[1].target, p[0].target, 3);
                    far++;
                } else if (!p[1].st.moved) { /* else the blend starts from a CIELAB the stages don't show */
                    for (int k = 0; k < 3; k++) {
                        TEST_ASSERT_TRUE(between(got[k], p[1].st.lab_neutral[k], pl[k]));
                    }
                    soft++;
                }
                TEST_ASSERT_TRUE(hull_inside(p[0].st.xyz));
            }
        }
    }
    printf("cast field: dead %d, P inside %d, P far %d, soft %d\n", dead, inside, far, soft);
    TEST_ASSERT_TRUE(dead > 0 && inside > 0 && far > 0 && soft > 0);
    free(ctx);
    free(nofield);
    free(none);
    free(t);
}

/* Vibrance at its maximum drives a* b* far out (through the linear branch
 * of f⁻¹); every result still ends inside the hull. */
void test_intent_extreme_vibrance(void) {
    epi_intent_t in = *preset(0);
    in.vibrance = 3.0f;
    for (int r = 0; r < 256; r += 51) {
        for (int g = 0; g < 256; g += 51) {
            for (int b = 0; b < 256; b += 51) {
                pixel_t p = run_pixel(&in, (epi_rgb_t){(uint8_t)r, (uint8_t)g, (uint8_t)b});
                TEST_ASSERT_TRUE(hull_inside(p.st.xyz));
            }
        }
    }
}

/* ---- the colour lookup table ---------------------------------------------------- */

/* The same switch as the 2^31-input cbrt test (test_math.c). It is 0 on emulated targets, where only a sample of the
 * nodes is checked. */
#ifndef EPI_TEST_EXHAUSTIVE
#define EPI_TEST_EXHAUSTIVE 1
#endif

/* The CIELAB (Q8) of node (l, a, b). */
static void lut_node_lab(int l, int a, int b, int32_t lab[3]) {
    lab[0] = EPI_LUT_L_LO + l * EPI_LUT_L_STEP;
    lab[1] = EPI_LUT_A_LO + a * EPI_LUT_AB_STEP;
    lab[2] = EPI_LUT_B_LO + b * EPI_LUT_AB_STEP;
}

/* The target stored at node (l, a, b). */
static void lut_node_target(const epi_colour_tables_t* t, int l, int a, int b, int32_t target[3]) {
    const int16_t* n = t->lut_nodes + 3 * (((size_t)l * EPI_LUT_A_COUNT + (size_t)a) * EPI_LUT_B_COUNT + (size_t)b);
    for (int c = 0; c < 3; c++) {
        target[c] = n[c] + 32768;
    }
}

/* Each node stores epi_colour_target of its colour, and the interpolation at a node returns that node's value. */
void test_intent_lut_nodes(void) {
    const epi_colour_tables_t* t = colour_tables();
    const size_t stride = EPI_TEST_EXHAUSTIVE ? 1 : 7;
    size_t checked = 0;
    for (size_t i = 0; i < EPI_LUT_NODES; i += stride) {
        const int l = (int)(i / (EPI_LUT_A_COUNT * EPI_LUT_B_COUNT));
        const int a = (int)(i / EPI_LUT_B_COUNT % EPI_LUT_A_COUNT), b = (int)(i % EPI_LUT_B_COUNT);
        int32_t lab[3], want[3], node[3], interp[3];
        lut_node_lab(l, a, b, lab);
        epi_colour_target(t, lab, want);
        lut_node_target(t, l, a, b, node);
        TEST_ASSERT_EQUAL_INT32_ARRAY(want, node, 3);
        epi_colour_lut_interp(t, lab, interp);
        TEST_ASSERT_EQUAL_INT32_ARRAY(want, interp, 3);
        checked++;
    }
    TEST_ASSERT_TRUE(checked >= EPI_LUT_NODES / 7);
}

/* The grey axis and white are on nodes, so the table returns the exact target for a grey on a node and for white.
 * White's target is stored exactly. */
void test_intent_lut_grid(void) {
    const epi_colour_tables_t* t = colour_tables();
    TEST_ASSERT_EQUAL_INT(0, EPI_LUT_A_LO % EPI_LUT_AB_STEP);
    TEST_ASSERT_EQUAL_INT(0, EPI_LUT_B_LO % EPI_LUT_AB_STEP);
    const int a0 = -EPI_LUT_A_LO / EPI_LUT_AB_STEP, b0 = -EPI_LUT_B_LO / EPI_LUT_AB_STEP;
    TEST_ASSERT_TRUE(a0 > 0 && a0 < EPI_LUT_A_COUNT - 1 && b0 > 0 && b0 < EPI_LUT_B_COUNT - 1);
    int32_t lab[3];
    for (int l = 0; l < EPI_LUT_L_COUNT; l++) {
        lut_node_lab(l, a0, b0, lab);
        TEST_ASSERT_EQUAL_INT32(0, lab[1]);
        TEST_ASSERT_EQUAL_INT32(0, lab[2]);
    }
    lut_node_lab(EPI_LUT_L_COUNT - 1, a0, b0, lab);
    TEST_ASSERT_EQUAL_INT32(100 * 256, lab[0]);
    int32_t want[3], node[3], interp[3];
    epi_colour_target(t, lab, want);
    lut_node_target(t, EPI_LUT_L_COUNT - 1, a0, b0, node);
    TEST_ASSERT_EQUAL_INT32_ARRAY(want, node, 3);
    epi_colour_lut_interp(t, lab, interp);
    TEST_ASSERT_EQUAL_INT32_ARRAY(want, interp, 3);
}

/* A pixel's target is the table's interpolation, looked up at L* 100 for a colour above it. If the pixel's S4 colour
 * is outside the grid or in a flagged cell, the target is epi_colour_target instead. Tested over sRGB colours, and
 * over bases that put L* above 100. */
void test_intent_lut_route(void) {
    const epi_colour_tables_t* t = colour_tables();
    epi_intent_ctx_t ctx;
    TEST_ASSERT_EQUAL(EPI_OK, epi_intent_init(&ctx, tables(), preset(0)));
    int table = 0, flagged = 0, outside = 0, above = 0;
    for (int r = 0; r < 256; r += 15) {
        for (int g = 0; g < 256; g += 15) {
            for (int b = 0; b < 256; b += 15) {
                const epi_rgb_t rgb = {(uint8_t)r, (uint8_t)g, (uint8_t)b};
                int16_t ls;
                epi_intent_lstar_row(&rgb, &ls, 1);
                for (int k = 0; k < 2; k++) {
                    const int32_t base = k ? ls - 40 * 256 : ls;
                    int32_t target[3], want[3];
                    epi_intent_stages_t st;
                    epi_intent_pixel_stages(&ctx, &rgb, base, target, &st);
                    int32_t lab[3] = {st.lab_colour[0], st.lab_colour[1], st.lab_colour[2]};
                    above += lab[0] > 100 * 256;
                    lab[0] = lab[0] > 100 * 256 ? 100 * 256 : lab[0];
                    const int32_t pl = lab[0] - EPI_LUT_L_LO, pa = lab[1] - EPI_LUT_A_LO, pb = lab[2] - EPI_LUT_B_LO;
                    const int in = pl >= 0 && pa >= 0 && pa <= EPI_LUT_A_HI - EPI_LUT_A_LO && pb >= 0 &&
                        pb <= EPI_LUT_B_HI - EPI_LUT_B_LO;
                    int flag = 0;
                    if (in) {
                        const int il =
                            pl / EPI_LUT_L_STEP < EPI_LUT_L_COUNT - 2 ? pl / EPI_LUT_L_STEP : EPI_LUT_L_COUNT - 2;
                        const int ia =
                            pa / EPI_LUT_AB_STEP < EPI_LUT_A_COUNT - 2 ? pa / EPI_LUT_AB_STEP : EPI_LUT_A_COUNT - 2;
                        const int ib =
                            pb / EPI_LUT_AB_STEP < EPI_LUT_B_COUNT - 2 ? pb / EPI_LUT_AB_STEP : EPI_LUT_B_COUNT - 2;
                        const size_t cell = ((size_t)il * (EPI_LUT_A_COUNT - 1) + ia) * (EPI_LUT_B_COUNT - 1) + ib;
                        flag = (t->lut_flags[cell / 8] >> (cell % 8)) & 1;
                    }
                    if (in && !flag) {
                        epi_colour_lut_interp(t, lab, want);
                        table++;
                    } else {
                        epi_colour_target(t, st.lab_colour, want);
                        flagged += in;
                        outside += !in;
                    }
                    TEST_ASSERT_EQUAL_INT32_ARRAY(want, target, 3);
                }
            }
        }
    }
    printf(
        "colour lookup table: %d by the table, %d flagged, %d outside, %d above L* 100\n",
        table,
        flagged,
        outside,
        above
    );
    TEST_ASSERT_TRUE(table > 0 && flagged > 0 && outside > 0 && above > 0);
}
