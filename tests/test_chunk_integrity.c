#define _POSIX_C_SOURCE 200809L

#include "chunk_integrity.h"

#include "packet_format.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

#define TEST_PATH_CAP 4096U
#define LARGE_TEST_RECORDS 70U

static unsigned int tests_run;
static unsigned int tests_passed;

static int create_temp_path(char *path, size_t capacity) {
#ifdef _WIN32
    char directory[MAX_PATH];
    char temporary[MAX_PATH];
    DWORD length = GetTempPathA((DWORD)sizeof(directory), directory);
    if (length == 0U || length >= (DWORD)sizeof(directory) ||
        GetTempFileNameA(directory, "hab", 0U, temporary) == 0U ||
        strlen(temporary) >= capacity) {
        return 0;
    }
    strcpy(path, temporary);
    return 1;
#else
    char temporary[] = "/tmp/hab_chunk_integrity_XXXXXX";
    int file;
    if (sizeof(temporary) > capacity) return 0;
    memcpy(path, temporary, sizeof(temporary));
    file = mkstemp(path);
    if (file < 0) return 0;
    return close(file) == 0;
#endif
}

static void remove_temp_path(const char *path) {
#ifdef _WIN32
    (void)DeleteFileA(path);
#else
    (void)unlink(path);
#endif
}

static int write_bytes(const char *path, const uint8_t *bytes, size_t length) {
    FILE *file = fopen(path, "wb");
    int ok;
    if (file == NULL) return 0;
    ok = length == 0U || fwrite(bytes, 1U, length, file) == length;
    if (fclose(file) != 0) ok = 0;
    return ok;
}

static int read_bytes(const char *path, uint8_t *bytes, size_t length) {
    FILE *file = fopen(path, "rb");
    int ok;
    if (file == NULL) return 0;
    ok = length == 0U || fread(bytes, 1U, length, file) == length;
    if (fclose(file) != 0) ok = 0;
    return ok;
}

static int decode_hex(const char *hex, uint8_t digest[CHUNK_INTEGRITY_SHA256_SIZE]) {
    size_t i;
    for (i = 0U; i < CHUNK_INTEGRITY_SHA256_SIZE; ++i) {
        unsigned int value;
        char pair[3];
        pair[0] = hex[i * 2U];
        pair[1] = hex[i * 2U + 1U];
        pair[2] = '\0';
        if (sscanf(pair, "%2x", &value) != 1) return 0;
        digest[i] = (uint8_t)value;
    }
    return hex[CHUNK_INTEGRITY_SHA256_SIZE * 2U] == '\0';
}

static int hash_vector(const uint8_t *data, size_t length,
                       const char *expected_hex, size_t first_update) {
    chunk_integrity_hash_t *context = NULL;
    uint8_t expected[CHUNK_INTEGRITY_SHA256_SIZE];
    uint8_t actual[CHUNK_INTEGRITY_SHA256_SIZE];
    chunk_integrity_status_t result;
    if (!decode_hex(expected_hex, expected) ||
        chunk_integrity_hash_init(&context) != CHUNK_INTEGRITY_OK) {
        return 0;
    }
    result = chunk_integrity_hash_update(context, data, first_update);
    if (result == CHUNK_INTEGRITY_OK) {
        result = chunk_integrity_hash_update(
            context, data == NULL ? NULL : data + first_update,
            length - first_update);
    }
    if (result == CHUNK_INTEGRITY_OK) {
        result = chunk_integrity_hash_finish(context, actual);
    }
    chunk_integrity_hash_destroy(context);
    return result == CHUNK_INTEGRITY_OK &&
           memcmp(actual, expected, sizeof(actual)) == 0;
}

static int test_empty_file_known_answer(void) {
    static const char expected[] =
        "e3b0c44298fc1c149afbf4c8996fb924"
        "27ae41e4649b934ca495991b7852b855";
    char path[TEST_PATH_CAP] = {0};
    uint8_t digest[CHUNK_INTEGRITY_SHA256_SIZE];
    uint8_t expected_digest[CHUNK_INTEGRITY_SHA256_SIZE];
    int ok = create_temp_path(path, sizeof(path)) &&
             write_bytes(path, NULL, 0U) && decode_hex(expected, expected_digest) &&
             chunk_integrity_sha256_file(path, 0U, digest) == CHUNK_INTEGRITY_OK &&
             memcmp(digest, expected_digest, sizeof(digest)) == 0;
    if (path[0] != '\0') remove_temp_path(path);
    return ok;
}

static int test_abc_known_answer(void) {
    static const uint8_t input[] = {'a', 'b', 'c'};
    static const char expected[] =
        "ba7816bf8f01cfea414140de5dae2223"
        "b00361a396177a9cb410ff61f20015ad";
    return hash_vector(input, sizeof(input), expected, sizeof(input));
}

