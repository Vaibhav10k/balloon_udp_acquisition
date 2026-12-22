#include "sample_generator.h"

/* Xorshift32 algorithm (Marsaglia) */
static inline uint32_t xorshift32(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

int sample_generator_init(sample_generator_t *gen, uint32_t seed) {
    if (gen == NULL) {
        return -1;
    }
    /* Map seed 0 to fixed fallback seed - xorshift32 cannot use 0 */
    gen->state = (seed == 0) ? SAMPLE_GENERATOR_FALLBACK_SEED : seed;
    gen->pending_word = 0;
    gen->pending_bytes = 0;
    return 0;
}

int sample_generator_fill(sample_generator_t *gen, void *buffer, size_t count) {
    if (gen == NULL || buffer == NULL) {
        return -1;
    }

    uint8_t *dst = (uint8_t *)buffer;
    size_t i = 0;

    /* Consume any pending bytes from previous partial word */
    while (gen->pending_bytes > 0 && i < count) {
        dst[i++] = (uint8_t)(gen->pending_word & 0xFF);
        gen->pending_word >>= 8;
        gen->pending_bytes--;
    }

    /* Generate full 32-bit words where possible */
    while (i + sizeof(uint32_t) <= count) {
        uint32_t word = xorshift32(&gen->state);
        dst[i++] = (uint8_t)(word & 0xFF);
        dst[i++] = (uint8_t)((word >> 8) & 0xFF);
        dst[i++] = (uint8_t)((word >> 16) & 0xFF);
        dst[i++] = (uint8_t)((word >> 24) & 0xFF);
    }

    /* Handle remaining bytes - store unused portion for next call */
    if (i < count) {
        uint32_t word = xorshift32(&gen->state);
        size_t consumed = 0;
        while (i < count) {
            dst[i++] = (uint8_t)(word & 0xFF);
            word >>= 8;
            consumed++;
        }
        /* Save unused bytes for next call */
        gen->pending_word = word;
        gen->pending_bytes = (uint8_t)(4 - consumed);
    }

    return 0;
}

int sample_generator_fill_payload(sample_generator_t *gen, void *buffer) {
    return sample_generator_fill(gen, buffer, 1024);
}