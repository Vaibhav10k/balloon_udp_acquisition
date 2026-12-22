# Application Packet Format Specification

**Status:** Preliminary — pending FPGA/mentor confirmation  
**Packet type:** Custom application datagram over UDP

## 1. Packet Overview

| Parameter | Size |
|---|---:|
| Custom header | 18 bytes |
| Payload | 1024 bytes |
| Total application packet | 1042 bytes |
| Number of payload values | 256 |
| Bytes per payload value | 4 |

The UDP receiver must receive and preserve the original 1042-byte application datagram.

Ethernet, IPv4 and UDP headers are transport overhead. They are not part of the application packet and must not be included in mission storage.

## 2. Header Layout

The following offsets are provisional and derived from the specified field order and sizes.

| Field | Start Offset | End Offset | Size |
|---|---:|---:|---:|
| Specification code | 0 | 1 | 2 bytes |
| Packet counter | 2 | 5 | 4 bytes |
| TS counter | 6 | 9 | 4 bytes |
| PPS counter | 10 | 13 | 4 bytes |
| ID characterization | 14 | 17 | 4 bytes |
| Payload | 18 | 1041 | 1024 bytes |
| TOTAL | 0 | 1041 | 1042 bytes |

These offsets must be confirmed against the actual FPGA wire-format specification.

## 3. Unresolved Header Details

| Field | Unresolved Information |
|---|---|
| Specification code | Exact value and interpretation |
| Packet counter | Byte order, increment behavior, reset and rollover |
| TS counter | Meaning, units and byte order |
| PPS counter | Meaning and byte order |
| ID characterization | Exact meaning and interpretation |

No unconfirmed field interpretation should be hardcoded.

## 4. Payload Format

The payload consists of 256 consecutive four-byte values.

The following details remain unconfirmed:

- Signed or unsigned representation.
- Fixed-point Q-format.
- Numerical scaling.
- Byte order.
- Channel-to-value mapping.
- Relationship between values and X, Y and Z antenna channels.

Until confirmation, all 1024 payload bytes must be preserved exactly as received.

Do not interpret the values as float, integer, signed fixed-point or any other numerical format without specification evidence.

## 5. Raw Packet Preservation

The receiver must:

1. Preserve all 18 header bytes.
2. Preserve all 1024 payload bytes.
3. Store the complete 1042-byte application packet.
4. Avoid modifying, normalizing or reconstructing received packet contents.
5. Reject incorrectly sized datagrams from normal mission storage.
6. Maintain diagnostics for malformed and rejected datagrams.

## 6. Network Interface

| Parameter | Value / Status |
|---|---|
| Transport | UDP |
| Physical network | Ethernet |
| Sender | Computer-side C simulator initially |
| Receiver | Raspberry Pi 5 |
| Destination IP | Configurable |
| Destination UDP port | TBD |
| Application datagram size | 1042 bytes |
| Transmission rate | Configurable; FPGA rate TBD |

The UDP receiver must operate on application datagrams, not raw Ethernet frames.

## 7. Pending Mentor Confirmation

- [ ] Confirm exact header field definitions.
- [ ] Confirm header byte order.
- [ ] Confirm specification code.
- [ ] Confirm packet-counter behavior.
- [ ] Confirm TS and PPS counter semantics.
- [ ] Confirm ID characterization field.
- [ ] Confirm payload signedness and fixed-point format.
- [ ] Confirm payload byte order.
- [ ] Confirm channel-to-value mapping.
- [ ] Clarify the 8 ms whiteboard reference.
- [ ] Confirm expected FPGA packet transmission rate.
- [ ] Confirm UDP destination port and network configuration.

## 8. Implementation Rule

The packet format must not be silently changed.

Any future interpretation of unknown fields must be based on the FPGA specification or explicit mentor confirmation.

The implementation must use explicit byte offsets and byte-order conversion rather than relying on compiler structure padding or host endianness.
