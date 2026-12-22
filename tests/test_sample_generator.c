#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "sample_generator.h"

/* Expected first few 32-bit words for seed 0x12345678 (little-endian bytes) */
static const uint32_t expected_seed_12345678[] = {
    0x87985AA5,
    0x155B24A3,
    0x4820F4C4,
    0x81B3AC98,
    0x703A0788,
    0x29A8E24D,
    0x89CA4F1D,
    0xC5186E29
};

/* Expected first few 32-bit words for seed = fallback seed (0x9E3779B9) */
static const uint32_t expected_fallback_seed[] = {
    0x510C4619,
    0xE02E553E,
    0x7BB98F3A,
    0x0183A8B5,
    0xE6336D1F,
    0xF989D237,
    0xBA2529D0,
    0xFCFBEDBF
};

/* Expected first few 32-bit words for seed 1 */
static const uint32_t expected_seed_1[] = {
    0x00042021,
    0x04080601,
    0x9DCCA8C5,
    0x1255994F,
    0x8EF917D1,
    0x2C6F5BD0,
    0x25B2331A,
    0x19F91CB2
};

static int test_basic_generation(void) {
    sample_generator_t gen;
    if (sample_generator_init(&gen, 0x12345678) != 0) {
        printf("FAIL: sample_generator_init returned error\n");
        return 1;
    }

    uint8_t buffer[32];
    if (sample_generator_fill(&gen, buffer, sizeof(buffer)) != 0) {
        printf("FAIL: sample_generator_fill returned error\n");
        return 1;
    }

    /* Verify first 4 words (16 bytes) */
    for (size_t i = 0; i < 4; i++) {
        uint32_t word = (uint32_t)buffer[i*4] |
                       ((uint32_t)buffer[i*4+1] << 8) |
                       ((uint32_t)buffer[i*4+2] << 16) |
                       ((uint32_t)buffer[i*4+3] << 24);
        if (word != expected_seed_12345678[i]) {
            printf("FAIL: word %zu mismatch: got 0x%08X, expected 0x%08X\n",
                   i, word, expected_seed_12345678[i]);
            return 1;
        }
    }

    printf("PASS: basic_generation\n");
    return 0;
}

static int test_zero_seed_produces_nonzero_output(void) {
    sample_generator_t gen;
    if (sample_generator_init(&gen, 0) != 0) {
        printf("FAIL: sample_generator_init(0) returned error\n");
        return 1;
    }

    uint8_t buffer[16];
    if (sample_generator_fill(&gen, buffer, sizeof(buffer)) != 0) {
        printf("FAIL: sample_generator_fill returned error\n");
        return 1;
    }

    /* Verify output is NOT all zeros */
    int all_zero = 1;
    for (size_t i = 0; i < sizeof(buffer); i++) {
        if (buffer[i] != 0) {
            all_zero = 0;
            break;
        }
    }
    if (all_zero) {
        printf("FAIL: seed 0 produced all-zero output\n");
        return 1;
    }

    /* Verify it matches the fallback seed sequence */
    for (size_t i = 0; i < 4; i++) {
        uint32_t word = (uint32_t)buffer[i*4] |
                       ((uint32_t)buffer[i*4+1] << 8) |
                       ((uint32_t)buffer[i*4+2] << 16) |
                       ((uint32_t)buffer[i*4+3] << 24);
        if (word != expected_fallback_seed[i]) {
            printf("FAIL: seed 0 word %zu mismatch: got 0x%08X, expected 0x%08X\n",
                   i, word, expected_fallback_seed[i]);
            return 1;
        }
    }

    printf("PASS: zero_seed_produces_nonzero_output\n");
    return 0;
}

static int test_seed_one(void) {
    sample_generator_t gen;
    if (sample_generator_init(&gen, 1) != 0) {
        printf("FAIL: sample_generator_init(1) returned error\n");
        return 1;
    }

    uint8_t buffer[32];
    if (sample_generator_fill(&gen, buffer, sizeof(buffer)) != 0) {
        printf("FAIL: sample_generator_fill returned error\n");
        return 1;
    }

    for (size_t i = 0; i < 8; i++) {
        uint32_t word = (uint32_t)buffer[i*4] |
                       ((uint32_t)buffer[i*4+1] << 8) |
                       ((uint32_t)buffer[i*4+2] << 16) |
                       ((uint32_t)buffer[i*4+3] << 24);
        if (word != expected_seed_1[i]) {
            printf("FAIL: seed 1 word %zu mismatch: got 0x%08X, expected 0x%08X\n",
                   i, word, expected_seed_1[i]);
            return 1;
        }
    }

    printf("PASS: seed_one\n");
    return 0;
}

