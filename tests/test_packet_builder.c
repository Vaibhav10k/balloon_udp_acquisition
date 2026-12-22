#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "packet_builder.h"
#include "packet_format.h"

static int test_normal_construction(void) {
    uint8_t output[HAB_PACKET_SIZE];
    uint8_t header[HAB_HEADER_SIZE];
    uint8_t payload[HAB_PAYLOAD_SIZE];

    /* Fill with known patterns */
    for (size_t i = 0; i < HAB_HEADER_SIZE; i++) header[i] = (uint8_t)(0xA0 + i);
    for (size_t i = 0; i < HAB_PAYLOAD_SIZE; i++) payload[i] = (uint8_t)(i & 0xFF);

    int result = packet_builder_build(output, sizeof(output), header, HAB_HEADER_SIZE, payload, HAB_PAYLOAD_SIZE);
    if (result != PACKET_BUILDER_OK) {
        printf("FAIL: normal_construction returned error %d\n", result);
        return 1;
    }

    printf("PASS: normal_construction\n");
    return 0;
}

static int test_exact_output_size(void) {
    uint8_t output[HAB_PACKET_SIZE];
    uint8_t header[HAB_HEADER_SIZE];
    uint8_t payload[HAB_PAYLOAD_SIZE];

    memset(header, 0x55, HAB_HEADER_SIZE);
    memset(payload, 0xAA, HAB_PAYLOAD_SIZE);

    int result = packet_builder_build(output, sizeof(output), header, HAB_HEADER_SIZE, payload, HAB_PAYLOAD_SIZE);
    if (result != PACKET_BUILDER_OK) {
        printf("FAIL: exact_output_size returned error %d\n", result);
        return 1;
    }

    /* Verify entire output buffer was filled */
    int all_written = 1;
    for (size_t i = 0; i < HAB_PACKET_SIZE; i++) {
        if (i < HAB_HEADER_SIZE) {
            if (output[i] != 0x55) { all_written = 0; break; }
        } else {
            if (output[i] != 0xAA) { all_written = 0; break; }
        }
    }
    if (!all_written) {
        printf("FAIL: exact_output_size - not all bytes written correctly\n");
        return 1;
    }

    printf("PASS: exact_output_size\n");
    return 0;
}

static int test_header_byte_preservation(void) {
    uint8_t output[HAB_PACKET_SIZE];
    uint8_t header[HAB_HEADER_SIZE];
    uint8_t payload[HAB_PAYLOAD_SIZE];

    /* Unique values for each header byte */
    for (size_t i = 0; i < HAB_HEADER_SIZE; i++) header[i] = (uint8_t)(i * 7 + 3);
    memset(payload, 0, HAB_PAYLOAD_SIZE);

    int result = packet_builder_build(output, sizeof(output), header, HAB_HEADER_SIZE, payload, HAB_PAYLOAD_SIZE);
    if (result != PACKET_BUILDER_OK) {
        printf("FAIL: header_byte_preservation returned error %d\n", result);
        return 1;
    }

    for (size_t i = 0; i < HAB_HEADER_SIZE; i++) {
        if (output[i] != header[i]) {
            printf("FAIL: header_byte_preservation byte %zu mismatch: got 0x%02X expected 0x%02X\n",
                   i, output[i], header[i]);
            return 1;
        }
    }

    printf("PASS: header_byte_preservation\n");
    return 0;
}

