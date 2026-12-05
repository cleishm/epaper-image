/*
 * The tables of one colour panel as JSON on stdout, from the library's own
 * derivation: panelgen renders them as C (panelgen/gen.py).
 *
 *   colour_tables W H SIGMA K [L A B ...] F [L0 A0 B0 NL NA NB] C R G B NR NG NB [C R G B NR NG NB ...]
 *
 * W H is the native size. K is the number of neutral-cast knots, each L* a* b*, that
 * follow. F is 1 for a cast field, whose origin and counts follow and whose
 * NL·NA·NB offset pairs (Q8) are read from stdin, or 0 for none. C is each ink's
 * code, R G B its measured sRGB8 and NR NG NB its nominal. The panel ID is the one
 * epi_colour_panel_init computes. Exits 1 with the reason on stderr if
 * epi_colour_panel_init refuses the inks, sigma, knots or field.
 */
#include "epaper_image.h"
#include "epi_panel_tables.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

static void print_ints(const char* name, const int32_t* v, size_t n) {
    printf("\"%s\": [", name);
    for (size_t i = 0; i < n; i++) {
        printf("%s%" PRId32, i ? ", " : "", v[i]);
    }
    printf("],\n");
}

static void print_rows(const char* name, const int32_t (*m)[3], size_t rows) {
    printf("\"%s\": [", name);
    for (size_t i = 0; i < rows; i++) {
        printf("%s[%" PRId32 ", %" PRId32 ", %" PRId32 "]", i ? ", " : "", m[i][0], m[i][1], m[i][2]);
    }
    printf("],\n");
}

static void print_u16s(const char* name, const uint16_t* v, size_t n) {
    printf("\"%s\": [", name);
    for (size_t i = 0; i < n; i++) {
        printf("%s%u", i ? ", " : "", (unsigned)v[i]);
    }
    printf("],\n");
}

static void print_i16s(const char* name, const int16_t* v, size_t n) {
    printf("\"%s\": [", name);
    for (size_t i = 0; i < n; i++) {
        printf("%s%d", i ? ", " : "", v[i]);
    }
    printf("],\n");
}

static int refuse(const char* why) {
    fprintf(stderr, "%s\n", why);
    return 1;
}

