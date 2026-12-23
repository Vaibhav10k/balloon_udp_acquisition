#define _POSIX_C_SOURCE 200809L

#include "mission_storage.h"
#include "chunk_integrity.h"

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

void mission_storage_test_fail_manifest_replace(unsigned int failures);
void mission_storage_test_fail_sync_on_chunk(uint64_t chunk_number,
                                             unsigned int failures);
void mission_storage_test_set_write_failure_after(size_t bytes);
void mission_storage_test_mark_sequence_unknown(mission_storage_t *storage,
                                                uint64_t chunk_number);
void mission_storage_test_fail_hash_on_chunk(uint64_t chunk_number,
                                             unsigned int failures);
void mission_storage_test_fail_manifest_replace_after(
    unsigned int successful_replacements, unsigned int failures);
uint64_t mission_storage_test_get_hash_attempt_count(void);

_Static_assert(MISSION_STORAGE_OK == 0, "existing storage error values changed");
_Static_assert(MISSION_STORAGE_ERR_INTERNAL == 14,
               "existing storage error values changed");
_Static_assert(MISSION_STORAGE_ERR_INTEGRITY == 15,
               "integrity error must be appended");

static unsigned int tests_run;
static unsigned int tests_passed;

static int join_path(char *out, size_t capacity, const char *base,
                     const char *leaf) {
    int count;
#ifdef _WIN32
    count = snprintf(out, capacity, "%s\\%s", base, leaf);
#else
    count = snprintf(out, capacity, "%s/%s", base, leaf);
#endif
    return count >= 0 && (size_t)count < capacity;
}

static int make_root(char *root, size_t capacity) {
    if (capacity == 0U) return 0;
    root[0] = '\0';
#ifdef _WIN32
    char temp[MAX_PATH];
    char file[MAX_PATH];
    DWORD length = GetTempPathA((DWORD)sizeof(temp), temp);
    if (length == 0U || length >= (DWORD)sizeof(temp) ||
        GetTempFileNameA(temp, "hab", 0U, file) == 0U ||
        DeleteFileA(file) == 0 || CreateDirectoryA(file, NULL) == 0 ||
        strlen(file) >= capacity) {
        return 0;
    }
    strcpy(root, file);
    return 1;
#else
    char template_path[] = "/tmp/hab_manifest_XXXXXX";
    if (sizeof(template_path) > capacity) return 0;
    memcpy(root, template_path, sizeof(template_path));
    return mkdtemp(root) != NULL;
#endif
}

static void remove_path(const char *path) {
#ifdef _WIN32
    (void)DeleteFileA(path);
#else
    (void)unlink(path);
#endif
}

static void cleanup_root(const char *root) {
    char mission[TEST_PATH_CAP];
    char path[TEST_PATH_CAP];
    char leaf[128];
    unsigned int i;
    static const char *const root_files[] = {
        ".mission_id_allocator.state", ".mission_id_allocator.lock",
        ".mission_id_allocator.tmp"
    };
    if (join_path(mission, sizeof(mission), root, "mission_000001")) {
        if (join_path(path, sizeof(path), mission, "mission_manifest.tsv"))
            remove_path(path);
        if (join_path(path, sizeof(path), mission, "mission_manifest.tsv.tmp"))
            remove_path(path);
        for (i = 1U; i <= 8U; ++i) {
            (void)snprintf(leaf, sizeof(leaf),
                           "mission_000001_chunk_%06u.bin", i);
            if (join_path(path, sizeof(path), mission, leaf)) remove_path(path);
        }
#ifdef _WIN32
        (void)RemoveDirectoryA(mission);
#else
        (void)rmdir(mission);
#endif
    }
    for (i = 0U; i < sizeof(root_files) / sizeof(root_files[0]); ++i) {
        if (join_path(path, sizeof(path), root, root_files[i])) remove_path(path);
    }
#ifdef _WIN32
    (void)RemoveDirectoryA(root);
#else
    (void)rmdir(root);
#endif
}

static int open_mission(mission_storage_t *storage, const char *root,
                        uint64_t chunk_size, uint32_t *id) {
    mission_storage_config_t config;
    config.root_directory = root;
    config.chunk_size_bytes = chunk_size;
    config.sync_interval_ms = MISSION_STORAGE_DEFAULT_SYNC_INTERVAL_MS;
    return mission_storage_open(storage, &config, id);
}

static int manifest_path(char *path, size_t capacity, const char *root) {
    char mission[TEST_PATH_CAP];
    return join_path(mission, sizeof(mission), root, "mission_000001") &&
           join_path(path, capacity, mission, "mission_manifest.tsv");
}

static int chunk_path(char *path, size_t capacity, const char *root,
                      uint32_t id, uint64_t number) {
    char mission_leaf[64];
    char chunk_leaf[96];
    char mission[TEST_PATH_CAP];
    int count = snprintf(mission_leaf, sizeof(mission_leaf), "mission_%06" PRIu32, id);
    if (count < 0 || (size_t)count >= sizeof(mission_leaf) ||
        !join_path(mission, sizeof(mission), root, mission_leaf)) return 0;
    count = snprintf(chunk_leaf, sizeof(chunk_leaf),
                     "mission_%06" PRIu32 "_chunk_%06" PRIu64 ".bin", id, number);
    return count >= 0 && (size_t)count < sizeof(chunk_leaf) &&
           join_path(path, capacity, mission, chunk_leaf);
}

static int read_file(const char *path, char *buffer, size_t capacity,
                     size_t *length_out) {
    FILE *file = fopen(path, "rb");
    size_t length;
    int ok;
    if (file == NULL || capacity == 0U) {
        if (file != NULL) (void)fclose(file);
        return 0;
    }
    length = fread(buffer, 1U, capacity - 1U, file);
    ok = !ferror(file) && feof(file);
    if (fclose(file) != 0) ok = 0;
    if (!ok) return 0;
    buffer[length] = '\0';
    *length_out = length;
    return 1;
}