static int test_payload_byte_preservation(void) {
    uint8_t output[HAB_PACKET_SIZE];
    uint8_t header[HAB_HEADER_SIZE];
    uint8_t payload[HAB_PAYLOAD_SIZE];

    memset(header, 0, HAB_HEADER_SIZE);
    /* Unique values for each payload byte */
    for (size_t i = 0; i < HAB_PAYLOAD_SIZE; i++) payload[i] = (uint8_t)((i * 13 + 17) & 0xFF);

    int result = packet_builder_build(output, sizeof(output), header, HAB_HEADER_SIZE, payload, HAB_PAYLOAD_SIZE);
    if (result != PACKET_BUILDER_OK) {
        printf("FAIL: payload_byte_preservation returned error %d\n", result);
        return 1;
    }

    for (size_t i = 0; i < HAB_PAYLOAD_SIZE; i++) {
        if (output[HAB_PAYLOAD_OFFSET + i] != payload[i]) {
            printf("FAIL: payload_byte_preservation byte %zu mismatch: got 0x%02X expected 0x%02X\n",
                   i, output[HAB_PAYLOAD_OFFSET + i], payload[i]);
            return 1;
        }
    }

    printf("PASS: payload_byte_preservation\n");
    return 0;
}

static int test_header_payload_boundary(void) {
    uint8_t output[HAB_PACKET_SIZE];
    uint8_t header[HAB_HEADER_SIZE];
    uint8_t payload[HAB_PAYLOAD_SIZE];

    memset(header, 0xFF, HAB_HEADER_SIZE);
    memset(payload, 0x00, HAB_PAYLOAD_SIZE);

    int result = packet_builder_build(output, sizeof(output), header, HAB_HEADER_SIZE, payload, HAB_PAYLOAD_SIZE);
    if (result != PACKET_BUILDER_OK) {
        printf("FAIL: header_payload_boundary returned error %d\n", result);
        return 1;
    }

    /* Last header byte at offset 17 */
    if (output[17] != 0xFF) {
        printf("FAIL: header_payload_boundary - last header byte not 0xFF\n");
        return 1;
    }

    /* First payload byte at offset 18 */
    if (output[18] != 0x00) {
        printf("FAIL: header_payload_boundary - first payload byte not 0x00\n");
        return 1;
    }

    printf("PASS: header_payload_boundary\n");
    return 0;
}

static int test_null_output_pointer(void) {
    uint8_t header[HAB_HEADER_SIZE];
    uint8_t payload[HAB_PAYLOAD_SIZE];

    int result = packet_builder_build(NULL, HAB_PACKET_SIZE, header, HAB_HEADER_SIZE, payload, HAB_PAYLOAD_SIZE);
    if (result != PACKET_BUILDER_ERR_NULL_OUTPUT) {
        printf("FAIL: null_output_pointer returned %d expected %d\n", result, PACKET_BUILDER_ERR_NULL_OUTPUT);
        return 1;
    }

    printf("PASS: null_output_pointer\n");
    return 0;
}

static int test_null_header_pointer(void) {
    uint8_t output[HAB_PACKET_SIZE];
    uint8_t payload[HAB_PAYLOAD_SIZE];

    int result = packet_builder_build(output, sizeof(output), NULL, HAB_HEADER_SIZE, payload, HAB_PAYLOAD_SIZE);
    if (result != PACKET_BUILDER_ERR_NULL_HEADER) {
        printf("FAIL: null_header_pointer returned %d expected %d\n", result, PACKET_BUILDER_ERR_NULL_HEADER);
        return 1;
    }

    printf("PASS: null_header_pointer\n");
    return 0;
}

static int test_null_payload_pointer(void) {
    uint8_t output[HAB_PACKET_SIZE];
    uint8_t header[HAB_HEADER_SIZE];

    int result = packet_builder_build(output, sizeof(output), header, HAB_HEADER_SIZE, NULL, HAB_PAYLOAD_SIZE);
    if (result != PACKET_BUILDER_ERR_NULL_PAYLOAD) {
        printf("FAIL: null_payload_pointer returned %d expected %d\n", result, PACKET_BUILDER_ERR_NULL_PAYLOAD);
        return 1;
    }

    printf("PASS: null_payload_pointer\n");
    return 0;
}

