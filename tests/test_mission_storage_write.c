#define _POSIX_C_SOURCE 200809L

#include "mission_storage.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#define TEST_PATH_CAP 4096U

void mission_storage_test_set_write_failure_after(size_t bytes);
int mission_storage_test_get_chunk_metadata(const mission_storage_t *storage,
                                            uint64_t chunk_number,
                                            uint64_t *first_sequence,
                                            uint64_t *last_sequence,
                                            uint64_t *record_count);

static unsigned int tests_run;
static unsigned int tests_passed;

static int path_join(char *out, size_t capacity, const char *root,
                     const char *leaf) {
    const size_t root_length = strlen(root);
    int needs_separator;
    int written;
#ifdef _WIN32
    needs_separator = root_length > 0U && root[root_length - 1U] != '\\' &&
                      root[root_length - 1U] != '/';
    written = snprintf(out, capacity, "%s%s%s", root,
                       needs_separator ? "\\" : "", leaf);
#else
    needs_separator = root_length > 0U && root[root_length - 1U] != '/';
    written = snprintf(out, capacity, "%s%s%s", root,
                       needs_separator ? "/" : "", leaf);
#endif
    return written >= 0 && (size_t)written < capacity;
}

static int create_test_directory(char *path, size_t capacity) {
#ifdef _WIN32
    char temp_path[MAX_PATH];
    char temp_file[MAX_PATH];
    const DWORD length = GetTempPathA((DWORD)sizeof(temp_path), temp_path);
    if (length == 0U || length >= (DWORD)sizeof(temp_path) ||
        GetTempFileNameA(temp_path, "hab", 0U, temp_file) == 0U ||
        DeleteFileA(temp_file) == 0 || CreateDirectoryA(temp_file, NULL) == 0) {
        return 0;
    }
    if (strlen(temp_file) >= capacity) {
        (void)RemoveDirectoryA(temp_file);
        return 0;
    }
    strcpy(path, temp_file);
    return 1;
#else
    char template_path[] = "/tmp/hab_mission_write_XXXXXX";
    if (sizeof(template_path) > capacity) {
        return 0;
    }
    memcpy(path, template_path, sizeof(template_path));
    return mkdtemp(path) != NULL;
#endif
}

static int is_directory(const char *path) {
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0U;
#else
    struct stat status;
    return stat(path, &status) == 0 && S_ISDIR(status.st_mode);
#endif
}

static int remove_file(const char *path) {
#ifdef _WIN32
    return DeleteFileA(path) != 0;
#else
    return unlink(path) == 0;
#endif
}

static void cleanup_root(const char *root) {
    char path[TEST_PATH_CAP];
    char mission_path[TEST_PATH_CAP];
    char leaf[80];
    unsigned int chunk;
    static const char *const allocator_files[] = {
        ".mission_id_allocator.state",
        ".mission_id_allocator.lock",
        ".mission_id_allocator.tmp"
    };
    size_t i;

    if (path_join(mission_path, sizeof(mission_path), root, "mission_000001")) {
        for (chunk = 1U; chunk <= 16U; ++chunk) {
            if (snprintf(leaf, sizeof(leaf), "mission_000001_chunk_%06u.bin",
                         chunk) > 0 &&
                path_join(path, sizeof(path), mission_path, leaf)) {
                (void)remove_file(path);
            }
        }
#ifdef _WIN32
        (void)RemoveDirectoryA(mission_path);
#else
        (void)rmdir(mission_path);
#endif
    }
    for (i = 0U; i < sizeof(allocator_files) / sizeof(allocator_files[0]); ++i) {
        if (path_join(path, sizeof(path), root, allocator_files[i])) {
            (void)remove_file(path);
        }
    }
#ifdef _WIN32
    (void)RemoveDirectoryA(root);
#else
    (void)rmdir(root);
#endif
}

