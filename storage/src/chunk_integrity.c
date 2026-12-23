#include "chunk_integrity.h"

#include "packet_format.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#define CHUNK_INTEGRITY_READ_BUFFER_SIZE (64U * 1024U)

struct chunk_integrity_hash {
    int finished;
#ifdef _WIN32
    BCRYPT_ALG_HANDLE algorithm;
    BCRYPT_HASH_HANDLE hash;
    PUCHAR hash_object;
    ULONG hash_object_size;
#else
    EVP_MD_CTX *hash;
#endif
};

chunk_integrity_status_t chunk_integrity_hash_init(
    chunk_integrity_hash_t **context_out) {
    chunk_integrity_hash_t *context;

    if (context_out == NULL) {
        return CHUNK_INTEGRITY_ERR_INVALID_ARGUMENT;
    }
    *context_out = NULL;
    context = (chunk_integrity_hash_t *)calloc(1U, sizeof(*context));
    if (context == NULL) {
        return CHUNK_INTEGRITY_ERR_CRYPTO_BACKEND;
    }
#ifdef _WIN32
    {
        NTSTATUS status;
        ULONG result_size = 0U;
        status = BCryptOpenAlgorithmProvider(&context->algorithm,
                                             BCRYPT_SHA256_ALGORITHM,
                                             NULL, 0U);
        if (!BCRYPT_SUCCESS(status)) {
            free(context);
            return CHUNK_INTEGRITY_ERR_CRYPTO_BACKEND;
        }
        status = BCryptGetProperty(context->algorithm, BCRYPT_OBJECT_LENGTH,
                                   (PUCHAR)&context->hash_object_size,
                                   (ULONG)sizeof(context->hash_object_size),
                                   &result_size, 0U);
        if (!BCRYPT_SUCCESS(status) || result_size != sizeof(ULONG) ||
            context->hash_object_size == 0U) {
            (void)BCryptCloseAlgorithmProvider(context->algorithm, 0U);
            free(context);
            return CHUNK_INTEGRITY_ERR_CRYPTO_BACKEND;
        }
        context->hash_object = (PUCHAR)malloc(context->hash_object_size);
        if (context->hash_object == NULL) {
            (void)BCryptCloseAlgorithmProvider(context->algorithm, 0U);
            free(context);
            return CHUNK_INTEGRITY_ERR_CRYPTO_BACKEND;
        }
        status = BCryptCreateHash(context->algorithm, &context->hash,
                                  context->hash_object,
                                  context->hash_object_size, NULL, 0U, 0U);
        if (!BCRYPT_SUCCESS(status)) {
            free(context->hash_object);
            (void)BCryptCloseAlgorithmProvider(context->algorithm, 0U);
            free(context);
            return CHUNK_INTEGRITY_ERR_CRYPTO_BACKEND;
        }
    }
#else
    context->hash = EVP_MD_CTX_new();
    if (context->hash == NULL ||
        EVP_DigestInit_ex(context->hash, EVP_sha256(), NULL) != 1) {
        EVP_MD_CTX_free(context->hash);
        free(context);
        return CHUNK_INTEGRITY_ERR_CRYPTO_BACKEND;
    }
#endif
    *context_out = context;
    return CHUNK_INTEGRITY_OK;
}

chunk_integrity_status_t chunk_integrity_hash_update(
    chunk_integrity_hash_t *context, const uint8_t *data, size_t data_length) {
    if (context == NULL || context->finished ||
        (data == NULL && data_length != 0U)) {
        return CHUNK_INTEGRITY_ERR_INVALID_ARGUMENT;
    }
    if (data_length == 0U) {
        return CHUNK_INTEGRITY_OK;
    }
#ifdef _WIN32
    while (data_length > 0U) {
        ULONG request = data_length > (size_t)ULONG_MAX
                            ? ULONG_MAX : (ULONG)data_length;
        NTSTATUS status = BCryptHashData(context->hash, (PUCHAR)data,
                                         request, 0U);
        if (!BCRYPT_SUCCESS(status)) {
            return CHUNK_INTEGRITY_ERR_CRYPTO_BACKEND;
        }
        data += request;
        data_length -= (size_t)request;
    }
#else
    if (EVP_DigestUpdate(context->hash, data, data_length) != 1) {
        return CHUNK_INTEGRITY_ERR_CRYPTO_BACKEND;
    }
#endif
    return CHUNK_INTEGRITY_OK;
}

