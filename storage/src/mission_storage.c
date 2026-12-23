#include "mission_storage.h"
#include "mission_id_allocator.h"
#include "chunk_integrity.h"

#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <io.h>
#include <process.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#define MISSION_MANIFEST_NAME "mission_manifest.tsv"
#define MISSION_MANIFEST_VERSION 1U

typedef struct {
    uint64_t first_receive_sequence;
    uint64_t last_receive_sequence;
    uint64_t record_count;
    uint64_t bytes_written;
    uint64_t durable_record_count;
    uint8_t sha256[CHUNK_INTEGRITY_SHA256_SIZE];
    int digest_state;
    int sequence_metadata_known;
    int sync_error;
    int handle_open;
#ifdef _WIN32
    HANDLE file;
#else
    int file;
#endif
} mission_chunk_metadata_t;

typedef struct {
    char *root_directory;
    char *mission_directory;
    uint32_t mission_id;
    uint64_t chunk_size_bytes;
    uint32_t sync_interval_ms;
    mission_storage_stats_t stats;
    mission_chunk_metadata_t *chunks;
    size_t chunk_capacity;
    size_t chunk_count;
    uint64_t current_chunk_bytes;
    int chunk_active;
    int failed;
    int manifest_dirty;
    int integrity_retry_pending;
    int finalizing;
    int clean_shutdown;
    int mission_state;
    uint64_t manifest_temp_counter;
} mission_storage_impl_t;

enum {
    MISSION_STATE_IN_PROGRESS = 0,
    MISSION_STATE_NEEDS_RECOVERY,
    MISSION_STATE_CLEANLY_CLOSED
};

enum {
    CHUNK_DIGEST_NOT_CALCULATED = 0,
    CHUNK_DIGEST_CALCULATED_PENDING_MANIFEST,
    CHUNK_DIGEST_RECORDED
};

#ifdef MISSION_STORAGE_TESTING
static size_t test_write_failure_after = SIZE_MAX;
static uint64_t test_sync_failure_chunk;
static unsigned int test_sync_failures_remaining;
static unsigned int test_manifest_replace_failures;
static unsigned int test_manifest_replace_skip_count;
static uint64_t test_hash_failure_chunk;
static unsigned int test_hash_failures_remaining;
static uint64_t test_hash_attempt_count;

void mission_storage_test_set_write_failure_after(size_t bytes) {
    test_write_failure_after = bytes;
}

void mission_storage_test_fail_sync_on_chunk(uint64_t chunk_number,
                                             unsigned int failures) {
    test_sync_failure_chunk = chunk_number;
    test_sync_failures_remaining = failures;
}

void mission_storage_test_fail_manifest_replace(unsigned int failures) {
    test_manifest_replace_skip_count = 0U;
    test_manifest_replace_failures = failures;
}

void mission_storage_test_fail_manifest_replace_after(
    unsigned int successful_replacements, unsigned int failures) {
    test_manifest_replace_skip_count = successful_replacements;
    test_manifest_replace_failures = failures;
}

void mission_storage_test_fail_hash_on_chunk(uint64_t chunk_number,
                                             unsigned int failures) {
    test_hash_failure_chunk = chunk_number;
    test_hash_failures_remaining = failures;
}

uint64_t mission_storage_test_get_hash_attempt_count(void) {
    return test_hash_attempt_count;
}

int mission_storage_test_get_chunk_metadata(const mission_storage_t *storage,
                                            uint64_t chunk_number,
                                            uint64_t *first_sequence,
                                            uint64_t *last_sequence,
                                            uint64_t *record_count) {
    const mission_storage_impl_t *implementation;
    const mission_chunk_metadata_t *chunk;
    if (storage == NULL || first_sequence == NULL || last_sequence == NULL ||
        record_count == NULL || chunk_number == 0U) {
        return 0;
    }
    implementation = (const mission_storage_impl_t *)storage->implementation;
    if (implementation == NULL || chunk_number > (uint64_t)implementation->chunk_count) {
        return 0;
    }
    chunk = &implementation->chunks[(size_t)(chunk_number - 1U)];
    *first_sequence = chunk->first_receive_sequence;
    *last_sequence = chunk->last_receive_sequence;
    *record_count = chunk->record_count;
    return 1;
}
#endif

static int root_is_directory(const char *path) {
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0U;
#else
    struct stat status;
    return stat(path, &status) == 0 && S_ISDIR(status.st_mode);
#endif
}

static int make_mission_path(char *out, size_t capacity,
                             const char *root, uint32_t mission_id) {
    const size_t root_length = strlen(root);
    int needs_separator;
    int written;

#ifdef _WIN32
    needs_separator = root_length > 0U && root[root_length - 1U] != '\\' &&
                      root[root_length - 1U] != '/';
    written = snprintf(out, capacity, "%s%smission_%06" PRIu32, root,
                       needs_separator ? "\\" : "", mission_id);
#else
    needs_separator = root_length > 0U && root[root_length - 1U] != '/';
    written = snprintf(out, capacity, "%s%smission_%06" PRIu32, root,
                       needs_separator ? "/" : "", mission_id);
#endif
    return written >= 0 && (size_t)written < capacity;
}