static int test_deterministic_same_seed(void) {
    sample_generator_t gen1, gen2;
    if (sample_generator_init(&gen1, 0xDEADBEEF) != 0 ||
        sample_generator_init(&gen2, 0xDEADBEEF) != 0) {
        printf("FAIL: generator init failed\n");
        return 1;
    }

    uint8_t buf1[1024];
    uint8_t buf2[1024];

    if (sample_generator_fill(&gen1, buf1, sizeof(buf1)) != 0 ||
        sample_generator_fill(&gen2, buf2, sizeof(buf2)) != 0) {
        printf("FAIL: fill failed\n");
        return 1;
    }

    if (memcmp(buf1, buf2, sizeof(buf1)) != 0) {
        printf("FAIL: identical seeds produced different sequences\n");
        return 1;
    }

    printf("PASS: deterministic_same_seed\n");
    return 0;
}

static int test_zero_seed_deterministic(void) {
    sample_generator_t gen1, gen2;
    if (sample_generator_init(&gen1, 0) != 0 ||
        sample_generator_init(&gen2, 0) != 0) {
        printf("FAIL: generator init failed\n");
        return 1;
    }

    uint8_t buf1[1024];
    uint8_t buf2[1024];

    if (sample_generator_fill(&gen1, buf1, sizeof(buf1)) != 0 ||
        sample_generator_fill(&gen2, buf2, sizeof(buf2)) != 0) {
        printf("FAIL: fill failed\n");
        return 1;
    }

    if (memcmp(buf1, buf2, sizeof(buf1)) != 0) {
        printf("FAIL: identical zero seeds produced different sequences\n");
        return 1;
    }

    printf("PASS: zero_seed_deterministic\n");
    return 0;
}

static int test_state_maintained_across_calls(void) {
    sample_generator_t gen;
    if (sample_generator_init(&gen, 0xABCDEF00) != 0) {
        printf("FAIL: generator init failed\n");
        return 1;
    }

    uint8_t buf1[16];
    uint8_t buf2[16];
    uint8_t buf_combined[32];

    /* Two consecutive 16-byte calls */
    if (sample_generator_fill(&gen, buf1, 16) != 0 ||
        sample_generator_fill(&gen, buf2, 16) != 0) {
        printf("FAIL: fill failed\n");
        return 1;
    }

    /* Single 32-byte call from fresh generator */
    sample_generator_t gen2;
    if (sample_generator_init(&gen2, 0xABCDEF00) != 0 ||
        sample_generator_fill(&gen2, buf_combined, 32) != 0) {
        printf("FAIL: second generator failed\n");
        return 1;
    }

    /* First 16 bytes should match buf1, next 16 should match buf2 */
    if (memcmp(buf_combined, buf1, 16) != 0 || memcmp(buf_combined + 16, buf2, 16) != 0) {
        printf("FAIL: state not maintained across calls\n");
        return 1;
    }

    printf("PASS: state_maintained_across_calls\n");
    return 0;
}

static int test_split_vs_single_call(void) {
    /* Test that split fills produce identical output to single fill */
    const uint32_t test_seed = 0x11223344;
    const size_t total_size = 100;
    uint8_t single_buf[total_size];
    uint8_t split_buf[total_size];

    /* Single call */
    sample_generator_t gen_single;
    sample_generator_init(&gen_single, test_seed);
    sample_generator_fill(&gen_single, single_buf, total_size);

    /* Split into 3-byte + 5-byte + 7-byte + rest chunks */
    sample_generator_t gen_split;
    sample_generator_init(&gen_split, test_seed);
    size_t offsets[] = {3, 5, 7, 11, 13, 17, 19, 25}; /* various chunk sizes */
    size_t offset = 0;
    for (size_t i = 0; i < sizeof(offsets)/sizeof(offsets[0]); i++) {
        size_t chunk = offsets[i];
        if (offset + chunk > total_size) chunk = total_size - offset;
        if (sample_generator_fill(&gen_split, split_buf + offset, chunk) != 0) {
            printf("FAIL: split fill failed at chunk %zu\n", i);
            return 1;
        }
        offset += chunk;
        if (offset >= total_size) break;
    }
    /* Fill remainder */
    if (offset < total_size) {
        if (sample_generator_fill(&gen_split, split_buf + offset, total_size - offset) != 0) {
            printf("FAIL: split fill failed for remainder\n");
            return 1;
        }
    }

    if (memcmp(single_buf, split_buf, total_size) != 0) {
        printf("FAIL: split vs single call mismatch\n");
        for (size_t i = 0; i < total_size; i++) {
            if (single_buf[i] != split_buf[i]) {
                printf("  byte %zu: single=0x%02X split=0x%02X\n", i, single_buf[i], split_buf[i]);
            }
        }
        return 1;
    }

    printf("PASS: split_vs_single_call\n");
    return 0;
}