static int test_incorrect_header_length(void) {
    uint8_t output[HAB_PACKET_SIZE];
    uint8_t header[HAB_HEADER_SIZE];
    uint8_t payload[HAB_PAYLOAD_SIZE];

    /* Too short */
    int result = packet_builder_build(output, sizeof(output), header, HAB_HEADER_SIZE - 1, payload, HAB_PAYLOAD_SIZE);
    if (result != PACKET_BUILDER_ERR_INVALID_HEADER_LENGTH) {
        printf("FAIL: incorrect_header_length (short) returned %d expected %d\n", result, PACKET_BUILDER_ERR_INVALID_HEADER_LENGTH);
        return 1;
    }

    /* Too long */
    result = packet_builder_build(output, sizeof(output), header, HAB_HEADER_SIZE + 1, payload, HAB_PAYLOAD_SIZE);
    if (result != PACKET_BUILDER_ERR_INVALID_HEADER_LENGTH) {
        printf("FAIL: incorrect_header_length (long) returned %d expected %d\n", result, PACKET_BUILDER_ERR_INVALID_HEADER_LENGTH);
        return 1;
    }

    printf("PASS: incorrect_header_length\n");
    return 0;
}

static int test_incorrect_payload_length(void) {
    uint8_t output[HAB_PACKET_SIZE];
    uint8_t header[HAB_HEADER_SIZE];
    uint8_t payload[HAB_PAYLOAD_SIZE];

    /* Too short */
    int result = packet_builder_build(output, sizeof(output), header, HAB_HEADER_SIZE, payload, HAB_PAYLOAD_SIZE - 1);
    if (result != PACKET_BUILDER_ERR_INVALID_PAYLOAD_LENGTH) {
        printf("FAIL: incorrect_payload_length (short) returned %d expected %d\n", result, PACKET_BUILDER_ERR_INVALID_PAYLOAD_LENGTH);
        return 1;
    }

    /* Too long */
    result = packet_builder_build(output, sizeof(output), header, HAB_HEADER_SIZE, payload, HAB_PAYLOAD_SIZE + 1);
    if (result != PACKET_BUILDER_ERR_INVALID_PAYLOAD_LENGTH) {
        printf("FAIL: incorrect_payload_length (long) returned %d expected %d\n", result, PACKET_BUILDER_ERR_INVALID_PAYLOAD_LENGTH);
        return 1;
    }

    printf("PASS: incorrect_payload_length\n");
    return 0;
}

static int test_insufficient_output_capacity(void) {
    uint8_t output[HAB_PACKET_SIZE - 1]; /* One byte too small */
    uint8_t header[HAB_HEADER_SIZE];
    uint8_t payload[HAB_PAYLOAD_SIZE];

    int result = packet_builder_build(output, sizeof(output), header, HAB_HEADER_SIZE, payload, HAB_PAYLOAD_SIZE);
    if (result != PACKET_BUILDER_ERR_INSUFFICIENT_CAPACITY) {
        printf("FAIL: insufficient_output_capacity returned %d expected %d\n", result, PACKET_BUILDER_ERR_INSUFFICIENT_CAPACITY);
        return 1;
    }

    printf("PASS: insufficient_output_capacity\n");
    return 0;
}

static int test_repeated_construction(void) {
    uint8_t output[HAB_PACKET_SIZE];
    uint8_t header[HAB_HEADER_SIZE];
    uint8_t payload[HAB_PAYLOAD_SIZE];

    for (size_t i = 0; i < HAB_HEADER_SIZE; i++) header[i] = (uint8_t)i;
    for (size_t i = 0; i < HAB_PAYLOAD_SIZE; i++) payload[i] = (uint8_t)(i ^ 0x55);

    for (int iter = 0; iter < 10; iter++) {
        int result = packet_builder_build(output, sizeof(output), header, HAB_HEADER_SIZE, payload, HAB_PAYLOAD_SIZE);
        if (result != PACKET_BUILDER_OK) {
            printf("FAIL: repeated_construction iteration %d returned error %d\n", iter, result);
            return 1;
        }

        /* Verify each iteration */
        for (size_t i = 0; i < HAB_HEADER_SIZE; i++) {
            if (output[i] != header[i]) {
                printf("FAIL: repeated_construction iter %d header byte %zu mismatch\n", iter, i);
                return 1;
            }
        }
        for (size_t i = 0; i < HAB_PAYLOAD_SIZE; i++) {
            if (output[HAB_PAYLOAD_OFFSET + i] != payload[i]) {
                printf("FAIL: repeated_construction iter %d payload byte %zu mismatch\n", iter, i);
                return 1;
            }
        }
    }

    printf("PASS: repeated_construction\n");
    return 0;
}

