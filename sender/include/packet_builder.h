#ifndef PACKET_BUILDER_H
#define PACKET_BUILDER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * HAB Application Packet Builder
 *
 * Constructs a 1042-byte application packet from an 18-byte header
 * and 1024-byte payload. Performs validation but does not interpret
 * header fields - they are treated as opaque bytes.
 */

/* Error codes */
typedef enum {
    PACKET_BUILDER_OK = 0,
    PACKET_BUILDER_ERR_NULL_OUTPUT,
    PACKET_BUILDER_ERR_NULL_HEADER,
    PACKET_BUILDER_ERR_NULL_PAYLOAD,
    PACKET_BUILDER_ERR_INVALID_HEADER_LENGTH,
    PACKET_BUILDER_ERR_INVALID_PAYLOAD_LENGTH,
    PACKET_BUILDER_ERR_INSUFFICIENT_CAPACITY
} packet_builder_error_t;

/*
 * Build a complete HAB application packet.
 *
 * Parameters:
 *   output           - Destination buffer for the complete packet
 *   output_capacity  - Size of output buffer in bytes (must be >= HAB_PACKET_SIZE)
 *   header           - Raw 18-byte header (opaque bytes)
 *   header_length    - Must equal HAB_HEADER_SIZE (18)
 *   payload          - Raw 1024-byte payload (opaque bytes)
 *   payload_length   - Must equal HAB_PAYLOAD_SIZE (1024)
 *
 * Returns:
 *   PACKET_BUILDER_OK on success, or an error code on failure.
 *
 * On error, output buffer is not modified.
 * Does not interpret or modify header/payload bytes.
 * No dynamic memory allocation.
 */
int packet_builder_build(uint8_t *output, size_t output_capacity,
                         const uint8_t *header, size_t header_length,
                         const uint8_t *payload, size_t payload_length);

#ifdef __cplusplus
}
#endif

#endif /* PACKET_BUILDER_H */