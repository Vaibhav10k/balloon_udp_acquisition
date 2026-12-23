#ifndef ACQUISITION_DIAGNOSTICS_H
#define ACQUISITION_DIAGNOSTICS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ACQUISITION_DIAGNOSTICS_SHA256_SIZE 32U

typedef enum {
    ACQUISITION_DIAGNOSTICS_OK = 0,
    ACQUISITION_DIAGNOSTICS_ERR_NULL_POINTER,
    ACQUISITION_DIAGNOSTICS_ERR_INVALID_CONFIG,
    ACQUISITION_DIAGNOSTICS_ERR_ALREADY_OPEN,
    ACQUISITION_DIAGNOSTICS_ERR_NOT_OPEN,
    ACQUISITION_DIAGNOSTICS_ERR_QUEUE_FULL,
    ACQUISITION_DIAGNOSTICS_ERR_WRITE,
    ACQUISITION_DIAGNOSTICS_ERR_SYNC,
    ACQUISITION_DIAGNOSTICS_ERR_CLOSE,
    ACQUISITION_DIAGNOSTICS_ERR_INTERNAL
} acquisition_diagnostics_error_t;

typedef enum {
    ACQUISITION_DISCARD_STORAGE_WRITE_FAILED = 0,
    ACQUISITION_DISCARD_STORAGE_SYNC_FAILED,
    ACQUISITION_DISCARD_STORAGE_ROTATION_FAILED,
    ACQUISITION_DISCARD_STORAGE_UNAVAILABLE,
    ACQUISITION_DISCARD_APPLICATION_POLICY
} acquisition_discard_reason_t;

/*
 * The acquisition manager owns receive_sequence assignment. It assigns one
 * sequence to each valid received packet before attempting storage and uses
 * the same value in any discard event for that packet. This module never
 * changes packet data or generates sequences.
 *
 * Timestamps are supplied by the caller. utc_seconds/nanoseconds are valid
 * only when utc_valid is nonzero. monotonic_nanoseconds is for ordering and
 * elapsed-time comparisons within the same boot. packet_sha256 is meaningful
 * only when fingerprint_present is nonzero; this API accepts a fingerprint
 * but does not require or imply an internal hashing dependency.
 */
typedef struct {
    uint32_t mission_id;
    uint64_t receive_sequence;
    int64_t utc_seconds;
    uint32_t utc_nanoseconds;
    uint64_t monotonic_nanoseconds;
    uint32_t packet_length;
    acquisition_discard_reason_t reason;
    int32_t related_error_code;
    uint8_t utc_valid;
    uint8_t fingerprint_present;
    uint8_t packet_sha256[ACQUISITION_DIAGNOSTICS_SHA256_SIZE];
} acquisition_discard_event_t;

/*
 * log_path must refer to diagnostic storage separate from mission data.
 * Strings are borrowed only during open(); implementations must retain any
 * values they need later. max_buffered_events must be nonzero. The interval
 * is a scheduling hint for the acquisition manager, not an implicit promise
 * that filesystem work occurs on a timer.
 */
typedef struct {
    const char *log_path;
    size_t max_buffered_events;
    uint32_t flush_interval_ms;
} acquisition_diagnostics_config_t;

/*
 * Caller-owned opaque context; initialize with the macro before first use.
 * While open, record_discard() and get_stats() are safe for concurrent calls
 * from multiple producer threads. flush() is serialized internally and may
 * be called by one consumer; it may block on filesystem I/O. open(), close(),
 * and cleanup() must be externally serialized against all other calls.
 */
typedef struct {
    void *implementation;
} acquisition_diagnostics_t;

#define ACQUISITION_DIAGNOSTICS_INITIALIZER {0}

/*
 * Overflow summary for events that could not be queued. Sequence and time
 * endpoints describe the first and last observed overflow events, not every
 * event's details. reason_mask uses bit (1u << acquisition_discard_reason_t)
 * for each representable reason observed. details_incomplete is nonzero when
 * individual event details were lost, as they necessarily are on overflow.
 */
typedef struct {
    uint64_t events_not_queued;
    uint64_t first_receive_sequence;
    uint64_t last_receive_sequence;
    uint64_t first_monotonic_nanoseconds;
    uint64_t last_monotonic_nanoseconds;
    uint32_t reason_mask;
    uint8_t has_events;
    uint8_t details_incomplete;
} acquisition_diagnostics_overflow_t;

/*
 * events_accepted counts events copied into the queue. events_written counts
 * complete events successfully written to the diagnostic log; it does not by
 * itself guarantee synchronization to durable media. events_dropped counts
 * events that could not be retained in the queue or were irrecoverably lost
 * after a write failure. flush_errors counts failed flush/write operations;
 * buffered_events is the current queue depth. A recoverable failed flush
 * should retain queued events when possible. overflow summarizes queue-full
 * failures; it cannot reconstruct individual details or promise that every
 * event is persisted when diagnostics are unavailable.
 */
typedef struct {
    uint64_t events_accepted;
    uint64_t events_written;
    uint64_t events_dropped;
    uint64_t flush_errors;
    uint64_t buffered_events;
    acquisition_diagnostics_overflow_t overflow;
} acquisition_diagnostics_stats_t;

/*
 * Open the diagnostic log and bounded event queue. May block during setup.
 * diagnostics must be a zero-initialized, unopened context. Config and
 * config->log_path must be non-NULL.
 */
int acquisition_diagnostics_open(
    acquisition_diagnostics_t *diagnostics,
    const acquisition_diagnostics_config_t *config);

/*
 * Copy one event into the bounded in-memory queue. This function performs no
 * filesystem I/O and returns ERR_QUEUE_FULL when capacity is exhausted; it
 * never waits for disk progress. The event is copied before return. Queue
 * overflow increments events_dropped and overflow.events_not_queued, updates
 * the first/last sequence and monotonic timestamp, records representable
 * reasons in reason_mask, and marks details_incomplete. It does not affect
 * mission-storage or receiver statistics. The concurrent-call guarantees are
 * documented on acquisition_diagnostics_t.
 */
int acquisition_diagnostics_record_discard(
    acquisition_diagnostics_t *diagnostics,
    const acquisition_discard_event_t *event);

/*
 * Write queued events as a batch. May block on filesystem I/O; call outside
 * the latency-sensitive receive path. Errors are reported separately from
 * mission-storage and UDP receiver errors.
 */
int acquisition_diagnostics_flush(acquisition_diagnostics_t *diagnostics);

/* Copy current diagnostic counters without filesystem I/O. */
int acquisition_diagnostics_get_stats(
    const acquisition_diagnostics_t *diagnostics,
    acquisition_diagnostics_stats_t *stats);

/*
 * Attempt to flush queued events and release resources. May block. A failed
 * return means some diagnostics may not have reached the log. After success,
 * the context is reset and may be opened again.
 */
int acquisition_diagnostics_close(
    acquisition_diagnostics_t *diagnostics);

/* Release resources after a failure without claiming pending events were
 * written. Queued events that cannot be flushed are reported as dropped.
 */
int acquisition_diagnostics_cleanup(
    acquisition_diagnostics_t *diagnostics);

#ifdef __cplusplus
}
#endif

#endif /* ACQUISITION_DIAGNOSTICS_H */
