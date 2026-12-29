/*
 * WebAssembly module for the speed benchmark (README.md). run.js calls it. It
 * makes its own test images, so it needs no files, and it uses the public API
 * only, so the same source builds against an older version of the library.
 */
#include <emscripten.h>
#include <epaper_image.h>
#include <stddef.h>
#include <stdint.h>

/* The source image and the render, small enough for an interpreter. */
#define SRC_W 320
#define SRC_H 400
#define OUT_W 160
#define OUT_H 200

static epi_rgb_t source[SRC_H][SRC_W];
static epi_rgb_t resampled[OUT_H][OUT_W];
static uint8_t codes[OUT_H][OUT_W];
static _Alignas(16) uint8_t workspace[256 * 1024];

static uint8_t clamp8(int v) {
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

EMSCRIPTEN_KEEPALIVE int bench_pixels(void) {
    return OUT_W * OUT_H;
}

EMSCRIPTEN_KEEPALIVE int bench_source_pixels(void) {
    return SRC_W * SRC_H;
}

/* A smooth colour field with texture, as in a photo, so few pixels repeat a
 * colour. The spread is how far channels move from grey: at 40 almost every
 * colour is inside the EL133UF1's gamut, and at 220 most are outside. Returns
 * the number of rows resampled. */
EMSCRIPTEN_KEEPALIVE int bench_prepare(int spread) {
    uint32_t noise = 1;
    for (int y = 0; y < SRC_H; y++) {
        for (int x = 0; x < SRC_W; x++) {
            noise = noise * UINT32_C(1664525) + UINT32_C(1013904223);
            const int grey = 40 + 170 * y / SRC_H + (int)(noise >> 28) - 8;
            const int u = 2 * x - SRC_W, v = (x + 2 * y) % (2 * SRC_W) - SRC_W;
            source[y][x] = (epi_rgb_t){
                clamp8(grey + spread * u / (2 * SRC_W)),
                clamp8(grey - spread * v / (4 * SRC_W)),
                clamp8(grey + spread * (v - u) / (4 * SRC_W))
            };
        }
    }
    return SRC_H;
}

/* Each benchmark returns the rows it made, or -1 on an error. */

EMSCRIPTEN_KEEPALIVE int bench_resample(void) {
    epi_resampler_config_t cfg = {
        .src_width = SRC_W, .src_height = SRC_H, .dst_width = OUT_W, .dst_height = OUT_H, .filter = EPI_FILTER_LANCZOS3
    };
    epi_resampler_t* r;
    if (epi_layout_cover(&cfg, NULL) != EPI_OK || epi_resampler_init(&cfg, workspace, sizeof workspace, &r) != EPI_OK) {
        return -1;
    }
    int n = 0;
    for (int y = 0; y < SRC_H; y++) {
        epi_resampler_push(r, source[y]);
        while (epi_resampler_pop(r, resampled[n < OUT_H ? n : 0]) == EPI_OK) {
            n++;
        }
    }
    return n;
}

static epi_converter_t* converter(const epi_panel_t* panel) {
    const epi_config_t cfg = {.panel = panel, .width = OUT_W, .height = OUT_H};
    epi_converter_t* c;
    return epi_converter_init(&cfg, workspace, sizeof workspace, &c) == EPI_OK ? c : NULL;
}

static int convert(const epi_panel_t* panel) {
    epi_converter_t* c = converter(panel);
    int n = 0;
    for (int y = 0; c != NULL && y < OUT_H; y++) {
        epi_converter_push(c, resampled[y]);
        while (epi_converter_pop(c, codes[n < OUT_H ? n : 0]) == EPI_OK) {
            n++;
        }
    }
    return c != NULL ? n : -1;
}

EMSCRIPTEN_KEEPALIVE int bench_colour(void) {
    return convert(&epi_panel_el133uf1);
}

EMSCRIPTEN_KEEPALIVE int bench_grey(void) {
    return convert(&epi_panel_gdey075t7_grey4);
}

/* Everything but the dither: colour less this is the dither's share. */
EMSCRIPTEN_KEEPALIVE int bench_undithered(void) {
    epi_converter_t* c = converter(&epi_panel_el133uf1);
    static epi_rgb_t row[OUT_W];
    int n = 0;
    for (int y = 0; c != NULL && y < OUT_H; y++) {
        epi_converter_push(c, resampled[y]);
        while (epi_converter_pop_undithered(c, row) == EPI_OK) {
            n++;
        }
    }
    return c != NULL ? n : -1;
}

/* FNV-1a of the last codes, to tell whether two builds make the same output. */
EMSCRIPTEN_KEEPALIVE uint32_t bench_hash(void) {
    uint32_t h = UINT32_C(2166136261);
    for (int y = 0; y < OUT_H; y++) {
        for (int x = 0; x < OUT_W; x++) {
            h = (h ^ codes[y][x]) * UINT32_C(16777619);
        }
    }
    return h;
}
