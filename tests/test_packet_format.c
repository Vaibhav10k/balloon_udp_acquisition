#include <stdio.h>
#include "packet_format.h"

_Static_assert(HAB_HEADER_SIZE == 18U, "Header size mismatch");
_Static_assert(HAB_PAYLOAD_SIZE == 1024U, "Payload size mismatch");
_Static_assert(HAB_PACKET_SIZE == 1042U, "Packet size mismatch");

_Static_assert(HAB_PAYLOAD_VALUE_COUNT == 256U,
               "Payload value count mismatch");

_Static_assert(HAB_SPEC_CODE_OFFSET == 0U, "Spec code offset mismatch");
_Static_assert(HAB_PACKET_COUNTER_OFFSET == 2U, "Packet counter offset mismatch");
_Static_assert(HAB_TS_COUNTER_OFFSET == 6U, "TS counter offset mismatch");
_Static_assert(HAB_PPS_COUNTER_OFFSET == 10U, "PPS counter offset mismatch");
_Static_assert(HAB_ID_OFFSET == 14U, "ID offset mismatch");
_Static_assert(HAB_PAYLOAD_OFFSET == 18U, "Payload offset mismatch");

_Static_assert(HAB_SPEC_CODE_OFFSET + HAB_SPEC_CODE_SIZE == HAB_PACKET_COUNTER_OFFSET,
               "Spec code boundary mismatch");

_Static_assert(HAB_PACKET_COUNTER_OFFSET + HAB_PACKET_COUNTER_SIZE == HAB_TS_COUNTER_OFFSET,
               "Packet counter boundary mismatch");

_Static_assert(HAB_TS_COUNTER_OFFSET + HAB_TS_COUNTER_SIZE == HAB_PPS_COUNTER_OFFSET,
               "TS counter boundary mismatch");

_Static_assert(HAB_PPS_COUNTER_OFFSET + HAB_PPS_COUNTER_SIZE == HAB_ID_OFFSET,
               "PPS counter boundary mismatch");

_Static_assert(HAB_ID_OFFSET + HAB_ID_SIZE == HAB_PAYLOAD_OFFSET,
               "ID boundary mismatch");

_Static_assert(HAB_PAYLOAD_OFFSET + HAB_PAYLOAD_SIZE == HAB_PACKET_SIZE,
               "Packet boundary mismatch");

int main(void)
{
    printf("HAB Packet Format Test\n");
    printf("----------------------\n");

    printf("Header size:       %u bytes\n", HAB_HEADER_SIZE);
    printf("Payload size:      %u bytes\n", HAB_PAYLOAD_SIZE);
    printf("Total packet size: %u bytes\n", HAB_PACKET_SIZE);
    printf("Payload values:    %u\n", HAB_PAYLOAD_VALUE_COUNT);

    printf("\nAll compile-time packet format checks passed.\n");

    return 0;
}
