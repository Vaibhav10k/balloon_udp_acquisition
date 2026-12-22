#ifndef PACKET_FORMAT_H
#define PACKET_FORMAT_H

#include <stddef.h>
#include <stdint.h>

/*
 * High-Altitude Balloon Application Packet Format
 *
 * Status: Preliminary ? pending FPGA/mentor confirmation.
 * All offsets are provisional.
 *
 * Raw packet bytes must be preserved without modification.
 */

/* Packet dimensions */
#define HAB_HEADER_SIZE          18U
#define HAB_PAYLOAD_SIZE         1024U
#define HAB_PACKET_SIZE          1042U

/* Payload dimensions */
#define HAB_PAYLOAD_VALUE_SIZE   4U
#define HAB_PAYLOAD_VALUE_COUNT  256U

/* Header field offsets */
#define HAB_SPEC_CODE_OFFSET     0U
#define HAB_PACKET_COUNTER_OFFSET 2U
#define HAB_TS_COUNTER_OFFSET    6U
#define HAB_PPS_COUNTER_OFFSET   10U
#define HAB_ID_OFFSET            14U
#define HAB_PAYLOAD_OFFSET       18U

/* Header field sizes */
#define HAB_SPEC_CODE_SIZE       2U
#define HAB_PACKET_COUNTER_SIZE  4U
#define HAB_TS_COUNTER_SIZE      4U
#define HAB_PPS_COUNTER_SIZE     4U
#define HAB_ID_SIZE              4U

/* Compile-time consistency checks */
#if (HAB_HEADER_SIZE + HAB_PAYLOAD_SIZE) != HAB_PACKET_SIZE
#error "Invalid HAB packet dimensions"
#endif

#if (HAB_PAYLOAD_VALUE_COUNT * HAB_PAYLOAD_VALUE_SIZE) != HAB_PAYLOAD_SIZE
#error "Invalid HAB payload dimensions"
#endif

#if (HAB_PAYLOAD_OFFSET != HAB_HEADER_SIZE)
#error "Invalid HAB payload offset"
#endif

/*
 * This header intentionally does not define:
 * - Byte order
 * - Counter interpretation
 * - ID characterization semantics
 * - Payload signedness
 * - Fixed-point representation
 * - Channel mapping
 */

#endif /* PACKET_FORMAT_H */
