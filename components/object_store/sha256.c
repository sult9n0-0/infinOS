#include "sha256.h"

#define ROTR(x, n) (((x) >> (n)) | ((x) << (32U - (n))))

static const uint32_t k[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
    0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
    0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
    0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

static void transform(uint32_t state[8], const uint8_t block[64])
{
    uint32_t w[64];

    for (unsigned i = 0; i < 16; ++i) {
        unsigned j = i * 4U;
        w[i] = ((uint32_t)block[j] << 24)
             | ((uint32_t)block[j + 1U] << 16)
             | ((uint32_t)block[j + 2U] << 8)
             | (uint32_t)block[j + 3U];
    }

    for (unsigned i = 16; i < 64; ++i) {
        uint32_t s0 = ROTR(w[i - 15U], 7)
                    ^ ROTR(w[i - 15U], 18)
                    ^ (w[i - 15U] >> 3);
        uint32_t s1 = ROTR(w[i - 2U], 17)
                    ^ ROTR(w[i - 2U], 19)
                    ^ (w[i - 2U] >> 10);
        w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
    }

    uint32_t a = state[0];
    uint32_t b = state[1];
    uint32_t c = state[2];
    uint32_t d = state[3];
    uint32_t e = state[4];
    uint32_t f = state[5];
    uint32_t g = state[6];
    uint32_t h = state[7];

    for (unsigned i = 0; i < 64; ++i) {
        uint32_t s1 = ROTR(e, 6) ^ ROTR(e, 11) ^ ROTR(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + s1 + ch + k[i] + w[i];

        uint32_t s0 = ROTR(a, 2) ^ ROTR(a, 13) ^ ROTR(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

void infinos_sha256(const void *data,
                    size_t length,
                    uint8_t digest[INFINOS_SHA256_DIGEST_SIZE])
{
    const uint8_t *input = (const uint8_t *)data;

    uint32_t state[8];
    state[0] = 0x6a09e667U;
    state[1] = 0xbb67ae85U;
    state[2] = 0x3c6ef372U;
    state[3] = 0xa54ff53aU;
    state[4] = 0x510e527fU;
    state[5] = 0x9b05688cU;
    state[6] = 0x1f83d9abU;
    state[7] = 0x5be0cd19U;

    size_t remaining = length;

    while (remaining >= 64U) {
        transform(state, input);
        input += 64U;
        remaining -= 64U;
    }

    uint8_t tail[128];
    for (size_t i = 0; i < sizeof(tail); ++i) {
        tail[i] = 0;
    }

    for (size_t i = 0; i < remaining; ++i) {
        tail[i] = input[i];
    }

    tail[remaining] = 0x80U;

    size_t padded_length = (remaining < 56U) ? 64U : 128U;
    uint64_t bit_length = (uint64_t)length * 8U;

    for (unsigned i = 0; i < 8; ++i) {
        tail[padded_length - 1U - i] =
            (uint8_t)(bit_length >> (i * 8U));
    }

    transform(state, tail);

    if (padded_length == 128U) {
        transform(state, tail + 64U);
    }

    for (unsigned i = 0; i < 8; ++i) {
        digest[i * 4U] = (uint8_t)(state[i] >> 24);
        digest[i * 4U + 1U] = (uint8_t)(state[i] >> 16);
        digest[i * 4U + 2U] = (uint8_t)(state[i] >> 8);
        digest[i * 4U + 3U] = (uint8_t)state[i];
    }
}
