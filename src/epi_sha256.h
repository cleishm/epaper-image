/*
 * SHA-256 (FIPS 180-4), for the panel ID (src/epi_panel_id.c). It is portable.
 * It uses only integer operations and returns the same digest on every target
 * and byte order.
 */
#ifndef EPI_SHA256_H
#define EPI_SHA256_H

#include <stddef.h>
#include <stdint.h>

#define EPI_SHA256_LEN 32

/* A digest in progress: epi_sha256_init, then epi_sha256_update with the
 * message in any pieces, then epi_sha256_final. */
typedef struct {
    uint32_t h[8];
    uint8_t block[64];
    uint64_t len; /* bytes so far */
} epi_sha256_ctx_t;

void epi_sha256_init(epi_sha256_ctx_t* c);
/* data may be NULL when len is 0. */
void epi_sha256_update(epi_sha256_ctx_t* c, const uint8_t* data, size_t len);
void epi_sha256_final(epi_sha256_ctx_t* c, uint8_t out[EPI_SHA256_LEN]);

#endif /* EPI_SHA256_H */
