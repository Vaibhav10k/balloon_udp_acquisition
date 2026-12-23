#ifndef MISSION_ID_ALLOCATOR_H
#define MISSION_ID_ALLOCATOR_H

#include <stdint.h>

typedef enum {
    MISSION_ID_ALLOCATOR_OK = 0,
    MISSION_ID_ALLOCATOR_ERR_INVALID_ARGUMENT,
    MISSION_ID_ALLOCATOR_ERR_PATH_TOO_LONG,
    MISSION_ID_ALLOCATOR_ERR_LOCK,
    MISSION_ID_ALLOCATOR_ERR_IO,
    MISSION_ID_ALLOCATOR_ERR_CORRUPT_STATE,
    MISSION_ID_ALLOCATOR_ERR_UNSUPPORTED_VERSION,
    MISSION_ID_ALLOCATOR_ERR_STATE_MISSING_WITH_MISSIONS,
    MISSION_ID_ALLOCATOR_ERR_AMBIGUOUS_TEMPORARY,
    MISSION_ID_ALLOCATOR_ERR_ID_EXHAUSTED
} mission_id_allocator_error_t;

/* Reserve and durably persist the next sequential nonzero mission ID.
 * root_directory must already exist. On failure, *mission_id_out is unchanged. */
int mission_id_allocator_reserve(const char *root_directory,
                                 uint32_t *mission_id_out);

#endif /* MISSION_ID_ALLOCATOR_H */
