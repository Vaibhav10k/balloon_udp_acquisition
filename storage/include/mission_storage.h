#ifndef MISSION_STORAGE_H
#define MISSION_STORAGE_H

#include <stddef.h>
#include <stdint.h>

#include "packet_format.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Defaults; each open mission may select a different value. */
#define MISSION_STORAGE_DEFAULT_CHUNK_SIZE_BYTES \
    (UINT64_C(256) * UINT64_C(1024) * UINT64_C(1024))
#define MISSION_STORAGE_DEFAULT_SYNC_INTERVAL_MS 1000U

typedef enum {
    MISSION_STORAGE_OK = 0,
    MISSION_STORAGE_ERR_NULL_POINTER,
    MISSION_STORAGE_ERR_INVALID_CONFIG,
    MISSION_STORAGE_ERR_ALREADY_OPEN,
    MISSION_STORAGE_ERR_NOT_OPEN,
    MISSION_STORAGE_ERR_ID_EXHAUSTED,
    MISSION_STORAGE_ERR_DIRECTORY,
    MISSION_STORAGE_ERR_MISSION_EXISTS,
    MISSION_STORAGE_ERR_OPEN_CHUNK,
    MISSION_STORAGE_ERR_WRITE,
    MISSION_STORAGE_ERR_SYNC,
    MISSION_STORAGE_ERR_ROTATE,
    MISSION_STORAGE_ERR_MANIFEST,
    MISSION_STORAGE_ERR_CLOSE,
    MISSION_STORAGE_ERR_INTERNAL,
    MISSION_STORAGE_ERR_INTEGRITY
} mission_storage_error_t;

/*
 * root_directory is borrowed only during mission_storage_open(). An
 * implementation that needs it later must retain its own copy.
 * chunk_size_bytes must be at least HAB_PACKET_SIZE. A zero sync interval
 * disables interval-based synchronization scheduling by the acquisition
 * manager or storage worker. Explicit mission_storage_sync() remains
 * available. mission_storage_write_packet() never performs automatic sync.
 */
typedef struct {
    const char *root_directory;
    uint64_t chunk_size_bytes;
    uint32_t sync_interval_ms;
} mission_storage_config_t;

/*
 * Caller-owned opaque context. Initialize with MISSION_STORAGE_INITIALIZER
 * before first use. Do not inspect or modify implementation.
 */
typedef struct {
    void *implementation;
} mission_storage_t;

#define MISSION_STORAGE_INITIALIZER {0}

/*
 * Per-mission counters. records_written counts complete records successfully
 * written. records_durable counts records covered by a successful operating-
 * system filesystem synchronization operation; this does not promise absolute
 * protection against every hardware, device-cache, or power-loss failure.
 * bytes_written counts complete packet bytes; chunks_created counts
 * successfully created chunk files. storage_errors counts failed storage
 * operations, not invalid API arguments.
 */
typedef struct {
    uint64_t records_written;
    uint64_t records_durable;
    uint64_t bytes_written;
    uint64_t chunks_created;
    uint64_t storage_errors;
} mission_storage_stats_t;

/*
 * Open a new mission and allocate the next sequential ID. The allocator must
 * persist its high-water mark independently of mission directories and use
 * atomic reservation with cross-process coordination. Deleting a mission
 * directory must never make its ID reusable. If allocator metadata is
 * corrupt, inconsistent, or ambiguous, allocation must fail safely rather
 * than risk reusing an ID. Gaps are acceptable if reservation succeeds but
 * later directory or manifest creation fails. On success, mission_id_out
 * receives the reserved ID.
 *
 * This call may block on filesystem operations. All mission-storage calls on
 * a context require serialized access; callers must not call its functions
 * concurrently. storage must be a zero-initialized, unopened context; config,
 * its root_directory and mission_id_out must be non-NULL. The implementation
 * must retain any config values it needs after return.
 */
int mission_storage_open(mission_storage_t *storage,
                         const mission_storage_config_t *config,
                         uint32_t *mission_id_out);

/*
 * Write exactly one HAB_PACKET_SIZE-byte opaque packet and its manager-owned
 * receive sequence. The input is borrowed for the duration of the call and
 * copied unchanged. The sequence is stored as chunk metadata, never prefixed
 * to or inserted into the binary packet record. For every chunk, the storage
 * implementation must maintain its first receive sequence, last receive
 * sequence, and number of records stored. Under the initial acquisition
 * policy, receive sequences stored in a chunk must be contiguous. Supporting
 * non-contiguous stored sequences later requires an explicit sidecar sequence
 * index or equivalent metadata. Rotation happens before a write that would
 * exceed the chunk limit; packet records are never split across chunks.
 *
 * May block for filesystem I/O but never performs timed synchronization.
 * The acquisition manager or a storage worker schedules mission_storage_sync()
 * according to sync_interval_ms; synchronization must not happen unexpectedly
 * inside the latency-sensitive receive operation. Success means the complete
 * record was written, not necessarily durable. Invalid lengths and pointers
 * do not count as storage errors.
 */
int mission_storage_write_packet(mission_storage_t *storage,
                                 const uint8_t *packet,
                                 size_t packet_length,
                                 uint64_t receive_sequence);

/*
 * Explicitly synchronize pending chunk data. On success, records_durable is
 * the count of records covered by the most recent successful synchronization;
 * subsequent writes do not advance it until another successful sync. This may
 * block and must be scheduled outside the latency-sensitive receive operation.
 */
int mission_storage_sync(mission_storage_t *storage);

/*
 * Finish the active chunk and start a new one. This may block. If rotation
 * fails, the implementation must report it and must not continue in a way
 * that could split or misattribute a record.
 */
int mission_storage_rotate_chunk(mission_storage_t *storage);

/* Copy current statistics. This performs no filesystem I/O and is supported
 * only while the mission context is open. */
int mission_storage_get_stats(const mission_storage_t *storage,
                              mission_storage_stats_t *stats);

/*
 * Synchronize pending data, finalize the manifest, and release mission
 * resources. May block. A failure means the mission must not be reported as
 * cleanly closed. After a successful close the context is reset and may be
 * opened again.
 */
int mission_storage_close(mission_storage_t *storage);

/*
 * Release resources after an error without claiming a clean mission close.
 * Preserve on-disk partial data for recovery; never delete or truncate it.
 * Safe on a zero-initialized or already-closed context; may block briefly.
 */
int mission_storage_cleanup(mission_storage_t *storage);

#ifdef __cplusplus
}
#endif

#endif /* MISSION_STORAGE_H */