static int test_multiblock_known_answer(void) {
    static const uint8_t input[] =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    static const char expected[] =
        "248d6a61d20638b8e5c026930c3e6039"
        "a33ce45964ff2167f6ecedd419db06c1";
    return hash_vector(input, sizeof(input) - 1U, expected, 17U);
}

static int test_incremental_updates_match_known_answer(void) {
    static const uint8_t first[] = {'a'};
    static const uint8_t second[] = {'b', 'c'};
    static const char expected_hex[] =
        "ba7816bf8f01cfea414140de5dae2223"
        "b00361a396177a9cb410ff61f20015ad";
    chunk_integrity_hash_t *context = NULL;
    uint8_t expected[CHUNK_INTEGRITY_SHA256_SIZE];
    uint8_t actual[CHUNK_INTEGRITY_SHA256_SIZE];
    int ok = decode_hex(expected_hex, expected) &&
             chunk_integrity_hash_init(&context) == CHUNK_INTEGRITY_OK &&
             chunk_integrity_hash_update(context, first, sizeof(first)) ==
                 CHUNK_INTEGRITY_OK &&
             chunk_integrity_hash_update(context, second, sizeof(second)) ==
                 CHUNK_INTEGRITY_OK &&
             chunk_integrity_hash_finish(context, actual) == CHUNK_INTEGRITY_OK &&
             memcmp(actual, expected, sizeof(actual)) == 0;
    chunk_integrity_hash_destroy(context);
    return ok;
}

static int test_packet_aligned_file_and_verification(void) {
    char path[TEST_PATH_CAP] = {0};
    uint8_t packet[HAB_PACKET_SIZE];
    uint8_t digest[CHUNK_INTEGRITY_SHA256_SIZE];
    uint8_t stored[HAB_PACKET_SIZE];
    size_t i;
    int ok;
    for (i = 0U; i < sizeof(packet); ++i) {
        packet[i] = (uint8_t)((i * 37U + 11U) & 0xffU);
    }
    ok = create_temp_path(path, sizeof(path)) &&
         write_bytes(path, packet, sizeof(packet)) &&
         chunk_integrity_sha256_file(path, sizeof(packet), digest) ==
             CHUNK_INTEGRITY_OK &&
         chunk_integrity_verify_file(path, sizeof(packet), digest) ==
             CHUNK_INTEGRITY_OK &&
         read_bytes(path, stored, sizeof(stored)) &&
         memcmp(stored, packet, sizeof(packet)) == 0;
    if (path[0] != '\0') remove_temp_path(path);
    return ok;
}

static int test_modified_file_fails_verification(void) {
    char path[TEST_PATH_CAP] = {0};
    uint8_t packet[HAB_PACKET_SIZE];
    uint8_t digest[CHUNK_INTEGRITY_SHA256_SIZE];
    FILE *file;
    size_t i;
    int ok;
    for (i = 0U; i < sizeof(packet); ++i) packet[i] = (uint8_t)i;
    ok = create_temp_path(path, sizeof(path)) &&
         write_bytes(path, packet, sizeof(packet)) &&
         chunk_integrity_sha256_file(path, sizeof(packet), digest) ==
             CHUNK_INTEGRITY_OK;
    file = ok ? fopen(path, "r+b") : NULL;
    ok = file != NULL;
    if (ok) {
        ok = fseek(file, 517L, SEEK_SET) == 0 &&
             fputc((int)(packet[517] ^ 0xffU), file) != EOF;
    }
    if (file != NULL && fclose(file) != 0) ok = 0;
    ok = ok && chunk_integrity_verify_file(path, sizeof(packet), digest) ==
                   CHUNK_INTEGRITY_ERR_DIGEST_MISMATCH;
    if (path[0] != '\0') remove_temp_path(path);
    return ok;
}

static int test_non_packet_aligned_file_rejected(void) {
    char path[TEST_PATH_CAP] = {0};
    uint8_t bytes[HAB_PACKET_SIZE - 1U] = {0};
    uint8_t digest[CHUNK_INTEGRITY_SHA256_SIZE];
    int ok = create_temp_path(path, sizeof(path)) &&
             write_bytes(path, bytes, sizeof(bytes)) &&
             chunk_integrity_sha256_file(path, sizeof(bytes), digest) ==
                 CHUNK_INTEGRITY_ERR_NOT_PACKET_ALIGNED;
    if (path[0] != '\0') remove_temp_path(path);
    return ok;
}

static int test_expected_size_mismatch(void) {
    char path[TEST_PATH_CAP] = {0};
    uint8_t bytes[2U * HAB_PACKET_SIZE] = {0};
    uint8_t digest[CHUNK_INTEGRITY_SHA256_SIZE];
    int ok = create_temp_path(path, sizeof(path)) &&
             write_bytes(path, bytes, HAB_PACKET_SIZE) &&
             chunk_integrity_sha256_file(
                 path, 2U * (uint64_t)HAB_PACKET_SIZE, digest) ==
                 CHUNK_INTEGRITY_ERR_FILE_SIZE_MISMATCH;
    if (ok) {
        ok = write_bytes(path, bytes, sizeof(bytes)) &&
             chunk_integrity_sha256_file(
                 path, (uint64_t)HAB_PACKET_SIZE, digest) ==
                 CHUNK_INTEGRITY_ERR_FILE_SIZE_MISMATCH;
    }
    if (path[0] != '\0') remove_temp_path(path);
    return ok;
}

