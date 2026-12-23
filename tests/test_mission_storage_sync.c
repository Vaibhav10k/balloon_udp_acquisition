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

void mission_storage_test_fail_sync_on_chunk(uint64_t chunk_number,
                                             unsigned int failures);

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
    char template_path[] = "/tmp/hab_mission_sync_XXXXXX";
    if (sizeof(template_path) > capacity) {
        return 0;
    }
    memcpy(path, template_path, sizeof(template_path));
    return mkdtemp(path) != NULL;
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
    char leaf[96];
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

static int open_storage(mission_storage_t *storage, const char *root,
                        uint64_t chunk_size, uint32_t *mission_id) {
    mission_storage_config_t config;
    config.root_directory = root;
    config.chunk_size_bytes = chunk_size;
    config.sync_interval_ms = MISSION_STORAGE_DEFAULT_SYNC_INTERVAL_MS;
    return mission_storage_open(storage, &config, mission_id);
}

static int get_chunk_path(char *path, size_t capacity, const char *root,
                          uint64_t chunk_number) {
    char mission_path[TEST_PATH_CAP];
    char leaf[96];
    int written;
    if (!path_join(mission_path, sizeof(mission_path), root, "mission_000001")) {
        return 0;
    }
    written = snprintf(leaf, sizeof(leaf), "mission_000001_chunk_%06" PRIu64 ".bin",
                       chunk_number);
    return written >= 0 && (size_t)written < sizeof(leaf) &&
           path_join(path, capacity, mission_path, leaf);
}

static void fill_packet(uint8_t *packet, uint8_t seed) {
    size_t i;
    for (i = 0U; i < (size_t)HAB_PACKET_SIZE; ++i) {
        packet[i] = (uint8_t)(seed + (uint8_t)(i * 29U));
    }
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
    if (!ok) {
        return 0;
    }
    *size_out = (uint64_t)size;
    return 1;
}

static int file_equals_packets(const char *path, const uint8_t *packets,
                               size_t packet_count) {
    FILE *file = fopen(path, "rb");
    uint8_t buffer[HAB_PACKET_SIZE];
    size_t i;
    int ok = file != NULL;
    for (i = 0U; ok && i < packet_count; ++i) {
        ok = fread(buffer, 1U, sizeof(buffer), file) == sizeof(buffer) &&
             memcmp(buffer, packets + i * (size_t)HAB_PACKET_SIZE,
                    sizeof(buffer)) == 0;
    }
    if (ok && fgetc(file) != EOF) {
        ok = 0;
    }
    if (file != NULL && fclose(file) != 0) {
        ok = 0;
    }
    return ok;
}

static int write_packets(mission_storage_t *storage, uint8_t *packets,
                         size_t packet_count, uint64_t first_sequence) {
    size_t i;
    for (i = 0U; i < packet_count; ++i) {
        if (mission_storage_write_packet(
                storage, packets + i * (size_t)HAB_PACKET_SIZE,
                (size_t)HAB_PACKET_SIZE, first_sequence + (uint64_t)i) !=
            MISSION_STORAGE_OK) {
            return 0;
        }
    }
    return 1;
}