static int create_mission_directory(const char *path) {
#ifdef _WIN32
    if (CreateDirectoryA(path, NULL) != 0) {
        return MISSION_STORAGE_OK;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS ||
        GetLastError() == ERROR_FILE_EXISTS) {
        return MISSION_STORAGE_ERR_MISSION_EXISTS;
    }
    return MISSION_STORAGE_ERR_DIRECTORY;
#else
    if (mkdir(path, (mode_t)0750) == 0) {
        return MISSION_STORAGE_OK;
    }
    return errno == EEXIST ? MISSION_STORAGE_ERR_MISSION_EXISTS
                           : MISSION_STORAGE_ERR_DIRECTORY;
#endif
}

static int close_chunk_handle(mission_chunk_metadata_t *chunk) {
#ifdef _WIN32
    if (!chunk->handle_open) {
        return 1;
    }
    if (!CloseHandle(chunk->file)) {
        return 0;
    }
    chunk->file = INVALID_HANDLE_VALUE;
#else
    if (!chunk->handle_open) {
        return 1;
    }
    if (close(chunk->file) != 0) {
        return 0;
    }
    chunk->file = -1;
#endif
    chunk->handle_open = 0;
    return 1;
}

static int ensure_chunk_metadata_capacity(mission_storage_impl_t *implementation) {
    size_t new_capacity;
    mission_chunk_metadata_t *new_chunks;

    if (implementation->chunk_count < implementation->chunk_capacity) {
        return 1;
    }
    if (implementation->chunk_capacity == 0U) {
        new_capacity = 4U;
    } else {
        if (implementation->chunk_capacity > SIZE_MAX / 2U) {
            return 0;
        }
        new_capacity = implementation->chunk_capacity * 2U;
    }
    if (new_capacity > SIZE_MAX / sizeof(*implementation->chunks)) {
        return 0;
    }
    new_chunks = (mission_chunk_metadata_t *)realloc(
        implementation->chunks, new_capacity * sizeof(*implementation->chunks));
    if (new_chunks == NULL) {
        return 0;
    }
    implementation->chunks = new_chunks;
    implementation->chunk_capacity = new_capacity;
    return 1;
}

static const char *mission_state_name(int state) {
    switch (state) {
        case MISSION_STATE_CLEANLY_CLOSED: return "CLEANLY_CLOSED";
        case MISSION_STATE_NEEDS_RECOVERY: return "NEEDS_RECOVERY";
        default: return "IN_PROGRESS";
    }
}

static int manifest_failure(mission_storage_impl_t *implementation) {
    implementation->manifest_dirty = 1;
    implementation->stats.storage_errors++;
    return 0;
}

static int append_manifest_text(char *text, size_t capacity, size_t *used,
                                const char *format, ...) {
    va_list args;
    int count;
    if (*used >= capacity) return 0;
    va_start(args, format);
    count = vsnprintf(text + *used, capacity - *used, format, args);
    va_end(args);
    if (count < 0 || (size_t)count >= capacity - *used) return 0;
    *used += (size_t)count;
    return 1;
}

static int make_manifest_path(const mission_storage_impl_t *implementation,
                              char *path, size_t capacity,
                              const char *leaf) {
    int count;
#ifdef _WIN32
    count = snprintf(path, capacity, "%s\\%s",
                     implementation->mission_directory, leaf);
#else
    count = snprintf(path, capacity, "%s/%s",
                     implementation->mission_directory, leaf);
#endif
    return count >= 0 && (size_t)count < capacity;
}

static void digest_to_lower_hex(
    const uint8_t digest[CHUNK_INTEGRITY_SHA256_SIZE], char output[65]) {
    static const char digits[] = "0123456789abcdef";
    size_t i;
    for (i = 0U; i < CHUNK_INTEGRITY_SHA256_SIZE; ++i) {
        output[i * 2U] = digits[(digest[i] >> 4) & 0x0fU];
        output[i * 2U + 1U] = digits[digest[i] & 0x0fU];
    }
    output[64] = '\0';
}

static int make_chunk_path(const mission_storage_impl_t *implementation,
                           uint64_t chunk_number, char *path,
                           size_t capacity) {
    char leaf[96];
    int written = snprintf(leaf, sizeof(leaf),
                           "mission_%06" PRIu32 "_chunk_%06" PRIu64 ".bin",
                           implementation->mission_id, chunk_number);
    return written >= 0 && (size_t)written < sizeof(leaf) &&
           make_manifest_path(implementation, path, capacity, leaf);
}