static int test_missing_file_rejected(void) {
    char path[TEST_PATH_CAP] = {0};
    uint8_t digest[CHUNK_INTEGRITY_SHA256_SIZE];
    int ok = create_temp_path(path, sizeof(path));
    if (ok) {
        remove_temp_path(path);
        ok = chunk_integrity_sha256_file(path, 0U, digest) ==
             CHUNK_INTEGRITY_ERR_FILE_OPEN;
    }
    return ok;
}

static int test_large_file_streaming(void) {
    char path[TEST_PATH_CAP] = {0};
    uint8_t packet[HAB_PACKET_SIZE];
    uint8_t digest[CHUNK_INTEGRITY_SHA256_SIZE];
    uint64_t total_size =
        (uint64_t)LARGE_TEST_RECORDS * (uint64_t)HAB_PACKET_SIZE;
    FILE *file;
    size_t record, byte;
    int ok = create_temp_path(path, sizeof(path));
    file = ok ? fopen(path, "wb") : NULL;
    ok = file != NULL;
    for (record = 0U; ok && record < LARGE_TEST_RECORDS; ++record) {
        for (byte = 0U; byte < sizeof(packet); ++byte) {
            packet[byte] = (uint8_t)((record * 13U + byte * 7U) & 0xffU);
        }
        ok = fwrite(packet, 1U, sizeof(packet), file) == sizeof(packet);
    }
    if (file != NULL && fclose(file) != 0) ok = 0;
    ok = ok && total_size > UINT64_C(65536) &&
         chunk_integrity_sha256_file(path, total_size, digest) ==
             CHUNK_INTEGRITY_OK &&
         chunk_integrity_verify_file(path, total_size, digest) ==
             CHUNK_INTEGRITY_OK;
    if (path[0] != '\0') remove_temp_path(path);
    return ok;
}

static int test_invalid_arguments_rejected(void) {
    uint8_t byte = 0U;
    uint8_t digest[CHUNK_INTEGRITY_SHA256_SIZE];
    chunk_integrity_hash_t *context = NULL;
    int ok = chunk_integrity_hash_init(NULL) ==
                 CHUNK_INTEGRITY_ERR_INVALID_ARGUMENT &&
             chunk_integrity_sha256_file(NULL, 0U, digest) ==
                 CHUNK_INTEGRITY_ERR_INVALID_ARGUMENT &&
             chunk_integrity_sha256_file("x", 0U, NULL) ==
                 CHUNK_INTEGRITY_ERR_INVALID_ARGUMENT &&
             chunk_integrity_verify_file("x", 0U, NULL) ==
                 CHUNK_INTEGRITY_ERR_INVALID_ARGUMENT &&
             chunk_integrity_hash_init(&context) == CHUNK_INTEGRITY_OK &&
             chunk_integrity_hash_update(context, NULL, 1U) ==
                 CHUNK_INTEGRITY_ERR_INVALID_ARGUMENT &&
             chunk_integrity_hash_finish(context, NULL) ==
                 CHUNK_INTEGRITY_ERR_INVALID_ARGUMENT &&
             chunk_integrity_hash_update(context, &byte, 1U) ==
                 CHUNK_INTEGRITY_OK;
    chunk_integrity_hash_destroy(context);
    return ok;
}

static void report(const char *name, int passed) {
    ++tests_run;
    if (passed) {
        ++tests_passed;
        printf("PASS: %s\n", name);
    } else {
        printf("FAIL: %s\n", name);
    }
}

int main(void) {
    report("empty_file_known_answer", test_empty_file_known_answer());
    report("abc_known_answer", test_abc_known_answer());
    report("multiblock_known_answer", test_multiblock_known_answer());
    report("incremental_updates_match_known_answer",
           test_incremental_updates_match_known_answer());
    report("packet_aligned_file_and_verification",
           test_packet_aligned_file_and_verification());
    report("modified_file_fails_verification",
           test_modified_file_fails_verification());
    report("non_packet_aligned_file_rejected",
           test_non_packet_aligned_file_rejected());
    report("expected_size_mismatch", test_expected_size_mismatch());
    report("missing_file_rejected", test_missing_file_rejected());
    report("large_file_streaming", test_large_file_streaming());
    report("invalid_arguments_rejected", test_invalid_arguments_rejected());
    printf("\nTests run: %u, passed: %u, failed: %u\n",
           tests_run, tests_passed, tests_run - tests_passed);
    return tests_run == tests_passed ? 0 : 1;
}