int main(int argc, char** argv) {
    const int k = argc >= 5 ? atoi(argv[4]) : -1;
    const int f = k >= 0 && argc >= 6 + 3 * k ? atoi(argv[5 + 3 * k]) : -1;
    const int head = 6 + 3 * k + 6 * f;
    if (f < 0 || f > 1 || argc < head || (argc - head) % 7 != 0) {
        fprintf(
            stderr,
            "usage: colour_tables W H SIGMA K [L A B ...] F [L0 A0 B0 NL NA NB] C R G B NR NG NB "
            "[C R G B NR NG NB ...]\n"
        );
        return 2;
    }
    static epi_neutral_knot_t knots[EPI_MAX_NEUTRAL_KNOTS + 1];
    for (int i = 0; i < k && i <= EPI_MAX_NEUTRAL_KNOTS; i++) {
        char** v = argv + 5 + 3 * i;
        knots[i] = (epi_neutral_knot_t){strtof(v[0], NULL), strtof(v[1], NULL), strtof(v[2], NULL)};
    }
    epi_cast_field_t field = {0};
    int16_t* offsets = NULL;
    size_t offset_count = 0;
    if (f) {
        char** v = argv + 6 + 3 * k;
        field = (epi_cast_field_t){
            (int8_t)atoi(v[0]),
            (int8_t)atoi(v[1]),
            (int8_t)atoi(v[2]),
            (uint8_t)atoi(v[3]),
            (uint8_t)atoi(v[4]),
            (uint8_t)atoi(v[5]),
            NULL
        };
        offset_count = 2 * (size_t)field.lstar_count * field.a_count * field.b_count;
        offsets = malloc(offset_count * sizeof *offsets);
        for (size_t i = 0; i < offset_count; i++) {
            int o;
            if (offsets == NULL || scanf("%d", &o) != 1) {
                fprintf(stderr, "colour_tables: expected %zu cast field offsets on stdin\n", offset_count);
                return 2;
            }
            offsets[i] = (int16_t)o;
        }
        field.offsets = offsets;
    }
    char** ink_args = argv + head;
    const size_t n = (size_t)(argc - head) / 7;
    static epi_ink_t inks[EPI_MAX_INKS];
    for (size_t i = 0; i < n && i < EPI_MAX_INKS; i++) {
        char** v = ink_args + 7 * i;
        inks[i].code = (uint8_t)atoi(v[0]);
        inks[i].measured = (epi_rgb_t){(uint8_t)atoi(v[1]), (uint8_t)atoi(v[2]), (uint8_t)atoi(v[3])};
        inks[i].nominal = (epi_rgb_t){(uint8_t)atoi(v[4]), (uint8_t)atoi(v[5]), (uint8_t)atoi(v[6])};
    }

    const epi_colour_panel_config_t cfg = {
        "panelgen",
        (uint16_t)atoi(argv[1]),
        (uint16_t)atoi(argv[2]),
        inks,
        n,
        strtof(argv[3], NULL),
        NULL,
        NULL,
        k ? knots : NULL,
        (size_t)k,
        f ? &field : NULL
    };
    const size_t size = epi_colour_panel_size(&cfg);
    void* storage = size ? malloc(size) : NULL;
    const epi_panel_t* panel = NULL;
    const char* why = NULL;
    if (epi_colour_panel_init(&cfg, storage, size, &panel, &why) != EPI_OK) {
        return refuse(why ? why : "colour panel not built");
    }
    const epi_colour_tables_t* t = epi_colour_tables(panel->tables);
    const int radius = t->base.kernel_radius;

    printf("{\n\"ink_count\": %u,\n\"kernel_radius\": %d,\n", (unsigned)t->base.ink_count, radius);
    print_u16s("kernel", t->base.kernel, 2 * (size_t)radius + 1);
    print_ints("white_xyz", t->white_xyz, 3);
    print_ints("black_xyz", t->black_xyz, 3);
    print_rows("lin_to_panel_adapt", t->lin_to_panel_adapt, 3);
    print_rows("lin_to_panel_bpc", t->lin_to_panel_bpc, 3);
    print_rows("xyz_to_lin", t->xyz_to_lin, 3);
    print_rows("lin_to_lms", t->lin_to_lms, 3);
    print_rows("lms_to_oklab", t->lms_to_oklab, 3);
    printf("\"hull_face_count\": %u,\n", (unsigned)t->hull_face_count);
    print_rows("hull_n", t->hull_n, t->hull_face_count);
    printf("\"hull_d\": [");
    for (unsigned f = 0; f < t->hull_face_count; f++) {
        printf("%s%" PRId64, f ? ", " : "", t->hull_d[f]);
    }
    printf("],\n\"lstar_min\": %" PRId32 ",\n\"lstar_max\": %" PRId32 ",\n", t->lstar_min, t->lstar_max);
    print_u16s("cusp_lstar", t->cusp_lstar, 360);
    print_rows("ink_lin", t->ink_lin, n);
    print_rows("ink_oklab", t->ink_oklab, n);
    printf("\"nhat\": [%" PRId32 ", %" PRId32 ", %" PRId32 "],\n", t->nhat[0], t->nhat[1], t->nhat[2]);
    printf("\"has_neutral\": %u,\n\"neutral_q8\": [", (unsigned)t->has_neutral);
    for (int i = 0; i < EPI_NEUTRAL_LEN; i++) {
        printf("%s[%d, %d]", i ? ", " : "", t->neutral_q8[i][0], t->neutral_q8[i][1]);
    }
    printf("],\n\"has_cast_field\": %u,\n", (unsigned)t->has_cast_field);
    printf(
        "\"cast_field\": [%d, %d, %d, %u, %u, %u],\n",
        t->cast_field.lstar0,
        t->cast_field.a0,
        t->cast_field.b0,
        (unsigned)t->cast_field.lstar_count,
        (unsigned)t->cast_field.a_count,
        (unsigned)t->cast_field.b_count
    );
    print_i16s("cast_field_q8", t->cast_field.offsets, offset_count);
    print_i16s("lut_nodes", t->lut_nodes, 3 * (size_t)EPI_LUT_NODES);
    printf("\"lut_flags\": [");
    for (size_t i = 0; i < EPI_LUT_FLAG_BYTES; i++) {
        printf("%s%u", i ? ", " : "", (unsigned)t->lut_flags[i]);
    }
    printf("],\n");
    printf("\"id\": [");
    for (size_t i = 0; i < sizeof panel->id; i++) {
        printf("%s%u", i ? ", " : "", (unsigned)panel->id[i]);
    }
    printf("]\n}\n");
    return 0;
}