static int test_source_buffer_preservation(void) {
    uint8_t output[HAB_PACKET_SIZE];
    uint8_t header[HAB_HEADER_SIZE];
    uint8_t payload[HAB_PAYLOAD_SIZE];

    /* Copy originals for comparison */
    uint8_t header_orig[HAB_HEADER_SIZE];
    uint8_t payload_orig[HAB_PAYLOAD_SIZE];

    for (size_t i = 0; i < HAB_HEADER_SIZE; i++) header[i] = header_orig[i] = (uint8_t)(i * 3 + 5);
    for (size_t i = 0; i < HAB_PAYLOAD_SIZE; i++) payload[i] = payload_orig[i] = (uint8_t)((i * 7 + 11) & 0xFF);

    int result = packet_builder_build(output, sizeof(output), header, HAB_HEADER_SIZE, payload, HAB_PAYLOAD_SIZE);
    if (result != PACKET_BUILDER_OK) {
        printf("FAIL: source_buffer_preservation returned error %d\n", result);
        return 1;
    }

    /* Verify source buffers unchanged */
    if (memcmp(header, header_orig, HAB_HEADER_SIZE) != 0) {
        printf("FAIL: source_buffer_preservation - header modified\n");
        return 1;
    }
    if (memcmp(payload, payload_orig, HAB_PAYLOAD_SIZE) != 0) {
        printf("FAIL: source_buffer_preservation - payload modified\n");
        return 1;
    }

    printf("PASS: source_buffer_preservation\n");
    return 0;
}

static int test_output_not_modified_on_error(void) {
    uint8_t output[HAB_PACKET_SIZE];
    uint8_t header[HAB_HEADER_SIZE];
    uint8_t payload[HAB_PAYLOAD_SIZE];

    /* Pre-fill output with known pattern */
    memset(output, 0xDE, sizeof(output));
    memset(header, 0xAA, HAB_HEADER_SIZE);
    memset(payload, 0xBB, HAB_PAYLOAD_SIZE);

    /* Trigger error - NULL header */
    int result = packet_builder_build(output, sizeof(output), NULL, HAB_HEADER_SIZE, payload, HAB_PAYLOAD_SIZE);
    if (result != PACKET_BUILDER_ERR_NULL_HEADER) {
        printf("FAIL: output_not_modified_on_error - wrong error code\n");
        return 1;
    }

    /* Verify output untouched */
    for (size_t i = 0; i < HAB_PACKET_SIZE; i++) {
        if (output[i] != 0xDE) {
            printf("FAIL: output_not_modified_on_error - output modified at byte %zu\n", i);
            return 1;
        }
    }

    printf("PASS: output_not_modified_on_error\n");
    return 0;
}

int main(void) {
    int failed = 0;

    printf("Packet Builder Tests\n");
    printf("====================\n\n");

    failed += test_normal_construction();
    failed += test_exact_output_size();
    failed += test_header_byte_preservation();
    failed += test_payload_byte_preservation();
    failed += test_header_payload_boundary();
    failed += test_null_output_pointer();
    failed += test_null_header_pointer();
    failed += test_null_payload_pointer();
    failed += test_incorrect_header_length();
    failed += test_incorrect_payload_length();
    failed += test_insufficient_output_capacity();
    failed += test_repeated_construction();
    failed += test_source_buffer_preservation();
    failed += test_output_not_modified_on_error();

    printf("\n====================\n");
    if (failed == 0) {
        printf("All tests PASSED\n");
        return 0;
    } else {
        printf("%d test(s) FAILED\n", failed);
        return 1;
    }
}