static int test_sync_empty_mission(void) {
    char root[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    mission_storage_stats_t stats;
    uint32_t id = 0U;
    int ok;
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
         mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
         stats.records_written == 0U && stats.records_durable == 0U &&
         stats.chunks_created == 0U;
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_sync_one_packet(void) {
    char root[TEST_PATH_CAP];
    char path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    mission_storage_stats_t stats;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    int ok;
    fill_packet(packet, 1U);
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, packet, sizeof(packet), 1U) ==
             MISSION_STORAGE_OK &&
         mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
         stats.records_written == 1U && stats.records_durable == 0U &&
         mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
         mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
         stats.records_written == 1U && stats.records_durable == 1U &&
         get_chunk_path(path, sizeof(path), root, 1U) &&
         file_equals_packets(path, packet, 1U);
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_sync_multiple_packets(void) {
    char root[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    mission_storage_stats_t stats;
    uint8_t packets[3U * HAB_PACKET_SIZE];
    uint32_t id = 0U;
    size_t i;
    int ok;
    for (i = 0U; i < 3U; ++i) {
        fill_packet(packets + i * HAB_PACKET_SIZE, (uint8_t)(20U + i));
    }
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK && write_packets(&storage, packets, 3U, 1U) &&
         mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
         stats.records_written == 3U && stats.records_durable == 0U &&
         mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
         mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
         stats.records_written == 3U && stats.records_durable == 3U;
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_writes_after_sync_remain_pending(void) {
    char root[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    mission_storage_stats_t stats;
    uint8_t packets[2U * HAB_PACKET_SIZE];
    uint32_t id = 0U;
    int ok;
    fill_packet(packets, 30U);
    fill_packet(packets + HAB_PACKET_SIZE, 31U);
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, packets, HAB_PACKET_SIZE, 1U) ==
             MISSION_STORAGE_OK &&
         mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, packets + HAB_PACKET_SIZE,
                                      HAB_PACKET_SIZE, 2U) == MISSION_STORAGE_OK &&
         mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
         stats.records_written == 2U && stats.records_durable == 1U;
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_repeated_sync_is_safe(void) {
    char root[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    mission_storage_stats_t stats;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    int ok;
    fill_packet(packet, 41U);
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, 3U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, packet, sizeof(packet), 1U) ==
             MISSION_STORAGE_OK &&
         mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
         mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
         mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
         stats.records_written == 1U && stats.records_durable == 1U &&
         stats.storage_errors == 0U;
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_sync_after_automatic_rotation(void) {
    char root[TEST_PATH_CAP];
    char path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    mission_storage_stats_t stats;
    uint8_t packets[3U * HAB_PACKET_SIZE];
    uint32_t id = 0U;
    uint64_t size;
    size_t i;
    int ok;
    for (i = 0U; i < 3U; ++i) {
        fill_packet(packets + i * HAB_PACKET_SIZE, (uint8_t)(55U + i));
    }
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, 2U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK && write_packets(&storage, packets, 3U, 7U) &&
         mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
         mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
         stats.records_written == 3U && stats.records_durable == 3U &&
         stats.chunks_created == 2U &&
         get_chunk_path(path, sizeof(path), root, 1U) && file_size(path, &size) &&
         size == 2U * (uint64_t)HAB_PACKET_SIZE &&
         file_equals_packets(path, packets, 2U) &&
         get_chunk_path(path, sizeof(path), root, 2U) && file_size(path, &size) &&
         size == (uint64_t)HAB_PACKET_SIZE &&
         file_equals_packets(path, packets + 2U * HAB_PACKET_SIZE, 1U);
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_sync_after_explicit_rotation(void) {
    char root[TEST_PATH_CAP];
    char path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    mission_storage_stats_t stats;
    uint8_t packets[2U * HAB_PACKET_SIZE];
    uint32_t id = 0U;
    int ok;
    fill_packet(packets, 70U);
    fill_packet(packets + HAB_PACKET_SIZE, 71U);
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, packets, HAB_PACKET_SIZE, 1U) ==
             MISSION_STORAGE_OK &&
         mission_storage_rotate_chunk(&storage) == MISSION_STORAGE_OK &&
         mission_storage_write_packet(&storage, packets + HAB_PACKET_SIZE,
                                      HAB_PACKET_SIZE, 2U) == MISSION_STORAGE_OK &&
         mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
         mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
         stats.records_written == 2U && stats.records_durable == 2U &&
         stats.chunks_created == 2U &&
         get_chunk_path(path, sizeof(path), root, 1U) &&
         file_equals_packets(path, packets, 1U) &&
         get_chunk_path(path, sizeof(path), root, 2U) &&
         file_equals_packets(path, packets + HAB_PACKET_SIZE, 1U);
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_sync_all_pending_chunks(void) {
    char root[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    mission_storage_stats_t stats;
    uint8_t packets[3U * HAB_PACKET_SIZE];
    uint32_t id = 0U;
    size_t i;
    int ok;
    for (i = 0U; i < 3U; ++i) {
        fill_packet(packets + i * HAB_PACKET_SIZE, (uint8_t)(90U + i));
    }
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK && write_packets(&storage, packets, 3U, 31U) &&
         mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
         mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
         stats.records_written == 3U && stats.records_durable == 3U &&
         stats.chunks_created == 3U;
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_sync_failure_preserves_contiguous_durable_prefix(void) {
    char root[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    mission_storage_stats_t stats;
    uint8_t packets[3U * HAB_PACKET_SIZE];
    uint32_t id = 0U;
    size_t i;
    int ok;
    for (i = 0U; i < 3U; ++i) {
        fill_packet(packets + i * HAB_PACKET_SIZE, (uint8_t)(120U + i));
    }
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK && write_packets(&storage, packets, 3U, 1U);
    if (ok) {
        mission_storage_test_fail_sync_on_chunk(2U, 1U);
        ok = mission_storage_sync(&storage) == MISSION_STORAGE_ERR_SYNC &&
             mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
             stats.records_written == 3U && stats.records_durable == 1U &&
             stats.storage_errors == 1U;
    }
    if (ok) {
        ok = mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
             mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
             stats.records_written == 3U && stats.records_durable == 3U &&
             stats.storage_errors == 1U;
    }
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_sync_does_not_change_source_or_file_contents(void) {
    char root[TEST_PATH_CAP];
    char path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packets[2U * HAB_PACKET_SIZE];
    uint8_t original[2U * HAB_PACKET_SIZE];
    uint32_t id = 0U;
    int ok;
    fill_packet(packets, 150U);
    fill_packet(packets + HAB_PACKET_SIZE, 151U);
    memcpy(original, packets, sizeof(packets));
    if (!create_test_directory(root, sizeof(root))) {
        return 0;
    }
    ok = open_storage(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK && write_packets(&storage, packets, 2U, 8U) &&
         mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
         memcmp(packets, original, sizeof(packets)) == 0 &&
         get_chunk_path(path, sizeof(path), root, 1U) &&
         file_equals_packets(path, original, 2U);
    (void)mission_storage_cleanup(&storage);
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
    report_test("sync_empty_mission", test_sync_empty_mission());
    report_test("sync_one_packet", test_sync_one_packet());
    report_test("sync_multiple_packets", test_sync_multiple_packets());
    report_test("writes_after_sync_remain_pending", test_writes_after_sync_remain_pending());
    report_test("repeated_sync_is_safe", test_repeated_sync_is_safe());
    report_test("sync_after_automatic_rotation", test_sync_after_automatic_rotation());
    report_test("sync_after_explicit_rotation", test_sync_after_explicit_rotation());
    report_test("sync_all_pending_chunks", test_sync_all_pending_chunks());
    report_test("sync_failure_preserves_contiguous_durable_prefix",
                test_sync_failure_preserves_contiguous_durable_prefix());
    report_test("sync_does_not_change_source_or_file_contents",
                test_sync_does_not_change_source_or_file_contents());
    printf("\nTests run: %u, passed: %u, failed: %u\n",
           tests_run, tests_passed, tests_run - tests_passed);
    return tests_run == tests_passed ? 0 : 1;
}