chunk_integrity_status_t chunk_integrity_hash_finish(
    chunk_integrity_hash_t *context,
    uint8_t digest_out[CHUNK_INTEGRITY_SHA256_SIZE]) {
    uint8_t digest[CHUNK_INTEGRITY_SHA256_SIZE];
    if (context == NULL || digest_out == NULL || context->finished) {
        return CHUNK_INTEGRITY_ERR_INVALID_ARGUMENT;
    }
#ifdef _WIN32
    if (!BCRYPT_SUCCESS(BCryptFinishHash(
            context->hash, digest, (ULONG)sizeof(digest), 0U))) {
        return CHUNK_INTEGRITY_ERR_CRYPTO_BACKEND;
    }
#else
    {
        unsigned int digest_size = 0U;
        if (EVP_DigestFinal_ex(context->hash, digest, &digest_size) != 1 ||
            digest_size != (unsigned int)sizeof(digest)) {
            return CHUNK_INTEGRITY_ERR_CRYPTO_BACKEND;
        }
    }
#endif
    memcpy(digest_out, digest, sizeof(digest));
    context->finished = 1;
    return CHUNK_INTEGRITY_OK;
}

void chunk_integrity_hash_destroy(chunk_integrity_hash_t *context) {
    if (context == NULL) {
        return;
    }
#ifdef _WIN32
    if (context->hash != NULL) {
        (void)BCryptDestroyHash(context->hash);
    }
    if (context->algorithm != NULL) {
        (void)BCryptCloseAlgorithmProvider(context->algorithm, 0U);
    }
    free(context->hash_object);
#else
    EVP_MD_CTX_free(context->hash);
#endif
    free(context);
}

static int get_file_size(
#ifdef _WIN32
    HANDLE file,
#else
    int file,
#endif
    uint64_t *size_out) {
#ifdef _WIN32
    LARGE_INTEGER size;
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0) {
        return 0;
    }
    *size_out = (uint64_t)size.QuadPart;
#else
    struct stat status;
    if (fstat(file, &status) != 0 || status.st_size < (off_t)0) {
        return 0;
    }
    *size_out = (uint64_t)status.st_size;
#endif
    return 1;
}

static chunk_integrity_status_t read_file_bytes(
#ifdef _WIN32
    HANDLE file,
#else
    int file,
#endif
    uint8_t *buffer, size_t capacity, size_t *bytes_read_out) {
#ifdef _WIN32
    DWORD amount = 0U;
    DWORD request = capacity > (size_t)MAXDWORD ? MAXDWORD : (DWORD)capacity;
    if (!ReadFile(file, buffer, request, &amount, NULL)) {
        return CHUNK_INTEGRITY_ERR_FILE_READ;
    }
    *bytes_read_out = (size_t)amount;
#else
    ssize_t amount;
    do {
        amount = read(file, buffer, capacity);
    } while (amount < 0 && errno == EINTR);
    if (amount < 0) {
        return CHUNK_INTEGRITY_ERR_FILE_READ;
    }
    *bytes_read_out = (size_t)amount;
#endif
    return CHUNK_INTEGRITY_OK;
}