static int make_mission_config(mission_storage_config_t *config,
                               const char *root, uint64_t chunk_size) {
    config->root_directory = root;
    config->chunk_size_bytes = chunk_size;
    config->sync_interval_ms = MISSION_STORAGE_DEFAULT_SYNC_INTERVAL_MS;
    return 1;
}

static int open_storage(mission_storage_t *storage, const char *root,
                        uint64_t chunk_size, uint32_t *mission_id) {
    mission_storage_config_t config;
    (void)make_mission_config(&config, root, chunk_size);
    return mission_storage_open(storage, &config, mission_id);
}

static int chunk_path(char *path, size_t capacity, const char *root,
                      uint32_t mission_id, uint64_t chunk_number) {
    char mission_leaf[32];
    char chunk_leaf[80];
    char directory[TEST_PATH_CAP];
    int written;
    written = snprintf(mission_leaf, sizeof(mission_leaf), "mission_%06" PRIu32,
                       mission_id);
    if (written < 0 || (size_t)written >= sizeof(mission_leaf) ||
        !path_join(directory, sizeof(directory), root, mission_leaf)) {
        return 0;
    }
    written = snprintf(chunk_leaf, sizeof(chunk_leaf),
                       "mission_%06" PRIu32 "_chunk_%06" PRIu64 ".bin",
                       mission_id, chunk_number);
    return written >= 0 && (size_t)written < sizeof(chunk_leaf) &&
           path_join(path, capacity, directory, chunk_leaf);
}

static int file_size(const char *path, uint64_t *size_out) {
    FILE *file = fopen(path, "rb");
    long size;
    int ok;
    if (file == NULL) {
        return 0;
    }
    ok = fseek(file, 0L, SEEK_END) == 0;
    size = ok ? ftell(file) : -1L;
    ok = ok && size >= 0L;
    if (fclose(file) != 0) {
        ok = 0;
    }
    if (!ok) return 0;
    *size_out = (uint64_t)size;
    return 1;
}

static int file_equals(const char *path, const uint8_t *expected, size_t length) {
    FILE *file = fopen(path, "rb");
    uint8_t buffer[HAB_PACKET_SIZE];
    int equal;
    if (file == NULL || length > sizeof(buffer)) {
        if (file != NULL) {
            (void)fclose(file);
        }
        return 0;
    }
    equal = fread(buffer, 1U, length, file) == length &&
            memcmp(buffer, expected, length) == 0 && fgetc(file) == EOF;
    if (fclose(file) != 0) {
        equal = 0;
    }
    return equal;
}

static void fill_packet(uint8_t *packet, uint8_t seed) {
    size_t i;
    for (i = 0U; i < (size_t)HAB_PACKET_SIZE; ++i) {
        packet[i] = (uint8_t)(seed + (uint8_t)(i * 37U));
    }
}