static int test_various_chunk_sizes(void) {
    /* Test many different chunk size patterns against single fill */
    const uint32_t seeds[] = {0xAAAA5555, 0x5555AAAA, 0xDEADBEEF, 0xCAFEBABE, 0};
    const size_t num_seeds = sizeof(seeds)/sizeof(seeds[0]);
    const size_t total_size = 256;

    for (size_t s = 0; s < num_seeds; s++) {
        uint8_t single_buf[total_size];
        uint8_t chunked_buf[total_size];

        /* Single fill */
        sample_generator_t gen_single;
        sample_generator_init(&gen_single, seeds[s]);
        sample_generator_fill(&gen_single, single_buf, total_size);

        /* Chunked fill with varying sizes */
        sample_generator_t gen_chunked;
        sample_generator_init(&gen_chunked, seeds[s]);

        size_t offset = 0;
        size_t chunk_pattern[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        size_t pattern_len = sizeof(chunk_pattern)/sizeof(chunk_pattern[0]);
        size_t pattern_idx = 0;

        while (offset < total_size) {
            size_t chunk = chunk_pattern[pattern_idx % pattern_len];
            if (offset + chunk > total_size) chunk = total_size - offset;
            if (sample_generator_fill(&gen_chunked, chunked_buf + offset, chunk) != 0) {
                printf("FAIL: chunked fill failed at offset %zu seed 0x%08X\n", offset, seeds[s]);
                return 1;
            }
            offset += chunk;
            pattern_idx++;
        }

        if (memcmp(single_buf, chunked_buf, total_size) != 0) {
            printf("FAIL: various chunks vs single mismatch for seed 0x%08X\n", seeds[s]);
            return 1;
        }
    }

    printf("PASS: various_chunk_sizes\n");
    return 0;
}

static int test_null_pointers(void) {
    sample_generator_t gen;
    if (sample_generator_init(&gen, 0x12345678) != 0) {
        printf("FAIL: generator init failed\n");
        return 1;
    }

    uint8_t buffer[16];

    /* NULL generator */
    if (sample_generator_fill(NULL, buffer, sizeof(buffer)) == 0) {
        printf("FAIL: NULL generator should return error\n");
        return 1;
    }

    /* NULL buffer */
    if (sample_generator_fill(&gen, NULL, sizeof(buffer)) == 0) {
        printf("FAIL: NULL buffer should return error\n");
        return 1;
    }

    /* NULL generator and NULL buffer */
    if (sample_generator_fill(NULL, NULL, sizeof(buffer)) == 0) {
        printf("FAIL: NULL generator and buffer should return error\n");
        return 1;
    }

    /* NULL init */
    if (sample_generator_init(NULL, 0x12345678) == 0) {
        printf("FAIL: NULL init should return error\n");
        return 1;
    }

    /* Valid call should still work */
    if (sample_generator_fill(&gen, buffer, sizeof(buffer)) != 0) {
        printf("FAIL: valid call after NULL checks failed\n");
        return 1;
    }

    printf("PASS: null_pointers\n");
    return 0;
}

static int test_payload_size(void) {
    sample_generator_t gen;
    if (sample_generator_init(&gen, 0xFEEDFACE) != 0) {
        printf("FAIL: generator init failed\n");
        return 1;
    }

    uint8_t buffer[1024];
    if (sample_generator_fill_payload(&gen, buffer) != 0) {
        printf("FAIL: sample_generator_fill_payload returned error\n");
        return 1;
    }

    /* Verify it's exactly 1024 bytes by checking a known pattern at specific offsets */
    sample_generator_t gen2;
    if (sample_generator_init(&gen2, 0xFEEDFACE) != 0) {
        printf("FAIL: second generator init failed\n");
        return 1;
    }
    uint8_t expected[1024];
    sample_generator_fill(&gen2, expected, 1024);

    if (memcmp(buffer, expected, 1024) != 0) {
        printf("FAIL: fill_payload doesn't match fill(1024)\n");
        return 1;
    }

    printf("PASS: payload_size\n");
    return 0;
}

static int test_non_multiple_of_four(void) {
    /* Test various sizes not multiple of 4 - fresh generator for each size */
    for (size_t size = 1; size < 20; size++) {
        sample_generator_t gen, gen2;
        if (sample_generator_init(&gen, 0xCAFEBABE) != 0 ||
            sample_generator_init(&gen2, 0xCAFEBABE) != 0) {
            printf("FAIL: generator init failed for size %zu\n", size);
            return 1;
        }

        uint8_t buffer[32] = {0};
        uint8_t expected[32] = {0};

        sample_generator_fill(&gen2, expected, size);

        if (sample_generator_fill(&gen, buffer, size) != 0) {
            printf("FAIL: fill failed for size %zu\n", size);
            return 1;
        }

        if (memcmp(buffer, expected, size) != 0) {
            printf("FAIL: size %zu mismatch\n", size);
            return 1;
        }
    }

    printf("PASS: non_multiple_of_four\n");
    return 0;
}

int main(void) {
    int failed = 0;

    printf("Sample Generator Tests\n");
    printf("======================\n\n");

    failed += test_basic_generation();
    failed += test_zero_seed_produces_nonzero_output();
    failed += test_seed_one();
    failed += test_deterministic_same_seed();
    failed += test_zero_seed_deterministic();
    failed += test_state_maintained_across_calls();
    failed += test_split_vs_single_call();
    failed += test_various_chunk_sizes();
    failed += test_null_pointers();
    failed += test_payload_size();
    failed += test_non_multiple_of_four();

    printf("\n======================\n");
    if (failed == 0) {
        printf("All tests PASSED\n");
        return 0;
    } else {
        printf("%d test(s) FAILED\n", failed);
        return 1;
    }
}