chunk_integrity_status_t chunk_integrity_sha256_file(
    const char *path, uint64_t expected_size,
    uint8_t digest_out[CHUNK_INTEGRITY_SHA256_SIZE]) {
    chunk_integrity_status_t result;
    chunk_integrity_hash_t *context = NULL;
    uint8_t buffer[CHUNK_INTEGRITY_READ_BUFFER_SIZE];
    uint8_t digest[CHUNK_INTEGRITY_SHA256_SIZE];
    uint64_t initial_size = 0U;
    uint64_t final_size = 0U;
    uint64_t remaining;
#ifdef _WIN32
    HANDLE file;
#else
    int file;
#endif

    if (path == NULL || path[0] == '\0' || digest_out == NULL) {
        return CHUNK_INTEGRITY_ERR_INVALID_ARGUMENT;
    }
    if (expected_size % (uint64_t)HAB_PACKET_SIZE != 0U) {
        return CHUNK_INTEGRITY_ERR_NOT_PACKET_ALIGNED;
    }
#ifdef _WIN32
    file = CreateFileA(path, GENERIC_READ,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return CHUNK_INTEGRITY_ERR_FILE_OPEN;
    }
#else
    file = open(path, O_RDONLY);
    if (file < 0) {
        return CHUNK_INTEGRITY_ERR_FILE_OPEN;
    }
#endif
    if (!get_file_size(file, &initial_size)) {
        result = CHUNK_INTEGRITY_ERR_FILE_READ;
        goto cleanup;
    }
    if (initial_size % (uint64_t)HAB_PACKET_SIZE != 0U) {
        result = CHUNK_INTEGRITY_ERR_NOT_PACKET_ALIGNED;
        goto cleanup;
    }
    if (initial_size != expected_size) {
        result = CHUNK_INTEGRITY_ERR_FILE_SIZE_MISMATCH;
        goto cleanup;
    }
    result = chunk_integrity_hash_init(&context);
    if (result != CHUNK_INTEGRITY_OK) {
        goto cleanup;
    }
    remaining = expected_size;
    while (remaining > 0U) {
        size_t request = remaining > (uint64_t)sizeof(buffer)
                             ? sizeof(buffer) : (size_t)remaining;
        size_t amount = 0U;
        result = read_file_bytes(file, buffer, request, &amount);
        if (result != CHUNK_INTEGRITY_OK) {
            goto cleanup;
        }
        if (amount == 0U) {
            result = CHUNK_INTEGRITY_ERR_FILE_SIZE_MISMATCH;
            goto cleanup;
        }
        result = chunk_integrity_hash_update(context, buffer, amount);
        if (result != CHUNK_INTEGRITY_OK) {
            goto cleanup;
        }
        remaining -= (uint64_t)amount;
    }
    {
        uint8_t extra_byte;
        size_t extra_count = 0U;
        result = read_file_bytes(file, &extra_byte, 1U, &extra_count);
        if (result != CHUNK_INTEGRITY_OK) {
            goto cleanup;
        }
        if (extra_count != 0U) {
            result = CHUNK_INTEGRITY_ERR_FILE_SIZE_MISMATCH;
            goto cleanup;
        }
    }
    if (!get_file_size(file, &final_size)) {
        result = CHUNK_INTEGRITY_ERR_FILE_READ;
        goto cleanup;
    }
    if (final_size != initial_size) {
        result = CHUNK_INTEGRITY_ERR_FILE_SIZE_MISMATCH;
        goto cleanup;
    }
    result = chunk_integrity_hash_finish(context, digest);

cleanup:
    chunk_integrity_hash_destroy(context);
#ifdef _WIN32
    if (!CloseHandle(file) && result == CHUNK_INTEGRITY_OK) {
        result = CHUNK_INTEGRITY_ERR_FILE_READ;
    }
#else
    if (close(file) != 0 && result == CHUNK_INTEGRITY_OK) {
        result = CHUNK_INTEGRITY_ERR_FILE_READ;
    }
#endif
    if (result == CHUNK_INTEGRITY_OK) {
        memcpy(digest_out, digest, sizeof(digest));
    }
    return result;
}

chunk_integrity_status_t chunk_integrity_verify_file(
    const char *path, uint64_t expected_size,
    const uint8_t expected_digest[CHUNK_INTEGRITY_SHA256_SIZE]) {
    uint8_t actual_digest[CHUNK_INTEGRITY_SHA256_SIZE];
    uint8_t difference = 0U;
    size_t i;
    chunk_integrity_status_t result;
    if (expected_digest == NULL) {
        return CHUNK_INTEGRITY_ERR_INVALID_ARGUMENT;
    }
    result = chunk_integrity_sha256_file(path, expected_size, actual_digest);
    if (result != CHUNK_INTEGRITY_OK) {
        return result;
    }
    for (i = 0U; i < sizeof(actual_digest); ++i) {
        difference |= (uint8_t)(actual_digest[i] ^ expected_digest[i]);
    }
    return difference == 0U ? CHUNK_INTEGRITY_OK
                            : CHUNK_INTEGRITY_ERR_DIGEST_MISMATCH;
}
