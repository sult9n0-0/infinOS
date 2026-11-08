#ifndef INFINOS_SHA256_H
#define INFINOS_SHA256_H

#include <stddef.h>
#include <stdint.h>

#define INFINOS_SHA256_DIGEST_SIZE 32U

void infinos_sha256(const void *data,
                    size_t length,
                    uint8_t digest[INFINOS_SHA256_DIGEST_SIZE]);

#endif
