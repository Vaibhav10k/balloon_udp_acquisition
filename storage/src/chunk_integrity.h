#ifndef CHUNK_INTEGRITY_H
#define CHUNK_INTEGRITY_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    CHUNK_INTEGRITY_OK = 0,
    CHUNK_INTEGRITY_ERR_INVALID_ARGUMENT,
    CHUNK_INTEGRITY_ERR_FILE_OPEN,
    CHUNK_INTEGRITY_ERR_FILE_READ,
    CHUNK_INTEGRITY_ERR_FILE_SIZE_MISMATCH,
    CHUNK_INTEGRITY_ERR_NOT_PACKET_ALIGNED,
    CHUNK_INTEGRITY_ERR_CRYPTO_BACKEND,
    CHUNK_INTEGRITY_ERR_DIGEST_MISMATCH
} chunk_integrity_status_t;

#define CHUNK_INTEGRITY_SHA256_SIZE 32U

typedef struct chunk_integrity_hash chunk_integrity_hash_t;

/*
 * Private storage integrity API. Hash contexts are owned by the caller,
 * created by init, and released by destroy. Calls on a context must be
 * serialized. update accepts NULL data only when data_length is zero.
 * finish may be called once; digest_out is written only on success.
 */
chunk_integrity_status_t chunk_integrity_hash_init(
    chunk_integrity_hash_t **context_out);
chunk_integrity_status_t chunk_integrity_hash_update(
    chunk_integrity_hash_t *context, const uint8_t *data, size_t data_length);
chunk_integrity_status_t chunk_integrity_hash_finish(
    chunk_integrity_hash_t *context,
    uint8_t digest_out[CHUNK_INTEGRITY_SHA256_SIZE]);
void chunk_integrity_hash_destroy(chunk_integrity_hash_t *context);

/*
 * Calculate SHA-256 of a packet-aligned file with an exact expected size.
 * Empty files are accepted (their expected size is zero). Reads use a fixed
 * 64 KiB buffer. The source file is opened read-only and never modified.
 * digest_out is written only when the operation succeeds.
 */
chunk_integrity_status_t chunk_integrity_sha256_file(
    const char *path, uint64_t expected_size,
    uint8_t digest_out[CHUNK_INTEGRITY_SHA256_SIZE]);

/*
 * Recalculate and compare a packet-aligned file with an expected raw digest.
 * Returns DIGEST_MISMATCH when the file is readable but differs.
 */
chunk_integrity_status_t chunk_integrity_verify_file(
    const char *path, uint64_t expected_size,
    const uint8_t expected_digest[CHUNK_INTEGRITY_SHA256_SIZE]);

#endif /* CHUNK_INTEGRITY_H */
