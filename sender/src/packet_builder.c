#include "packet_builder.h"
#include "packet_format.h"
#include <string.h>

/*
 * Build a complete HAB application packet.
 *
 * Validates all inputs before writing to output buffer.
 * Does not interpret header fields - treats them as opaque bytes.
 */
int packet_builder_build(uint8_t *output, size_t output_capacity,
                         const uint8_t *header, size_t header_length,
                         const uint8_t *payload, size_t payload_length) {
    /* Validate all inputs first - no output modification on error */
    if (output == NULL) {
        return PACKET_BUILDER_ERR_NULL_OUTPUT;
    }
    if (header == NULL) {
        return PACKET_BUILDER_ERR_NULL_HEADER;
    }
    if (payload == NULL) {
        return PACKET_BUILDER_ERR_NULL_PAYLOAD;
    }
    if (header_length != HAB_HEADER_SIZE) {
        return PACKET_BUILDER_ERR_INVALID_HEADER_LENGTH;
    }
    if (payload_length != HAB_PAYLOAD_SIZE) {
        return PACKET_BUILDER_ERR_INVALID_PAYLOAD_LENGTH;
    }
    if (output_capacity < HAB_PACKET_SIZE) {
        return PACKET_BUILDER_ERR_INSUFFICIENT_CAPACITY;
    }

    /* All validations passed - construct packet */
    /* Copy header to offsets 0-17 */
    memcpy(output, header, HAB_HEADER_SIZE);

    /* Copy payload to offsets 18-1041 */
    memcpy(output + HAB_PAYLOAD_OFFSET, payload, HAB_PAYLOAD_SIZE);

    return PACKET_BUILDER_OK;
}