#ifndef INFINOS_SHA256_H
#define INFINOS_SHA256_H

#include <stddef.h>
#include <stdint.h>

#define INFINOS_SHA256_DIGEST_SIZE 32U

typedef struct {
    uint32_t state[8];
    uint64_t total_bytes;
    uint8_t block[64];
    size_t block_used;
} infinos_sha256_context_t;

void infinos_sha256_init(infinos_sha256_context_t *context);
void infinos_sha256_update(infinos_sha256_context_t *context,
                           const void *data,
                           size_t length);
void infinos_sha256_final(infinos_sha256_context_t *context,
                          uint8_t digest[INFINOS_SHA256_DIGEST_SIZE]);

void infinos_sha256(const void *data,
                    size_t length,
                    uint8_t digest[INFINOS_SHA256_DIGEST_SIZE]);

#endif
