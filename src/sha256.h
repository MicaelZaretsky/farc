#ifndef FARC_SHA256_H
#define FARC_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t buf[64];
    size_t buf_len;
} farc_sha256_ctx;

void farc_sha256_init(farc_sha256_ctx *ctx);
void farc_sha256_update(farc_sha256_ctx *ctx, const void *data, size_t len);
void farc_sha256_final(farc_sha256_ctx *ctx, uint8_t out[32]);
void farc_sha256_to_hex(const uint8_t digest[32], char hex_out[65]);
void farc_sha256_hex(const void *data, size_t len, char hex_out[65]);

#endif /* FARC_SHA256_H */