static int contains(const char *path, const char *needle) {
    char contents[32768];
    size_t length;
    return read_file(path, contents, sizeof(contents), &length) &&
           strstr(contents, needle) != NULL;
}

static int read_chunk_digest(const char *manifest, uint64_t chunk_number,
                             char digest_hex[65]) {
    char contents[32768];
    char key[48];
    char *row;
    char *field;
    char *newline;
    size_t file_length;
    size_t i;
    int count = snprintf(key, sizeof(key), "chunk\t%" PRIu64 "\t", chunk_number);
    if (count < 0 || (size_t)count >= sizeof(key) ||
        !read_file(manifest, contents, sizeof(contents), &file_length)) {
        return 0;
    }
    row = strstr(contents, key);
    if (row == NULL) return 0;
    field = row;
    for (i = 0U; i < 10U; ++i) {
        field = strchr(field, '\t');
        if (field == NULL) return 0;
        ++field;
    }
    newline = strchr(field, '\n');
    if (newline == NULL || (size_t)(newline - field) > 64U) return 0;
    if ((size_t)(newline - field) == 64U &&
        newline[1] != '\0' && (size_t)(newline - contents) >= file_length) {
        return 0;
    }
    i = (size_t)(newline - field);
    memcpy(digest_hex, field, i);
    digest_hex[i] = '\0';
    return 1;
}

static int is_lowercase_sha256(const char digest_hex[65]) {
    size_t i;
    if (strlen(digest_hex) != 64U) return 0;
    for (i = 0U; i < 64U; ++i) {
        if (!((digest_hex[i] >= '0' && digest_hex[i] <= '9') ||
              (digest_hex[i] >= 'a' && digest_hex[i] <= 'f'))) {
            return 0;
        }
    }
    return 1;
}

static int verify_manifest_digest(const char *root, uint32_t id,
                                  uint64_t chunk_number) {
    char manifest[TEST_PATH_CAP];
    char path[TEST_PATH_CAP];
    char digest_hex[65];
    uint8_t digest[CHUNK_INTEGRITY_SHA256_SIZE];
    size_t i;
    if (!manifest_path(manifest, sizeof(manifest), root) ||
        !chunk_path(path, sizeof(path), root, id, chunk_number) ||
        !read_chunk_digest(manifest, chunk_number, digest_hex) ||
        !is_lowercase_sha256(digest_hex)) {
        return 0;
    }
    for (i = 0U; i < CHUNK_INTEGRITY_SHA256_SIZE; ++i) {
        unsigned int value;
        char pair[3] = {digest_hex[i * 2U], digest_hex[i * 2U + 1U], '\0'};
        if (sscanf(pair, "%2x", &value) != 1) return 0;
        digest[i] = (uint8_t)value;
    }
    return chunk_integrity_verify_file(path, HAB_PACKET_SIZE, digest) ==
           CHUNK_INTEGRITY_OK;
}

static void fill_packet(uint8_t *packet, uint8_t seed) {
    size_t i;
    for (i = 0U; i < (size_t)HAB_PACKET_SIZE; ++i)
        packet[i] = (uint8_t)(seed + (uint8_t)(i * 31U));
}

static int write_one(mission_storage_t *storage, uint8_t *packet,
                     uint64_t sequence) {
    return mission_storage_write_packet(storage, packet, HAB_PACKET_SIZE,
                                        sequence) == MISSION_STORAGE_OK;
}