static int test_first_packet_creates_first_chunk(void) {
    char root[TEST_PATH_CAP];
    char path[TEST_PATH_CAP];
    char mission_directory[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t mission_id = 0U;
    uint64_t size = 0U;
    int ok;
    fill_packet(packet, 1U);
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, MISSION_STORAGE_DEFAULT_CHUNK_SIZE_BYTES,
                      &mission_id) == MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, packet, sizeof(packet), 1U) ==
             MISSION_STORAGE_OK && mission_id == 1U &&
         path_join(mission_directory, sizeof(mission_directory), root,
                   "mission_000001") && is_directory(mission_directory) &&
         chunk_path(path, sizeof(path), root, 1U, 1U) && file_size(path, &size) &&
         size == (uint64_t)HAB_PACKET_SIZE;
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_exact_raw_byte_preservation(void) {
    char root[TEST_PATH_CAP];
    char path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    int ok;
    fill_packet(packet, 19U);
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, MISSION_STORAGE_DEFAULT_CHUNK_SIZE_BYTES,
                      &id) == MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, packet, sizeof(packet), 4U) ==
             MISSION_STORAGE_OK && chunk_path(path, sizeof(path), root, id, 1U) &&
         file_equals(path, packet, sizeof(packet));
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_multiple_records_have_exact_boundaries(void) {
    char root[TEST_PATH_CAP];
    char path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packets[3][HAB_PACKET_SIZE];
    uint8_t stored[3U * HAB_PACKET_SIZE];
    uint32_t id = 0U;
    FILE *file;
    size_t i;
    int ok = 1;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    for (i = 0U; i < 3U; ++i) {
        fill_packet(packets[i], (uint8_t)(40U + i));
    }
    if (open_storage(&storage, root, MISSION_STORAGE_DEFAULT_CHUNK_SIZE_BYTES,
                     &id) != MISSION_STORAGE_OK) {
        cleanup_root(root);
        return 0;
    }
    for (i = 0U; i < 3U; ++i) {
        if (mission_storage_write_packet(&storage, packets[i], HAB_PACKET_SIZE,
                                         (uint64_t)i + 1U) != MISSION_STORAGE_OK) {
            ok = 0;
        }
    }
    ok = ok && chunk_path(path, sizeof(path), root, id, 1U);
    file = ok ? fopen(path, "rb") : NULL;
    if (file == NULL || fread(stored, 1U, sizeof(stored), file) != sizeof(stored) ||
        fgetc(file) != EOF) {
        ok = 0;
    }
    if (file != NULL && fclose(file) != 0) {
        ok = 0;
    }
    if (ok) {
        ok = memcmp(stored, packets[0], HAB_PACKET_SIZE) == 0 &&
             memcmp(stored + HAB_PACKET_SIZE, packets[1], HAB_PACKET_SIZE) == 0 &&
             memcmp(stored + 2U * HAB_PACKET_SIZE, packets[2], HAB_PACKET_SIZE) == 0;
    }
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_no_sequence_prefix_is_written(void) {
    char root[TEST_PATH_CAP];
    char path[TEST_PATH_CAP];
    uint64_t bytes = 0U;
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    int ok;
    fill_packet(packet, 90U);
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, MISSION_STORAGE_DEFAULT_CHUNK_SIZE_BYTES,
                      &id) == MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, packet, sizeof(packet),
                                      UINT64_C(0x0102030405060708)) ==
             MISSION_STORAGE_OK && chunk_path(path, sizeof(path), root, id, 1U) &&
         file_size(path, &bytes) && bytes == (uint64_t)HAB_PACKET_SIZE &&
         file_equals(path, packet, sizeof(packet));
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_source_buffer_is_unchanged(void) {
    char root[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint8_t original[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    int ok;
    fill_packet(packet, 121U);
    memcpy(original, packet, sizeof(packet));
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, MISSION_STORAGE_DEFAULT_CHUNK_SIZE_BYTES,
                      &id) == MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, packet, sizeof(packet), 1U) ==
             MISSION_STORAGE_OK && memcmp(packet, original, sizeof(packet)) == 0;
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_invalid_length_is_rejected(void) {
    char root[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    mission_storage_stats_t stats;
    uint32_t id = 0U;
    int ok;
    fill_packet(packet, 5U);
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, MISSION_STORAGE_DEFAULT_CHUNK_SIZE_BYTES,
                      &id) == MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, packet, HAB_PACKET_SIZE - 1U, 1U) ==
             MISSION_STORAGE_ERR_INVALID_CONFIG &&
         mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
         stats.records_written == 0U && stats.bytes_written == 0U &&
         stats.chunks_created == 0U && stats.storage_errors == 0U;
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_null_arguments_are_rejected(void) {
    char root[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    int ok;
    fill_packet(packet, 6U);
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = mission_storage_write_packet(NULL, packet, sizeof(packet), 1U) ==
             MISSION_STORAGE_ERR_NULL_POINTER &&
         mission_storage_write_packet(&storage, NULL, sizeof(packet), 1U) ==
             MISSION_STORAGE_ERR_NULL_POINTER &&
         open_storage(&storage, root, MISSION_STORAGE_DEFAULT_CHUNK_SIZE_BYTES,
                      &id) == MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, NULL, sizeof(packet), 1U) ==
             MISSION_STORAGE_ERR_NULL_POINTER;
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_sequence_continuity_and_chunk_metadata(void) {
    char root[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    uint64_t first = 0U;
    uint64_t last = 0U;
    uint64_t count = 0U;
    int ok;
    fill_packet(packet, 7U);
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, 2U * HAB_PACKET_SIZE, &id) == MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, packet, sizeof(packet), 10U) ==
             MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, packet, sizeof(packet), 12U) ==
             MISSION_STORAGE_ERR_INVALID_CONFIG &&
         mission_storage_write_packet(&storage, packet, sizeof(packet), 11U) ==
             MISSION_STORAGE_OK &&
         mission_storage_test_get_chunk_metadata(&storage, 1U, &first, &last, &count) &&
         first == 10U && last == 11U && count == 2U;
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_automatic_rotation_respects_chunk_limit(void) {
    char root[TEST_PATH_CAP];
    char path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    mission_storage_stats_t stats;
    uint32_t id = 0U;
    uint64_t size;
    uint64_t first;
    uint64_t last;
    uint64_t records;
    unsigned int i;
    int ok = 1;
    const uint64_t limit = 2U * (uint64_t)HAB_PACKET_SIZE + 17U;
    fill_packet(packet, 33U);
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, limit, &id) == MISSION_STORAGE_OK;
    for (i = 1U; ok && i <= 5U; ++i) {
        ok = mission_storage_write_packet(&storage, packet, sizeof(packet), i) ==
             MISSION_STORAGE_OK;
    }
    ok = ok && mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
         stats.chunks_created == 3U && stats.records_written == 5U &&
         stats.bytes_written == 5U * (uint64_t)HAB_PACKET_SIZE &&
         stats.records_durable == 0U;
    for (i = 1U; ok && i <= 3U; ++i) {
        ok = chunk_path(path, sizeof(path), root, id, i) && file_size(path, &size) &&
             size <= limit && size % HAB_PACKET_SIZE == 0U &&
             mission_storage_test_get_chunk_metadata(&storage, i, &first, &last,
                                                     &records) &&
             records == (i < 3U ? 2U : 1U) &&
             last - first + 1U == records;
    }
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_explicit_rotation_starts_next_chunk(void) {
    char root[TEST_PATH_CAP];
    char path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    uint64_t first;
    uint64_t last;
    uint64_t count;
    uint64_t size;
    int ok;
    fill_packet(packet, 60U);
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, packet, sizeof(packet), 20U) ==
             MISSION_STORAGE_OK &&
         mission_storage_rotate_chunk(&storage) == MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, packet, sizeof(packet), 21U) ==
             MISSION_STORAGE_OK &&
         chunk_path(path, sizeof(path), root, id, 1U) && file_size(path, &size) &&
         size == HAB_PACKET_SIZE &&
         mission_storage_test_get_chunk_metadata(&storage, 1U, &first, &last, &count) &&
         first == 20U && last == 20U && count == 1U &&
         chunk_path(path, sizeof(path), root, id, 2U) && file_size(path, &size) &&
         size == HAB_PACKET_SIZE &&
         mission_storage_test_get_chunk_metadata(&storage, 2U, &first, &last, &count) &&
         first == 21U && last == 21U && count == 1U;
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_stats_only_count_complete_records(void) {
    char root[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    mission_storage_stats_t stats;
    uint32_t id = 0U;
    int ok;
    fill_packet(packet, 8U);
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, MISSION_STORAGE_DEFAULT_CHUNK_SIZE_BYTES,
                      &id) == MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, packet, sizeof(packet), 1U) ==
             MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, packet, sizeof(packet), 2U) ==
             MISSION_STORAGE_OK &&
         mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
         stats.records_written == 2U &&
         stats.bytes_written == 2U * (uint64_t)HAB_PACKET_SIZE &&
         stats.records_durable == 0U && stats.chunks_created == 1U &&
         stats.storage_errors == 0U;
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_cleanup_preserves_chunk_files(void) {
    char root[TEST_PATH_CAP];
    char path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    int ok;
    fill_packet(packet, 9U);
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, MISSION_STORAGE_DEFAULT_CHUNK_SIZE_BYTES,
                      &id) == MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, packet, sizeof(packet), 1U) ==
             MISSION_STORAGE_OK &&
         chunk_path(path, sizeof(path), root, id, 1U) &&
         mission_storage_cleanup(&storage) == MISSION_STORAGE_OK &&
         is_directory((path_join(path, sizeof(path), root, "mission_000001")
                           ? path : "")) &&
         chunk_path(path, sizeof(path), root, id, 1U) && file_equals(path, packet, sizeof(packet));
    cleanup_root(root);
    return ok;
}