static int manifest_replace(mission_storage_impl_t *implementation) {
    size_t capacity;
    size_t used = 0U;
    size_t i;
    char *contents;
    char destination[4096];
    char temporary_leaf[128];
    char temporary_path[4096];
    int written;
    int ok = 1;

#ifdef MISSION_STORAGE_TESTING
    if (test_manifest_replace_skip_count > 0U) {
        --test_manifest_replace_skip_count;
    } else if (test_manifest_replace_failures > 0U) {
        --test_manifest_replace_failures;
        implementation->manifest_dirty = 1;
        implementation->stats.storage_errors++;
        return 0;
    }
#endif
    if (implementation->chunk_count > (SIZE_MAX - 1024U) / 384U)
        return manifest_failure(implementation);
    capacity = 1024U + implementation->chunk_count * 384U;
    contents = (char *)malloc(capacity);
    if (contents == NULL ||
        !make_manifest_path(implementation, destination, sizeof(destination),
                            MISSION_MANIFEST_NAME)) {
        free(contents);
        return manifest_failure(implementation);
    }
    ok = append_manifest_text(contents, capacity, &used,
        "HAB_MISSION_MANIFEST\t%u\n"
        "mission\tmission_id\t%06" PRIu32 "\n"
        "mission\tmission_state\t%s\n"
        "mission\tpacket_size_bytes\t%u\n"
        "mission\tchunk_size_limit_bytes\t%" PRIu64 "\n"
        "mission\tsync_interval_ms\t%" PRIu32 "\n"
        "mission\trecords_written\t%" PRIu64 "\n"
        "mission\trecords_durable\t%" PRIu64 "\n"
        "mission\tchunks_created\t%" PRIu64 "\n"
        "mission\tclean_shutdown\t%d\n"
        "chunk\tchunk_number\tfilename\tfirst_receive_sequence\t"
        "last_receive_sequence\trecord_count\tactual_file_size_bytes\t"
        "durable_record_count\tsync_status\tsequence_metadata_status\tsha256\n",
        MISSION_MANIFEST_VERSION, implementation->mission_id,
        mission_state_name(implementation->mission_state), HAB_PACKET_SIZE,
        implementation->chunk_size_bytes, implementation->sync_interval_ms,
        implementation->stats.records_written,
        implementation->stats.records_durable,
        implementation->stats.chunks_created, implementation->clean_shutdown);
    for (i = 0U; ok && i < implementation->chunk_count; ++i) {
        const mission_chunk_metadata_t *chunk = &implementation->chunks[i];
        char filename[96];
        char digest_hex[65];
        const char *digest_field = "-";
        const uint64_t number = (uint64_t)i + 1U;
        const char *sync_status;
        if (chunk->sync_error) sync_status = "ERROR";
        else if (chunk->durable_record_count == 0U) sync_status = "PENDING";
        else if (chunk->durable_record_count < chunk->record_count) sync_status = "PARTIAL";
        else sync_status = "SYNCED";
        if (chunk->digest_state != CHUNK_DIGEST_NOT_CALCULATED) {
            digest_to_lower_hex(chunk->sha256, digest_hex);
            digest_field = digest_hex;
        }
        written = snprintf(filename, sizeof(filename),
                           "mission_%06" PRIu32 "_chunk_%06" PRIu64 ".bin",
                           implementation->mission_id, number);
        if (written < 0 || (size_t)written >= sizeof(filename)) {
            ok = 0;
            break;
        }
        ok = append_manifest_text(contents, capacity, &used,
            "chunk\t%" PRIu64 "\t%s\t%" PRIu64 "\t%" PRIu64
            "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%s\t%s\t%s\n",
            number, filename, chunk->record_count == 0U ? 0U : chunk->first_receive_sequence,
            chunk->record_count == 0U ? 0U : chunk->last_receive_sequence,
            chunk->record_count, chunk->bytes_written, chunk->durable_record_count,
            sync_status, chunk->sequence_metadata_known ? "KNOWN" : "UNKNOWN",
            digest_field);
    }
    if (!ok) {
        free(contents);
        return manifest_failure(implementation);
    }

    ++implementation->manifest_temp_counter;
#ifdef _WIN32
    written = snprintf(temporary_leaf, sizeof(temporary_leaf),
        "mission_manifest.tsv.tmp.%lu.%" PRIu64,
        (unsigned long)_getpid(), implementation->manifest_temp_counter);
#else
    written = snprintf(temporary_leaf, sizeof(temporary_leaf),
        "mission_manifest.tsv.tmp.%lu.%" PRIu64,
        (unsigned long)getpid(), implementation->manifest_temp_counter);
#endif
    if (written < 0 || (size_t)written >= sizeof(temporary_leaf) ||
        !make_manifest_path(implementation, temporary_path,
                            sizeof(temporary_path), temporary_leaf)) {
        free(contents);
        return manifest_failure(implementation);
    }
#ifdef _WIN32
    {
        HANDLE file = CreateFileA(temporary_path, GENERIC_WRITE, 0, NULL,
                                  CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        size_t offset = 0U;
        if (file == INVALID_HANDLE_VALUE) ok = 0;
        while (ok && offset < used) {
            DWORD amount = 0U;
            DWORD request = (DWORD)((used - offset) > (size_t)MAXDWORD
                                        ? MAXDWORD : (used - offset));
            if (!WriteFile(file, contents + offset, request, &amount, NULL) || amount == 0U) {
                ok = 0;
            } else offset += (size_t)amount;
        }
        if (ok && !FlushFileBuffers(file)) ok = 0;
        if (file != INVALID_HANDLE_VALUE && !CloseHandle(file)) ok = 0;
        if (ok && !MoveFileExA(temporary_path, destination,
                               MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) ok = 0;
    }
#else
    {
        int file = open(temporary_path, O_WRONLY | O_CREAT | O_EXCL,
                        (mode_t)0640);
        size_t offset = 0U;
        if (file < 0) ok = 0;
        while (ok && offset < used) {
            const ssize_t amount = write(file, contents + offset, used - offset);
            if (amount < 0 && errno == EINTR) continue;
            if (amount <= 0) ok = 0;
            else offset += (size_t)amount;
        }
        if (ok && fsync(file) != 0) ok = 0;
        if (file >= 0 && close(file) != 0) ok = 0;
        if (ok && rename(temporary_path, destination) != 0) ok = 0;
        if (ok) {
            int directory = open(implementation->mission_directory, O_RDONLY);
            if (directory < 0 || fsync(directory) != 0) ok = 0;
            if (directory >= 0 && close(directory) != 0) ok = 0;
        }
    }
#endif
    free(contents);
    if (ok) {
        for (i = 0U; i < implementation->chunk_count; ++i) {
            if (implementation->chunks[i].digest_state ==
                CHUNK_DIGEST_CALCULATED_PENDING_MANIFEST) {
                implementation->chunks[i].digest_state = CHUNK_DIGEST_RECORDED;
            }
        }
        implementation->manifest_dirty = 0;
        return 1;
    }
    return manifest_failure(implementation);
}

static int open_next_chunk(mission_storage_impl_t *implementation) {
    char chunk_name[96];
    char *chunk_path;
    size_t path_capacity;
    int written;
    mission_chunk_metadata_t *chunk;

    if (implementation->stats.chunks_created == UINT64_MAX ||
        !ensure_chunk_metadata_capacity(implementation)) {
        implementation->failed = 1;
        implementation->stats.storage_errors++;
        return MISSION_STORAGE_ERR_OPEN_CHUNK;
    }
    written = snprintf(chunk_name, sizeof(chunk_name),
                       "mission_%06" PRIu32 "_chunk_%06" PRIu64 ".bin",
                       implementation->mission_id,
                       implementation->stats.chunks_created + 1U);
    if (written < 0 || (size_t)written >= sizeof(chunk_name) ||
        strlen(implementation->mission_directory) > SIZE_MAX - sizeof(chunk_name) - 2U) {
        implementation->failed = 1;
        implementation->stats.storage_errors++;
        return MISSION_STORAGE_ERR_OPEN_CHUNK;
    }
    path_capacity = strlen(implementation->mission_directory) + sizeof(chunk_name) + 2U;
    chunk_path = (char *)malloc(path_capacity);
    if (chunk_path == NULL) {
        implementation->failed = 1;
        implementation->stats.storage_errors++;
        return MISSION_STORAGE_ERR_OPEN_CHUNK;
    }
#ifdef _WIN32
    written = snprintf(chunk_path, path_capacity, "%s\\%s",
                       implementation->mission_directory, chunk_name);
#else
    written = snprintf(chunk_path, path_capacity, "%s/%s",
                       implementation->mission_directory, chunk_name);
#endif
    if (written < 0 || (size_t)written >= path_capacity) {
        free(chunk_path);
        implementation->failed = 1;
        implementation->stats.storage_errors++;
        return MISSION_STORAGE_ERR_OPEN_CHUNK;
    }
    chunk = &implementation->chunks[implementation->chunk_count];
    memset(chunk, 0, sizeof(*chunk));
#ifdef _WIN32
    chunk->file = CreateFileA(chunk_path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                              CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (chunk->file == INVALID_HANDLE_VALUE) {
        free(chunk_path);
        implementation->failed = 1;
        implementation->stats.storage_errors++;
        return MISSION_STORAGE_ERR_OPEN_CHUNK;
    }
#else
    chunk->file = open(chunk_path, O_WRONLY | O_CREAT | O_EXCL, (mode_t)0640);
    if (chunk->file < 0) {
        free(chunk_path);
        implementation->failed = 1;
        implementation->stats.storage_errors++;
        return MISSION_STORAGE_ERR_OPEN_CHUNK;
    }
#endif
    free(chunk_path);
    chunk->handle_open = 1;
    chunk->sequence_metadata_known = 1;
    implementation->chunk_count++;
    implementation->stats.chunks_created++;
    implementation->current_chunk_bytes = 0U;
    implementation->chunk_active = 1;
    if (!manifest_replace(implementation)) {
        return MISSION_STORAGE_ERR_MANIFEST;
    }
    return MISSION_STORAGE_OK;
}

static chunk_integrity_status_t calculate_chunk_digest(
    mission_storage_impl_t *implementation, size_t index) {
    mission_chunk_metadata_t *chunk = &implementation->chunks[index];
    uint64_t expected_size;
    char path[4096];

    if (chunk->record_count > UINT64_MAX / (uint64_t)HAB_PACKET_SIZE) {
        return CHUNK_INTEGRITY_ERR_FILE_SIZE_MISMATCH;
    }
    expected_size = chunk->record_count * (uint64_t)HAB_PACKET_SIZE;
    if (chunk->bytes_written != expected_size ||
        expected_size % (uint64_t)HAB_PACKET_SIZE != 0U ||
        !make_chunk_path(implementation, (uint64_t)index + 1U,
                         path, sizeof(path))) {
        return CHUNK_INTEGRITY_ERR_NOT_PACKET_ALIGNED;
    }
#ifdef MISSION_STORAGE_TESTING
    ++test_hash_attempt_count;
    if (test_hash_failures_remaining > 0U &&
        test_hash_failure_chunk == (uint64_t)index + 1U) {
        --test_hash_failures_remaining;
        return CHUNK_INTEGRITY_ERR_FILE_READ;
    }
#endif
    return chunk_integrity_sha256_file(path, expected_size, chunk->sha256);
}

static void refresh_integrity_retry_state(
    mission_storage_impl_t *implementation) {
    size_t i;
    implementation->integrity_retry_pending = 0;
    for (i = 0U; i < implementation->chunk_count; ++i) {
        const mission_chunk_metadata_t *chunk = &implementation->chunks[i];
        const int chunk_is_active = implementation->chunk_active &&
                                    i + 1U == implementation->chunk_count;
        if (!chunk_is_active && !chunk->sync_error &&
            chunk->durable_record_count == chunk->record_count &&
            chunk->digest_state != CHUNK_DIGEST_RECORDED) {
            implementation->integrity_retry_pending = 1;
            return;
        }
    }
}

static int write_packet_bytes(mission_storage_impl_t *implementation,
                              const uint8_t *packet) {
    mission_chunk_metadata_t *chunk =
        &implementation->chunks[implementation->chunk_count - 1U];
    size_t offset = 0U;
    while (offset < (size_t)HAB_PACKET_SIZE) {
        size_t request = (size_t)HAB_PACKET_SIZE - offset;
#ifdef MISSION_STORAGE_TESTING
        if (offset >= test_write_failure_after) {
            chunk->bytes_written += (uint64_t)offset;
            return 0;
        }
        if (request > test_write_failure_after - offset) {
            request = test_write_failure_after - offset;
            if (request == 0U) {
                chunk->bytes_written += (uint64_t)offset;
                return 0;
            }
        }
#endif
#ifdef _WIN32
        {
            DWORD written = 0U;
            if (!WriteFile(chunk->file, packet + offset,
                           (DWORD)request, &written, NULL) || written == 0U) {
                chunk->bytes_written += (uint64_t)offset;
                return 0;
            }
            offset += (size_t)written;
        }
#else
        {
            const ssize_t written = write(chunk->file,
                                          packet + offset, request);
            if (written < 0 && errno == EINTR) {
                continue;
            }
            if (written <= 0) {
                chunk->bytes_written += (uint64_t)offset;
                return 0;
            }
            offset += (size_t)written;
        }
#endif
    }
    return 1;
}

static void free_implementation(mission_storage_impl_t *implementation) {
    if (implementation != NULL) {
        free(implementation->chunks);
        free(implementation->mission_directory);
        free(implementation->root_directory);
        free(implementation);
    }
}

#ifdef MISSION_STORAGE_TESTING
void mission_storage_test_mark_sequence_unknown(mission_storage_t *storage,
                                                uint64_t chunk_number) {
    mission_storage_impl_t *implementation;
    if (storage == NULL || chunk_number == 0U) return;
    implementation = (mission_storage_impl_t *)storage->implementation;
    if (implementation != NULL &&
        chunk_number <= (uint64_t)implementation->chunk_count) {
        implementation->chunks[(size_t)(chunk_number - 1U)].sequence_metadata_known = 0;
    }
}
#endif

int mission_storage_open(mission_storage_t *storage,
                         const mission_storage_config_t *config,
                         uint32_t *mission_id_out) {
    mission_storage_impl_t *implementation;
    size_t root_length;
    size_t mission_path_capacity;
    uint32_t mission_id = 0U;
    int result;

    if (storage == NULL || config == NULL || mission_id_out == NULL) {
        return MISSION_STORAGE_ERR_NULL_POINTER;
    }
    if (storage->implementation != NULL) {
        return MISSION_STORAGE_ERR_ALREADY_OPEN;
    }
    if (config->root_directory == NULL || config->root_directory[0] == '\0' ||
        config->chunk_size_bytes < (uint64_t)HAB_PACKET_SIZE) {
        return MISSION_STORAGE_ERR_INVALID_CONFIG;
    }
    if (!root_is_directory(config->root_directory)) {
        return MISSION_STORAGE_ERR_DIRECTORY;
    }

    root_length = strlen(config->root_directory);
    if (root_length > SIZE_MAX - 32U) {
        return MISSION_STORAGE_ERR_INVALID_CONFIG;
    }
    mission_path_capacity = root_length + 32U;

    implementation = (mission_storage_impl_t *)calloc(1U, sizeof(*implementation));
    if (implementation == NULL) {
        return MISSION_STORAGE_ERR_INTERNAL;
    }
    implementation->root_directory = (char *)malloc(root_length + 1U);
    implementation->mission_directory = (char *)malloc(mission_path_capacity);
    if (implementation->root_directory == NULL ||
        implementation->mission_directory == NULL) {
        free_implementation(implementation);
        return MISSION_STORAGE_ERR_INTERNAL;
    }
    memcpy(implementation->root_directory, config->root_directory, root_length + 1U);
    implementation->chunk_size_bytes = config->chunk_size_bytes;
    implementation->sync_interval_ms = config->sync_interval_ms;

    result = mission_id_allocator_reserve(implementation->root_directory,
                                          &mission_id);
    if (result != MISSION_ID_ALLOCATOR_OK) {
        free_implementation(implementation);
        return result == MISSION_ID_ALLOCATOR_ERR_ID_EXHAUSTED
                   ? MISSION_STORAGE_ERR_ID_EXHAUSTED
                   : MISSION_STORAGE_ERR_DIRECTORY;
    }
    if (!make_mission_path(implementation->mission_directory,
                           mission_path_capacity,
                           implementation->root_directory, mission_id)) {
        /* The ID remains reserved; it must never be rolled back or reused. */
        free_implementation(implementation);
        return MISSION_STORAGE_ERR_INVALID_CONFIG;
    }
    result = create_mission_directory(implementation->mission_directory);
    if (result != MISSION_STORAGE_OK) {
        /* The allocator reservation is persistent even if mkdir fails. */
        free_implementation(implementation);
        return result;
    }

    implementation->mission_id = mission_id;
    implementation->mission_state = MISSION_STATE_IN_PROGRESS;
    implementation->clean_shutdown = 0;
    storage->implementation = implementation;
    if (!manifest_replace(implementation)) {
        *mission_id_out = mission_id;
        return MISSION_STORAGE_ERR_MANIFEST;
    }
    *mission_id_out = mission_id;
    return MISSION_STORAGE_OK;
}

int mission_storage_cleanup(mission_storage_t *storage) {
    mission_storage_impl_t *implementation;
    size_t i;
    int close_ok = 1;

    if (storage == NULL) {
        return MISSION_STORAGE_ERR_NULL_POINTER;
    }
    implementation = (mission_storage_impl_t *)storage->implementation;
    if (implementation == NULL) {
        return MISSION_STORAGE_OK;
    }
    for (i = 0U; i < implementation->chunk_count; ++i) {
        if (!close_chunk_handle(&implementation->chunks[i])) {
            implementation->stats.storage_errors++;
            close_ok = 0;
        }
    }
    free_implementation(implementation);
    storage->implementation = NULL;
    return close_ok ? MISSION_STORAGE_OK : MISSION_STORAGE_ERR_CLOSE;
}

int mission_storage_write_packet(mission_storage_t *storage,
                                 const uint8_t *packet,
                                 size_t packet_length,
                                 uint64_t receive_sequence) {
    mission_storage_impl_t *implementation;
    uint64_t max_records_per_chunk;
    mission_chunk_metadata_t *chunk;
    int result;

    if (storage == NULL || packet == NULL) {
        return MISSION_STORAGE_ERR_NULL_POINTER;
    }
    implementation = (mission_storage_impl_t *)storage->implementation;
    if (implementation == NULL) {
        return MISSION_STORAGE_ERR_NOT_OPEN;
    }
    if (implementation->finalizing) {
        return MISSION_STORAGE_ERR_CLOSE;
    }
    if (packet_length != (size_t)HAB_PACKET_SIZE) {
        return MISSION_STORAGE_ERR_INVALID_CONFIG;
    }
    if (implementation->failed) {
        return MISSION_STORAGE_ERR_WRITE;
    }
    if (implementation->manifest_dirty) {
        return MISSION_STORAGE_ERR_MANIFEST;
    }
    if (implementation->integrity_retry_pending) {
        return MISSION_STORAGE_ERR_INTEGRITY;
    }
    if (implementation->stats.records_written > 0U) {
        const mission_chunk_metadata_t *last_chunk =
            &implementation->chunks[implementation->chunk_count - 1U];
        if (last_chunk->last_receive_sequence == UINT64_MAX ||
            receive_sequence != last_chunk->last_receive_sequence + 1U) {
            return MISSION_STORAGE_ERR_INVALID_CONFIG;
        }
    }
    if (implementation->stats.bytes_written >
        UINT64_MAX - (uint64_t)HAB_PACKET_SIZE) {
        implementation->failed = 1;
        implementation->stats.storage_errors++;
        return MISSION_STORAGE_ERR_INTERNAL;
    }

    max_records_per_chunk = implementation->chunk_size_bytes /
                            (uint64_t)HAB_PACKET_SIZE;
    if (implementation->chunk_active &&
        implementation->chunks[implementation->chunk_count - 1U].record_count >=
            max_records_per_chunk) {
        result = mission_storage_rotate_chunk(storage);
        if (result != MISSION_STORAGE_OK) {
            return result;
        }
    }
    if (!implementation->chunk_active) {
        result = open_next_chunk(implementation);
        if (result != MISSION_STORAGE_OK) {
            return result;
        }
    }

    if (!write_packet_bytes(implementation, packet)) {
        implementation->failed = 1;
        implementation->mission_state = MISSION_STATE_NEEDS_RECOVERY;
        implementation->clean_shutdown = 0;
        implementation->stats.storage_errors++;
        (void)manifest_replace(implementation);
        return MISSION_STORAGE_ERR_WRITE;
    }

    chunk = &implementation->chunks[implementation->chunk_count - 1U];
    if (chunk->record_count == 0U) {
        chunk->first_receive_sequence = receive_sequence;
    }
    chunk->last_receive_sequence = receive_sequence;
    chunk->record_count++;
    chunk->bytes_written += (uint64_t)HAB_PACKET_SIZE;
    implementation->current_chunk_bytes += (uint64_t)HAB_PACKET_SIZE;
    implementation->stats.records_written++;
    implementation->stats.bytes_written += (uint64_t)HAB_PACKET_SIZE;
    chunk->sync_error = 0;
    /*
     * Checkpoint the first complete record in a chunk so its sequence range,
     * record count, file size, and mission totals are represented. Later
     * records are checkpointed by rotation, synchronization, or close.
     */
    if (chunk->record_count == 1U && !manifest_replace(implementation)) {
        /*
         * The raw packet and counters are already committed to this process's
         * state. Keep the bytes and counters; manifest_replace marks metadata
         * dirty, so later packet writes remain blocked until it is repaired.
         */
        return MISSION_STORAGE_ERR_MANIFEST;
    }
    /* Durable count intentionally remains unchanged until explicit sync exists. */
    return MISSION_STORAGE_OK;
}

int mission_storage_rotate_chunk(mission_storage_t *storage) {
    mission_storage_impl_t *implementation;

    if (storage == NULL) {
        return MISSION_STORAGE_ERR_NULL_POINTER;
    }
    implementation = (mission_storage_impl_t *)storage->implementation;
    if (implementation == NULL) {
        return MISSION_STORAGE_ERR_NOT_OPEN;
    }
    if (implementation->finalizing) {
        return MISSION_STORAGE_ERR_CLOSE;
    }
    if (implementation->failed) {
        return MISSION_STORAGE_ERR_ROTATE;
    }
    if (!implementation->chunk_active) {
        return MISSION_STORAGE_OK;
    }
    if (implementation->manifest_dirty) {
        return MISSION_STORAGE_ERR_MANIFEST;
    }
    if (implementation->integrity_retry_pending) {
        return MISSION_STORAGE_ERR_INTEGRITY;
    }
    /* Keep this handle open so a later explicit sync can reach the rotated file. */
    implementation->chunk_active = 0;
    implementation->current_chunk_bytes = 0U;
    if (!manifest_replace(implementation)) {
        return MISSION_STORAGE_ERR_MANIFEST;
    }
    return MISSION_STORAGE_OK;
}

int mission_storage_get_stats(const mission_storage_t *storage,
                              mission_storage_stats_t *stats) {
    const mission_storage_impl_t *implementation;

    if (storage == NULL || stats == NULL) {
        return MISSION_STORAGE_ERR_NULL_POINTER;
    }
    implementation = (const mission_storage_impl_t *)storage->implementation;
    if (implementation == NULL) {
        return MISSION_STORAGE_ERR_NOT_OPEN;
    }
    *stats = implementation->stats;
    return MISSION_STORAGE_OK;
}

int mission_storage_sync(mission_storage_t *storage) {
    mission_storage_impl_t *implementation;
    uint64_t durable_prefix = 0U;
    size_t i;

    if (storage == NULL) {
        return MISSION_STORAGE_ERR_NULL_POINTER;
    }
    implementation = (mission_storage_impl_t *)storage->implementation;
    if (implementation == NULL) {
        return MISSION_STORAGE_ERR_NOT_OPEN;
    }

    for (i = 0U; i < implementation->chunk_count; ++i) {
        mission_chunk_metadata_t *chunk = &implementation->chunks[i];
        const int chunk_is_active = implementation->chunk_active &&
                                    i + 1U == implementation->chunk_count;
#ifdef MISSION_STORAGE_TESTING
        const uint64_t chunk_number = (uint64_t)i + 1U;
#endif

        if (chunk->durable_record_count < chunk->record_count) {
            int sync_ok;
#ifdef MISSION_STORAGE_TESTING
            if (test_sync_failures_remaining > 0U &&
                test_sync_failure_chunk == chunk_number) {
                --test_sync_failures_remaining;
                sync_ok = 0;
            } else
#endif
            {
                if (!chunk->handle_open) {
                    sync_ok = 0;
                } else {
#ifdef _WIN32
                    sync_ok = FlushFileBuffers(chunk->file) != 0;
#else
                    sync_ok = fsync(chunk->file) == 0;
#endif
                }
            }
            if (!sync_ok) {
                chunk->sync_error = 1;
                implementation->stats.storage_errors++;
                implementation->stats.records_durable = durable_prefix;
                (void)manifest_replace(implementation);
                return MISSION_STORAGE_ERR_SYNC;
            }
            chunk->durable_record_count = chunk->record_count;
            chunk->sync_error = 0;
        }

        if (durable_prefix > UINT64_MAX - chunk->durable_record_count) {
            implementation->stats.storage_errors++;
            implementation->stats.records_durable = durable_prefix;
            (void)manifest_replace(implementation);
            return MISSION_STORAGE_ERR_SYNC;
        }
        durable_prefix += chunk->durable_record_count;

        if (!chunk_is_active) {
            if (!close_chunk_handle(chunk)) {
                implementation->stats.storage_errors++;
                implementation->stats.records_durable = durable_prefix;
                (void)manifest_replace(implementation);
                return MISSION_STORAGE_ERR_SYNC;
            }
            if (chunk->digest_state == CHUNK_DIGEST_NOT_CALCULATED) {
                const chunk_integrity_status_t hash_result =
                    calculate_chunk_digest(implementation, i);
                if (hash_result != CHUNK_INTEGRITY_OK) {
                    implementation->stats.records_durable = durable_prefix;
                    implementation->integrity_retry_pending = 1;
                    if (!manifest_replace(implementation)) {
                        return MISSION_STORAGE_ERR_MANIFEST;
                    }
                    refresh_integrity_retry_state(implementation);
                    return MISSION_STORAGE_ERR_INTEGRITY;
                }
                chunk->digest_state = CHUNK_DIGEST_CALCULATED_PENDING_MANIFEST;
            }
        }
    }
    implementation->stats.records_durable = durable_prefix;
    if (!manifest_replace(implementation)) {
        return MISSION_STORAGE_ERR_MANIFEST;
    }
    refresh_integrity_retry_state(implementation);
    return MISSION_STORAGE_OK;
}

int mission_storage_close(mission_storage_t *storage) {
    mission_storage_impl_t *implementation;
    size_t i;
    int result;

    if (storage == NULL) return MISSION_STORAGE_ERR_NULL_POINTER;
    implementation = (mission_storage_impl_t *)storage->implementation;
    if (implementation == NULL) return MISSION_STORAGE_ERR_NOT_OPEN;
    implementation->finalizing = 1;
    if (implementation->failed) {
        implementation->mission_state = MISSION_STATE_NEEDS_RECOVERY;
        implementation->clean_shutdown = 0;
        (void)manifest_replace(implementation);
        return MISSION_STORAGE_ERR_CLOSE;
    }
    implementation->chunk_active = 0;
    implementation->current_chunk_bytes = 0U;
    result = mission_storage_sync(storage);
    if (result != MISSION_STORAGE_OK) return result;

    for (i = 0U; i < implementation->chunk_count; ++i) {
        const mission_chunk_metadata_t *chunk = &implementation->chunks[i];
        if (chunk->durable_record_count != chunk->record_count ||
            chunk->digest_state != CHUNK_DIGEST_RECORDED) {
            return MISSION_STORAGE_ERR_INTEGRITY;
        }
        if (!close_chunk_handle(&implementation->chunks[i])) {
            implementation->stats.storage_errors++;
            return MISSION_STORAGE_ERR_CLOSE;
        }
    }

    /*
     * The clean state is only a candidate until manifest_replace succeeds.
     * On failure restore the prior in-memory state and leave finalizing set
     * so a later close retry cannot resume packet writes.
     */
    {
        const int previous_state = implementation->mission_state;
        const int previous_clean_shutdown = implementation->clean_shutdown;
        implementation->mission_state = MISSION_STATE_CLEANLY_CLOSED;
        implementation->clean_shutdown = 1;
        if (!manifest_replace(implementation)) {
            implementation->mission_state = previous_state;
            implementation->clean_shutdown = previous_clean_shutdown;
            return MISSION_STORAGE_ERR_MANIFEST;
        }
    }
    free_implementation(implementation);
    storage->implementation = NULL;
    return MISSION_STORAGE_OK;
}