static int test_initial_manifest_creation(void) {
    char root[TEST_PATH_CAP], path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint32_t id = 0U;
    int ok = make_root(root, sizeof(root)) &&
             open_mission(&storage, root, MISSION_STORAGE_DEFAULT_CHUNK_SIZE_BYTES,
                          &id) == MISSION_STORAGE_OK &&
             manifest_path(path, sizeof(path), root) &&
             contains(path, "HAB_MISSION_MANIFEST\t1\n") &&
             contains(path, "mission\tmission_state\tIN_PROGRESS\n");
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_manifest_has_correct_mission_id(void) {
    char root[TEST_PATH_CAP], path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint32_t id = 0U;
    int ok = make_root(root, sizeof(root)) &&
             open_mission(&storage, root, HAB_PACKET_SIZE, &id) == MISSION_STORAGE_OK &&
             id == 1U && manifest_path(path, sizeof(path), root) &&
             contains(path, "mission\tmission_id\t000001\n");
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_manifest_has_packet_and_chunk_configuration(void) {
    char root[TEST_PATH_CAP], path[TEST_PATH_CAP], expected[128];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint32_t id = 0U;
    uint64_t limit = 5U * (uint64_t)HAB_PACKET_SIZE;
    int ok = make_root(root, sizeof(root)) &&
             open_mission(&storage, root, limit, &id) == MISSION_STORAGE_OK &&
             manifest_path(path, sizeof(path), root) &&
             contains(path, "mission\tpacket_size_bytes\t1042\n");
    (void)snprintf(expected, sizeof(expected),
                   "mission\tchunk_size_limit_bytes\t%" PRIu64 "\n", limit);
    ok = ok && contains(path, expected);
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_initial_manifest_has_zero_records(void) {
    char root[TEST_PATH_CAP], path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint32_t id = 0U;
    int ok = make_root(root, sizeof(root)) &&
             open_mission(&storage, root, HAB_PACKET_SIZE, &id) == MISSION_STORAGE_OK &&
             manifest_path(path, sizeof(path), root) &&
             contains(path, "mission\trecords_written\t0\n") &&
             contains(path, "mission\trecords_durable\t0\n") &&
             contains(path, "mission\tchunks_created\t0\n");
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_chunk_creation_and_rotation_metadata(void) {
    char root[TEST_PATH_CAP], path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    int ok;
    fill_packet(packet, 1U);
    ok = make_root(root, sizeof(root)) &&
         open_mission(&storage, root, HAB_PACKET_SIZE, &id) == MISSION_STORAGE_OK &&
         write_one(&storage, packet, 10U) &&
         mission_storage_rotate_chunk(&storage) == MISSION_STORAGE_OK &&
         write_one(&storage, packet, 11U) &&
         manifest_path(path, sizeof(path), root) &&
         contains(path, "chunk\t1\tmission_000001_chunk_000001.bin\t10\t10\t1\t1042\t0\tPENDING\tKNOWN\t-\n") &&
         contains(path, "chunk\t2\tmission_000001_chunk_000002.bin\t11\t11\t1\t1042\t0\tPENDING\tKNOWN\t-\n");
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_pending_status(void) {
    char root[TEST_PATH_CAP], path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    fill_packet(packet, 2U);
    int ok = make_root(root, sizeof(root)) &&
             open_mission(&storage, root, HAB_PACKET_SIZE, &id) == MISSION_STORAGE_OK &&
             write_one(&storage, packet, 1U) && manifest_path(path, sizeof(path), root) &&
             contains(path, "\t1\t1042\t0\tPENDING\tKNOWN\t-\n");
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_partial_status_after_checkpoint_and_new_write(void) {
    char root[TEST_PATH_CAP], path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    fill_packet(packet, 3U);
    int ok = make_root(root, sizeof(root)) &&
             open_mission(&storage, root, 8U * HAB_PACKET_SIZE, &id) == MISSION_STORAGE_OK &&
             write_one(&storage, packet, 1U) &&
             mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
             write_one(&storage, packet, 2U) &&
             mission_storage_rotate_chunk(&storage) == MISSION_STORAGE_OK &&
             manifest_path(path, sizeof(path), root) &&
             contains(path, "\t2\t2084\t1\tPARTIAL\tKNOWN\t-\n");
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_synced_status_and_durable_count(void) {
    char root[TEST_PATH_CAP], path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    mission_storage_stats_t stats;
    uint32_t id = 0U;
    fill_packet(packet, 4U);
    int ok = make_root(root, sizeof(root)) &&
             open_mission(&storage, root, HAB_PACKET_SIZE, &id) == MISSION_STORAGE_OK &&
             write_one(&storage, packet, 1U) &&
             mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
             mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
             stats.records_written == 1U && stats.records_durable == 1U &&
             manifest_path(path, sizeof(path), root) &&
             contains(path, "mission\trecords_durable\t1\n") &&
             contains(path, "\t1\t1042\t1\tSYNCED\tKNOWN\t-\n");
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_sync_failure_status_and_retry(void) {
    char root[TEST_PATH_CAP], path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    mission_storage_stats_t stats;
    uint32_t id = 0U;
    fill_packet(packet, 5U);
    int ok = make_root(root, sizeof(root)) &&
             open_mission(&storage, root, HAB_PACKET_SIZE, &id) == MISSION_STORAGE_OK &&
             write_one(&storage, packet, 1U);
    if (ok) {
        mission_storage_test_fail_sync_on_chunk(1U, 1U);
        ok = mission_storage_sync(&storage) == MISSION_STORAGE_ERR_SYNC &&
             mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
             stats.records_durable == 0U && manifest_path(path, sizeof(path), root) &&
             contains(path, "\t0\tERROR\tKNOWN\t-\n") &&
             mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
             contains(path, "\t1\tSYNCED\tKNOWN\t-\n");
    }
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_clean_close_finalizes_manifest(void) {
    char root[TEST_PATH_CAP], path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    fill_packet(packet, 6U);
    int ok = make_root(root, sizeof(root)) &&
             open_mission(&storage, root, HAB_PACKET_SIZE, &id) == MISSION_STORAGE_OK &&
             write_one(&storage, packet, 1U) &&
             mission_storage_close(&storage) == MISSION_STORAGE_OK &&
             storage.implementation == NULL &&
             manifest_path(path, sizeof(path), root) &&
             contains(path, "mission\tmission_state\tCLEANLY_CLOSED\n") &&
             contains(path, "mission\tclean_shutdown\t1\n");
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_partial_write_marks_recovery(void) {
    char root[TEST_PATH_CAP], path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    fill_packet(packet, 7U);
    int ok = make_root(root, sizeof(root)) &&
             open_mission(&storage, root, HAB_PACKET_SIZE, &id) == MISSION_STORAGE_OK;
    if (ok) {
        mission_storage_test_set_write_failure_after(137U);
        ok = mission_storage_write_packet(&storage, packet, sizeof(packet), 1U) ==
             MISSION_STORAGE_ERR_WRITE;
        mission_storage_test_set_write_failure_after(SIZE_MAX);
    }
    ok = ok && manifest_path(path, sizeof(path), root) &&
         contains(path, "mission\tmission_state\tNEEDS_RECOVERY\n") &&
         contains(path, "\t0\t137\t0\tPENDING\tKNOWN\t-\n");
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_manifest_replace_failure_preserves_committed_file(void) {
    char root[TEST_PATH_CAP], path[TEST_PATH_CAP];
    char before[32768], after[32768];
    size_t before_length, after_length;
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE], file_bytes[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    FILE *file;
    fill_packet(packet, 8U);
    int ok = make_root(root, sizeof(root)) &&
             open_mission(&storage, root, HAB_PACKET_SIZE, &id) == MISSION_STORAGE_OK &&
             write_one(&storage, packet, 1U) &&
             manifest_path(path, sizeof(path), root) &&
             read_file(path, before, sizeof(before), &before_length);
    if (ok) {
        mission_storage_test_fail_manifest_replace(1U);
        ok = mission_storage_sync(&storage) == MISSION_STORAGE_ERR_MANIFEST &&
             read_file(path, after, sizeof(after), &after_length) &&
             before_length == after_length && memcmp(before, after, before_length) == 0;
    }
    if (ok) {
        char chunk[TEST_PATH_CAP];
        ok = chunk_path(chunk, sizeof(chunk), root, id, 1U);
        file = ok ? fopen(chunk, "rb") : NULL;
        ok = file != NULL && fread(file_bytes, 1U, sizeof(file_bytes), file) ==
             sizeof(file_bytes) && memcmp(file_bytes, packet, sizeof(packet)) == 0;
        if (file != NULL && fclose(file) != 0) ok = 0;
    }
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_leftover_temporary_file_is_ignored(void) {
    char root[TEST_PATH_CAP], path[TEST_PATH_CAP], temp[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint32_t id = 0U;
    FILE *file;
    int ok = make_root(root, sizeof(root)) &&
             open_mission(&storage, root, HAB_PACKET_SIZE, &id) == MISSION_STORAGE_OK &&
             manifest_path(path, sizeof(path), root) &&
             join_path(temp, sizeof(temp), root, "mission_000001");
    if (ok) {
        char candidate[TEST_PATH_CAP];
        ok = join_path(candidate, sizeof(candidate), temp,
                       "mission_manifest.tsv.tmp.orphan");
        file = ok ? fopen(candidate, "wb") : NULL;
        ok = file != NULL && fputs("NOT A COMMITTED MANIFEST\n", file) >= 0;
        if (file != NULL && fclose(file) != 0) ok = 0;
        ok = ok && contains(path, "HAB_MISSION_MANIFEST\t1\n") &&
             !contains(path, "NOT A COMMITTED MANIFEST");
        if (ok) remove_path(candidate);
    }
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_manifest_failure_does_not_change_packet_bytes(void) {
    char root[TEST_PATH_CAP], path[TEST_PATH_CAP];
    uint8_t packet[HAB_PACKET_SIZE], actual[HAB_PACKET_SIZE];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint32_t id = 0U;
    FILE *file;
    fill_packet(packet, 9U);
    int ok = make_root(root, sizeof(root)) &&
             open_mission(&storage, root, HAB_PACKET_SIZE, &id) == MISSION_STORAGE_OK &&
             write_one(&storage, packet, 1U);
    if (ok) {
        mission_storage_test_fail_manifest_replace(1U);
        ok = mission_storage_sync(&storage) == MISSION_STORAGE_ERR_MANIFEST &&
             chunk_path(path, sizeof(path), root, id, 1U);
        file = ok ? fopen(path, "rb") : NULL;
        ok = file != NULL && fread(actual, 1U, sizeof(actual), file) == sizeof(actual) &&
             memcmp(actual, packet, sizeof(packet)) == 0;
        if (file != NULL && fclose(file) != 0) ok = 0;
    }
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_sequence_metadata_can_be_unknown(void) {
    char root[TEST_PATH_CAP], path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    fill_packet(packet, 10U);
    int ok = make_root(root, sizeof(root)) &&
             open_mission(&storage, root, HAB_PACKET_SIZE, &id) == MISSION_STORAGE_OK &&
             write_one(&storage, packet, 1U);
    if (ok) {
        mission_storage_test_mark_sequence_unknown(&storage, 1U);
        ok = mission_storage_rotate_chunk(&storage) == MISSION_STORAGE_OK &&
             manifest_path(path, sizeof(path), root) &&
             contains(path, "\tUNKNOWN\t-\n");
    }
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_close_failure_does_not_claim_clean_shutdown(void) {
    char root[TEST_PATH_CAP], path[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    fill_packet(packet, 11U);
    int ok = make_root(root, sizeof(root)) &&
             open_mission(&storage, root, HAB_PACKET_SIZE, &id) == MISSION_STORAGE_OK &&
             write_one(&storage, packet, 1U);
    if (ok) {
        mission_storage_test_fail_sync_on_chunk(1U, 1U);
        ok = mission_storage_close(&storage) == MISSION_STORAGE_ERR_SYNC &&
             storage.implementation != NULL &&
             manifest_path(path, sizeof(path), root) &&
             !contains(path, "mission\tclean_shutdown\t1\n");
    }
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_active_chunk_remains_without_digest_after_sync(void) {
    char root[TEST_PATH_CAP] = {0};
    char manifest[TEST_PATH_CAP];
    char digest[65];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    uint64_t attempts_before = mission_storage_test_get_hash_attempt_count();
    int ok;
    fill_packet(packet, 12U);
    ok = make_root(root, sizeof(root)) &&
         open_mission(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         write_one(&storage, packet, 1U) &&
         manifest_path(manifest, sizeof(manifest), root) &&
         read_chunk_digest(manifest, 1U, digest) && strcmp(digest, "-") == 0 &&
         mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
         read_chunk_digest(manifest, 1U, digest) && strcmp(digest, "-") == 0 &&
         mission_storage_test_get_hash_attempt_count() == attempts_before;
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_rotated_chunk_digest_is_recorded_and_verifies(void) {
    char root[TEST_PATH_CAP] = {0};
    char manifest[TEST_PATH_CAP];
    char path[TEST_PATH_CAP];
    char digest_hex[65];
    uint8_t expected_digest[CHUNK_INTEGRITY_SHA256_SIZE];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    int ok;
    fill_packet(packet, 13U);
    ok = make_root(root, sizeof(root)) &&
         open_mission(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         write_one(&storage, packet, 1U) &&
         mission_storage_rotate_chunk(&storage) == MISSION_STORAGE_OK &&
         manifest_path(manifest, sizeof(manifest), root) &&
         read_chunk_digest(manifest, 1U, digest_hex) &&
         strcmp(digest_hex, "-") == 0 &&
         mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
         read_chunk_digest(manifest, 1U, digest_hex) &&
         is_lowercase_sha256(digest_hex) &&
         chunk_path(path, sizeof(path), root, id, 1U);
    if (ok) {
        size_t i;
        for (i = 0U; i < CHUNK_INTEGRITY_SHA256_SIZE; ++i) {
            unsigned int value;
            char pair[3] = {digest_hex[i * 2U],
                            digest_hex[i * 2U + 1U], '\0'};
            if (sscanf(pair, "%2x", &value) != 1) {
                ok = 0;
                break;
            }
            expected_digest[i] = (uint8_t)value;
        }
    }
    ok = ok && chunk_integrity_verify_file(
                   path, HAB_PACKET_SIZE, expected_digest) == CHUNK_INTEGRITY_OK;
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_automatic_rotation_hashes_only_inactive_chunk(void) {
    char root[TEST_PATH_CAP] = {0};
    char manifest[TEST_PATH_CAP];
    char first_digest[65], active_digest[65];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    int ok;
    fill_packet(packet, 14U);
    ok = make_root(root, sizeof(root)) &&
         open_mission(&storage, root, HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         write_one(&storage, packet, 1U) &&
         write_one(&storage, packet, 2U) &&
         mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
         manifest_path(manifest, sizeof(manifest), root) &&
         read_chunk_digest(manifest, 1U, first_digest) &&
         is_lowercase_sha256(first_digest) &&
         read_chunk_digest(manifest, 2U, active_digest) &&
         strcmp(active_digest, "-") == 0;
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_previously_synchronized_chunk_hashes_after_rotation(void) {
    char root[TEST_PATH_CAP] = {0};
    char manifest[TEST_PATH_CAP];
    char digest[65];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    uint64_t attempts_before = mission_storage_test_get_hash_attempt_count();
    int ok;
    fill_packet(packet, 15U);
    ok = make_root(root, sizeof(root)) &&
         open_mission(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         write_one(&storage, packet, 1U) &&
         mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
         manifest_path(manifest, sizeof(manifest), root) &&
         read_chunk_digest(manifest, 1U, digest) && strcmp(digest, "-") == 0 &&
         mission_storage_rotate_chunk(&storage) == MISSION_STORAGE_OK &&
         mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
         read_chunk_digest(manifest, 1U, digest) &&
         is_lowercase_sha256(digest) &&
         mission_storage_test_get_hash_attempt_count() == attempts_before + 1U;
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_multiple_inactive_chunks_receive_digests(void) {
    char root[TEST_PATH_CAP] = {0};
    char manifest[TEST_PATH_CAP];
    char first_digest[65], second_digest[65], active_digest[65];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    int ok;
    fill_packet(packet, 16U);
    ok = make_root(root, sizeof(root)) &&
         open_mission(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         write_one(&storage, packet, 1U) &&
         mission_storage_rotate_chunk(&storage) == MISSION_STORAGE_OK &&
         write_one(&storage, packet, 2U) &&
         mission_storage_rotate_chunk(&storage) == MISSION_STORAGE_OK &&
         write_one(&storage, packet, 3U) &&
         mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
         manifest_path(manifest, sizeof(manifest), root) &&
         read_chunk_digest(manifest, 1U, first_digest) &&
         is_lowercase_sha256(first_digest) &&
         read_chunk_digest(manifest, 2U, second_digest) &&
         is_lowercase_sha256(second_digest) &&
         read_chunk_digest(manifest, 3U, active_digest) &&
         strcmp(active_digest, "-") == 0;
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_sync_failure_prevents_digest_until_retry(void) {
    char root[TEST_PATH_CAP] = {0};
    char manifest[TEST_PATH_CAP];
    char digest[65];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    uint64_t attempts_before = mission_storage_test_get_hash_attempt_count();
    int ok;
    fill_packet(packet, 17U);
    ok = make_root(root, sizeof(root)) &&
         open_mission(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         write_one(&storage, packet, 1U) &&
         mission_storage_rotate_chunk(&storage) == MISSION_STORAGE_OK &&
         write_one(&storage, packet, 2U) &&
         manifest_path(manifest, sizeof(manifest), root);
    if (ok) {
        mission_storage_test_fail_sync_on_chunk(1U, 1U);
        ok = mission_storage_sync(&storage) == MISSION_STORAGE_ERR_SYNC &&
             read_chunk_digest(manifest, 1U, digest) &&
             strcmp(digest, "-") == 0 &&
             mission_storage_test_get_hash_attempt_count() == attempts_before &&
             mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
             read_chunk_digest(manifest, 1U, digest) &&
             is_lowercase_sha256(digest);
    }
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_hash_failure_preserves_data_and_retries(void) {
    char root[TEST_PATH_CAP] = {0};
    char manifest[TEST_PATH_CAP], path[TEST_PATH_CAP];
    char digest[65];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    mission_storage_stats_t stats;
    uint8_t packet[HAB_PACKET_SIZE], stored[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    uint64_t attempts_before = mission_storage_test_get_hash_attempt_count();
    FILE *file;
    int ok;
    fill_packet(packet, 18U);
    ok = make_root(root, sizeof(root)) &&
         open_mission(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         write_one(&storage, packet, 1U) &&
         mission_storage_rotate_chunk(&storage) == MISSION_STORAGE_OK &&
         manifest_path(manifest, sizeof(manifest), root) &&
         chunk_path(path, sizeof(path), root, id, 1U);
    if (ok) {
        mission_storage_test_fail_hash_on_chunk(1U, 1U);
        ok = mission_storage_sync(&storage) == MISSION_STORAGE_ERR_INTEGRITY &&
             mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
             stats.records_written == 1U && stats.bytes_written == HAB_PACKET_SIZE &&
             stats.records_durable == 1U &&
             mission_storage_write_packet(&storage, packet, sizeof(packet), 2U) ==
                 MISSION_STORAGE_ERR_INTEGRITY &&
             read_chunk_digest(manifest, 1U, digest) && strcmp(digest, "-") == 0 &&
             mission_storage_test_get_hash_attempt_count() == attempts_before + 1U;
        file = ok ? fopen(path, "rb") : NULL;
        ok = file != NULL && fread(stored, 1U, sizeof(stored), file) == sizeof(stored) &&
             memcmp(stored, packet, sizeof(packet)) == 0;
        if (file != NULL && fclose(file) != 0) ok = 0;
        ok = ok && mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
             read_chunk_digest(manifest, 1U, digest) &&
             is_lowercase_sha256(digest) &&
             mission_storage_test_get_hash_attempt_count() == attempts_before + 2U;
    }
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_manifest_failure_retains_calculated_digest_for_retry(void) {
    char root[TEST_PATH_CAP] = {0};
    char manifest[TEST_PATH_CAP];
    char digest[65];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    mission_storage_stats_t stats;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    uint64_t attempts_before = mission_storage_test_get_hash_attempt_count();
    int ok;
    fill_packet(packet, 19U);
    ok = make_root(root, sizeof(root)) &&
         open_mission(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         write_one(&storage, packet, 1U) &&
         mission_storage_rotate_chunk(&storage) == MISSION_STORAGE_OK &&
         manifest_path(manifest, sizeof(manifest), root);
    if (ok) {
        mission_storage_test_fail_manifest_replace(1U);
        ok = mission_storage_sync(&storage) == MISSION_STORAGE_ERR_MANIFEST &&
             mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
             stats.records_written == 1U && stats.records_durable == 1U &&
             read_chunk_digest(manifest, 1U, digest) && strcmp(digest, "-") == 0 &&
             mission_storage_write_packet(&storage, packet, sizeof(packet), 2U) ==
                 MISSION_STORAGE_ERR_MANIFEST &&
             mission_storage_test_get_hash_attempt_count() == attempts_before + 1U &&
             mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
             read_chunk_digest(manifest, 1U, digest) &&
             is_lowercase_sha256(digest) &&
             mission_storage_test_get_hash_attempt_count() == attempts_before + 1U;
    }
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_modified_recorded_chunk_fails_verification(void) {
    char root[TEST_PATH_CAP] = {0};
    char manifest[TEST_PATH_CAP], path[TEST_PATH_CAP];
    char digest_hex[65];
    uint8_t digest[CHUNK_INTEGRITY_SHA256_SIZE];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    FILE *file;
    size_t i;
    int ok;
    fill_packet(packet, 20U);
    ok = make_root(root, sizeof(root)) &&
         open_mission(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         write_one(&storage, packet, 1U) &&
         mission_storage_rotate_chunk(&storage) == MISSION_STORAGE_OK &&
         mission_storage_sync(&storage) == MISSION_STORAGE_OK &&
         manifest_path(manifest, sizeof(manifest), root) &&
         read_chunk_digest(manifest, 1U, digest_hex) &&
         is_lowercase_sha256(digest_hex) &&
         chunk_path(path, sizeof(path), root, id, 1U);
    for (i = 0U; ok && i < CHUNK_INTEGRITY_SHA256_SIZE; ++i) {
        unsigned int value;
        char pair[3] = {digest_hex[i * 2U], digest_hex[i * 2U + 1U], '\0'};
        ok = sscanf(pair, "%2x", &value) == 1;
        if (ok) digest[i] = (uint8_t)value;
    }
    ok = ok && chunk_integrity_verify_file(path, HAB_PACKET_SIZE, digest) ==
                   CHUNK_INTEGRITY_OK;
    file = ok ? fopen(path, "r+b") : NULL;
    ok = file != NULL;
    if (ok) {
        ok = fseek(file, 333L, SEEK_SET) == 0 &&
             fputc((int)(packet[333] ^ 0xffU), file) != EOF;
    }
    if (file != NULL && fclose(file) != 0) ok = 0;
    ok = ok && chunk_integrity_verify_file(
                   path, HAB_PACKET_SIZE, digest) ==
                   CHUNK_INTEGRITY_ERR_DIGEST_MISMATCH;
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_close_without_chunks_is_clean(void) {
    char root[TEST_PATH_CAP] = {0};
    char manifest[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    mission_storage_stats_t stats;
    uint32_t id = 0U;
    int ok = make_root(root, sizeof(root)) &&
             open_mission(&storage, root, HAB_PACKET_SIZE, &id) ==
                 MISSION_STORAGE_OK &&
             mission_storage_close(&storage) == MISSION_STORAGE_OK &&
             storage.implementation == NULL &&
             manifest_path(manifest, sizeof(manifest), root) &&
             contains(manifest, "mission\tmission_state\tCLEANLY_CLOSED\n") &&
             contains(manifest, "mission\tclean_shutdown\t1\n") &&
             contains(manifest, "mission\trecords_written\t0\n") &&
             contains(manifest, "mission\trecords_durable\t0\n") &&
             mission_storage_get_stats(&storage, &stats) ==
                 MISSION_STORAGE_ERR_NOT_OPEN &&
             mission_storage_close(&storage) == MISSION_STORAGE_ERR_NOT_OPEN &&
             mission_storage_cleanup(&storage) == MISSION_STORAGE_OK &&
             mission_storage_cleanup(&storage) == MISSION_STORAGE_OK;
    cleanup_root(root);
    return ok;
}

static int test_close_finalizes_active_chunk_and_records_digest(void) {
    char root[TEST_PATH_CAP] = {0};
    char manifest[TEST_PATH_CAP];
    char digest[65];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    mission_storage_stats_t stats;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    int ok;
    fill_packet(packet, 21U);
    ok = make_root(root, sizeof(root)) &&
         open_mission(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         write_one(&storage, packet, 1U) &&
         mission_storage_close(&storage) == MISSION_STORAGE_OK &&
         storage.implementation == NULL &&
         manifest_path(manifest, sizeof(manifest), root) &&
         contains(manifest, "mission\tmission_state\tCLEANLY_CLOSED\n") &&
         contains(manifest, "mission\trecords_written\t1\n") &&
         contains(manifest, "mission\trecords_durable\t1\n") &&
         read_chunk_digest(manifest, 1U, digest) &&
         is_lowercase_sha256(digest) && verify_manifest_digest(root, id, 1U);
    if (ok) {
        mission_storage_t reopened = MISSION_STORAGE_INITIALIZER;
        ok = mission_storage_get_stats(&reopened, &stats) ==
             MISSION_STORAGE_ERR_NOT_OPEN;
    }
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_close_finalizes_all_chunks_and_preserves_counts(void) {
    char root[TEST_PATH_CAP] = {0};
    char manifest[TEST_PATH_CAP];
    char digest[65];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    mission_storage_stats_t stats;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    uint64_t chunk;
    int ok;
    fill_packet(packet, 22U);
    ok = make_root(root, sizeof(root)) &&
         open_mission(&storage, root, HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         write_one(&storage, packet, 1U) &&
         write_one(&storage, packet, 2U) &&
         write_one(&storage, packet, 3U) &&
         mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
         stats.records_written == 3U && stats.records_durable == 0U &&
         stats.chunks_created == 3U &&
         mission_storage_close(&storage) == MISSION_STORAGE_OK &&
         manifest_path(manifest, sizeof(manifest), root) &&
         contains(manifest, "mission\tmission_state\tCLEANLY_CLOSED\n") &&
         contains(manifest, "mission\trecords_written\t3\n") &&
         contains(manifest, "mission\trecords_durable\t3\n");
    for (chunk = 1U; ok && chunk <= 3U; ++chunk) {
        ok = read_chunk_digest(manifest, chunk, digest) &&
             is_lowercase_sha256(digest) &&
             verify_manifest_digest(root, id, chunk);
    }
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_close_sync_failure_blocks_writes_and_retries(void) {
    char root[TEST_PATH_CAP] = {0};
    char manifest[TEST_PATH_CAP];
    char digest[65];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    mission_storage_stats_t stats;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    int ok;
    fill_packet(packet, 23U);
    ok = make_root(root, sizeof(root)) &&
         open_mission(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         write_one(&storage, packet, 1U) &&
         manifest_path(manifest, sizeof(manifest), root);
    if (ok) {
        mission_storage_test_fail_sync_on_chunk(1U, 1U);
        ok = mission_storage_close(&storage) == MISSION_STORAGE_ERR_SYNC &&
             storage.implementation != NULL &&
             mission_storage_write_packet(&storage, packet, sizeof(packet), 2U) ==
                 MISSION_STORAGE_ERR_CLOSE &&
             mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
             stats.records_written == 1U && stats.records_durable == 0U &&
             read_chunk_digest(manifest, 1U, digest) && strcmp(digest, "-") == 0 &&
             mission_storage_close(&storage) == MISSION_STORAGE_OK &&
             contains(manifest, "mission\tmission_state\tCLEANLY_CLOSED\n") &&
             verify_manifest_digest(root, id, 1U);
    }
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_close_hash_failure_retries_without_reactivation(void) {
    char root[TEST_PATH_CAP] = {0};
    char manifest[TEST_PATH_CAP];
    char digest[65];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    mission_storage_stats_t stats;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    uint64_t attempts_before = mission_storage_test_get_hash_attempt_count();
    int ok;
    fill_packet(packet, 24U);
    ok = make_root(root, sizeof(root)) &&
         open_mission(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         write_one(&storage, packet, 1U) &&
         manifest_path(manifest, sizeof(manifest), root);
    if (ok) {
        mission_storage_test_fail_hash_on_chunk(1U, 1U);
        ok = mission_storage_close(&storage) == MISSION_STORAGE_ERR_INTEGRITY &&
             storage.implementation != NULL &&
             mission_storage_write_packet(&storage, packet, sizeof(packet), 2U) ==
                 MISSION_STORAGE_ERR_CLOSE &&
             mission_storage_get_stats(&storage, &stats) == MISSION_STORAGE_OK &&
             stats.records_written == 1U && stats.records_durable == 1U &&
             read_chunk_digest(manifest, 1U, digest) && strcmp(digest, "-") == 0 &&
             mission_storage_close(&storage) == MISSION_STORAGE_OK &&
             mission_storage_test_get_hash_attempt_count() == attempts_before + 2U &&
             read_chunk_digest(manifest, 1U, digest) &&
             is_lowercase_sha256(digest) && verify_manifest_digest(root, id, 1U);
    }
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_final_clean_manifest_failure_is_retryable(void) {
    char root[TEST_PATH_CAP] = {0};
    char manifest[TEST_PATH_CAP];
    char digest[65];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    uint64_t attempts_before = mission_storage_test_get_hash_attempt_count();
    int ok;
    fill_packet(packet, 25U);
    ok = make_root(root, sizeof(root)) &&
         open_mission(&storage, root, 4U * HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK &&
         write_one(&storage, packet, 1U) &&
         manifest_path(manifest, sizeof(manifest), root);
    if (ok) {
        mission_storage_test_fail_manifest_replace_after(1U, 1U);
        ok = mission_storage_close(&storage) == MISSION_STORAGE_ERR_MANIFEST &&
             storage.implementation != NULL &&
             contains(manifest, "mission\tmission_state\tIN_PROGRESS\n") &&
             !contains(manifest, "mission\tclean_shutdown\t1\n") &&
             read_chunk_digest(manifest, 1U, digest) &&
             is_lowercase_sha256(digest) &&
             mission_storage_write_packet(&storage, packet, sizeof(packet), 2U) ==
                 MISSION_STORAGE_ERR_CLOSE &&
             mission_storage_test_get_hash_attempt_count() == attempts_before + 1U &&
             mission_storage_close(&storage) == MISSION_STORAGE_OK &&
             contains(manifest, "mission\tmission_state\tCLEANLY_CLOSED\n") &&
             contains(manifest, "mission\tclean_shutdown\t1\n") &&
             mission_storage_test_get_hash_attempt_count() == attempts_before + 1U &&
             verify_manifest_digest(root, id, 1U);
    }
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_close_after_partial_write_remains_recovery_state(void) {
    char root[TEST_PATH_CAP] = {0};
    char manifest[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint8_t packet[HAB_PACKET_SIZE];
    uint32_t id = 0U;
    int ok;
    fill_packet(packet, 26U);
    ok = make_root(root, sizeof(root)) &&
         open_mission(&storage, root, HAB_PACKET_SIZE, &id) ==
             MISSION_STORAGE_OK;
    if (ok) {
        mission_storage_test_set_write_failure_after(137U);
        ok = mission_storage_write_packet(&storage, packet, sizeof(packet), 1U) ==
             MISSION_STORAGE_ERR_WRITE;
        mission_storage_test_set_write_failure_after(SIZE_MAX);
    }
    ok = ok && manifest_path(manifest, sizeof(manifest), root) &&
         mission_storage_close(&storage) == MISSION_STORAGE_ERR_CLOSE &&
         mission_storage_write_packet(&storage, packet, sizeof(packet), 1U) ==
             MISSION_STORAGE_ERR_CLOSE &&
         contains(manifest, "mission\tmission_state\tNEEDS_RECOVERY\n") &&
         !contains(manifest, "mission\tclean_shutdown\t1\n");
    (void)mission_storage_cleanup(&storage);
    cleanup_root(root);
    return ok;
}

static int test_repeated_cleanup_is_safe(void) {
    char root[TEST_PATH_CAP];
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    uint32_t id = 0U;
    int ok = make_root(root, sizeof(root)) &&
             open_mission(&storage, root, HAB_PACKET_SIZE, &id) == MISSION_STORAGE_OK &&
             mission_storage_cleanup(&storage) == MISSION_STORAGE_OK &&
             mission_storage_cleanup(&storage) == MISSION_STORAGE_OK;
    cleanup_root(root);
    return ok;
}

static void report(const char *name, int passed) {
    ++tests_run;
    if (passed) {
        ++tests_passed;
        printf("PASS: %s\n", name);
    } else printf("FAIL: %s\n", name);
}

int main(void) {
    report("initial_manifest_creation", test_initial_manifest_creation());
    report("manifest_has_correct_mission_id", test_manifest_has_correct_mission_id());
    report("manifest_has_packet_and_chunk_configuration",
           test_manifest_has_packet_and_chunk_configuration());
    report("initial_manifest_has_zero_records", test_initial_manifest_has_zero_records());
    report("chunk_creation_and_rotation_metadata", test_chunk_creation_and_rotation_metadata());
    report("pending_status", test_pending_status());
    report("partial_status_after_checkpoint_and_new_write",
           test_partial_status_after_checkpoint_and_new_write());
    report("synced_status_and_durable_count", test_synced_status_and_durable_count());
    report("sync_failure_status_and_retry", test_sync_failure_status_and_retry());
    report("clean_close_finalizes_manifest", test_clean_close_finalizes_manifest());
    report("partial_write_marks_recovery", test_partial_write_marks_recovery());
    report("manifest_replace_failure_preserves_committed_file",
           test_manifest_replace_failure_preserves_committed_file());
    report("leftover_temporary_file_is_ignored", test_leftover_temporary_file_is_ignored());
    report("manifest_failure_does_not_change_packet_bytes",
           test_manifest_failure_does_not_change_packet_bytes());
    report("sequence_metadata_can_be_unknown", test_sequence_metadata_can_be_unknown());
    report("close_failure_does_not_claim_clean_shutdown",
           test_close_failure_does_not_claim_clean_shutdown());
    report("active_chunk_remains_without_digest_after_sync",
           test_active_chunk_remains_without_digest_after_sync());
    report("rotated_chunk_digest_is_recorded_and_verifies",
           test_rotated_chunk_digest_is_recorded_and_verifies());
    report("automatic_rotation_hashes_only_inactive_chunk",
           test_automatic_rotation_hashes_only_inactive_chunk());
    report("previously_synchronized_chunk_hashes_after_rotation",
           test_previously_synchronized_chunk_hashes_after_rotation());
    report("multiple_inactive_chunks_receive_digests",
           test_multiple_inactive_chunks_receive_digests());
    report("sync_failure_prevents_digest_until_retry",
           test_sync_failure_prevents_digest_until_retry());
    report("hash_failure_preserves_data_and_retries",
           test_hash_failure_preserves_data_and_retries());
    report("manifest_failure_retains_calculated_digest_for_retry",
           test_manifest_failure_retains_calculated_digest_for_retry());
    report("modified_recorded_chunk_fails_verification",
           test_modified_recorded_chunk_fails_verification());
    report("close_without_chunks_is_clean", test_close_without_chunks_is_clean());
    report("close_finalizes_active_chunk_and_records_digest",
           test_close_finalizes_active_chunk_and_records_digest());
    report("close_finalizes_all_chunks_and_preserves_counts",
           test_close_finalizes_all_chunks_and_preserves_counts());
    report("close_sync_failure_blocks_writes_and_retries",
           test_close_sync_failure_blocks_writes_and_retries());
    report("close_hash_failure_retries_without_reactivation",
           test_close_hash_failure_retries_without_reactivation());
    report("final_clean_manifest_failure_is_retryable",
           test_final_clean_manifest_failure_is_retryable());
    report("close_after_partial_write_remains_recovery_state",
           test_close_after_partial_write_remains_recovery_state());
    report("repeated_cleanup_is_safe", test_repeated_cleanup_is_safe());
    printf("\nTests run: %u, passed: %u, failed: %u\n",
           tests_run, tests_passed, tests_run - tests_passed);
    return tests_run == tests_passed ? 0 : 1;
}