static int test_partial_write_fails_context_and_preserves_tail(void) {
    char root[TEST_PATH_CAP];
    char path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    mission_storage_stats_t stats;
    uint32_t id = 0U;
    uint64_t size = 0U;
    int ok;
    fill_packet(packet, 10U);
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, MISSION_STORAGE_DEFAULT_CHUNK_SIZE_BYTES,
                      &id) == MISSION_STORAGE_OK;
    if (ok) {
        mission_storage_test_set_write_failure_after(137U);
        ok = mission_storage_write_packet(&storage, packet, sizeof(packet), 1U) ==
             MISSION_STORAGE_ERR_WRITE;
        mission_storage_test_set_write_failure_after(SIZE_MAX);
    }
    ok = ok && mission_storage_write_packet(&storage, packet, sizeof(packet), 2U) ==
                   MISSION_STORAGE_ERR_WRITE &&
         mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
         stats.records_written == 0U && stats.bytes_written == 0U &&
         stats.records_durable == 0U && stats.storage_errors == 1U &&
         chunk_path(path, sizeof(path), root, id, 1U) && file_size(path, &size) &&
         size == 137U && mission_storage_cleanup(&storage) == MISSION_STORAGE_OK &&
         file_size(path, &size) && size == 137U;
    cleanup_root(root);
    return ok;
}

static void report_test(const char *name, int passed) {
    ++tests_run;
    if (passed) {
        ++tests_passed;
        printf("PASS: %s\n", name);
    } else {
        printf("FAIL: %s\n", name);
    }
}

int main(void) {
    report_test("first_packet_creates_first_chunk", test_first_packet_creates_first_chunk());
    report_test("exact_raw_byte_preservation", test_exact_raw_byte_preservation());
    report_test("multiple_records_have_exact_boundaries",
                test_multiple_records_have_exact_boundaries());
    report_test("no_sequence_prefix_is_written", test_no_sequence_prefix_is_written());
    report_test("source_buffer_is_unchanged", test_source_buffer_is_unchanged());
    report_test("invalid_length_is_rejected", test_invalid_length_is_rejected());
    report_test("null_arguments_are_rejected", test_null_arguments_are_rejected());
    report_test("sequence_continuity_and_chunk_metadata",
                test_sequence_continuity_and_chunk_metadata());
    report_test("automatic_rotation_respects_chunk_limit",
                test_automatic_rotation_respects_chunk_limit());
    report_test("explicit_rotation_starts_next_chunk",
                test_explicit_rotation_starts_next_chunk());
    report_test("stats_only_count_complete_records", test_stats_only_count_complete_records());
    report_test("cleanup_preserves_chunk_files", test_cleanup_preserves_chunk_files());
    report_test("partial_write_fails_context_and_preserves_tail",
                test_partial_write_fails_context_and_preserves_tail());
    printf("\nTests run: %u, passed: %u, failed: %u\n",
           tests_run, tests_passed, tests_run - tests_passed);
    return tests_run == tests_passed ? 0 : 1;
}
