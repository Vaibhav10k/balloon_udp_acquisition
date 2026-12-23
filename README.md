# HAB UDP Acquisition and Storage

A modular C11 pipeline for sending fixed-size High-Altitude Balloon (HAB) application datagrams over UDP and storing valid packets as raw records on a Raspberry Pi. The sender currently produces deterministic synthetic test data; FPGA/ADC acquisition is not implemented.

> **Development status:** The synthetic sender, UDP receiver, mission storage, chunk rotation, synchronization, manifest, and finalized-chunk SHA-256 flow are implemented. The packet specification remains preliminary and FPGA/mentor confirmation is pending.

## Project overview

The sender generates a 1,024-byte test payload, combines it with an opaque 18-byte provisional header, and sends a 1,042-byte UDP datagram. The receiver accepts datagrams only when their application length is exactly 1,042 bytes. For each valid packet, the receiver application assigns a manager-owned receive sequence and asks mission storage to write the unchanged packet bytes.

Mission storage allocates a persistent sequential mission ID, creates a mission directory under an existing storage root, writes complete fixed-size records to binary chunks, rotates chunks without splitting records, synchronizes data on request, and records mission/chunk metadata in a TSV manifest. Finalized chunks receive SHA-256 digests.

## Architecture

![System architecture: synthetic sender to mission storage](docs/images/system-architecture.svg)

The packet format is application data only. Ethernet, IPv4, and UDP headers are added by the networking stack and are not stored in chunk files.

## Repository structure

```text
balloon_udp_acquisition/
â”œâ”€â”€ common/include/packet_format.h
â”œâ”€â”€ docs/
â”‚   â”œâ”€â”€ images/
â”‚   â”‚   â”œâ”€â”€ mission-storage-flow.svg
â”‚   â”‚   â”œâ”€â”€ packet-format.svg
â”‚   â”‚   â”œâ”€â”€ storage-layout.svg
â”‚   â”‚   â””â”€â”€ system-architecture.svg
â”‚   â””â”€â”€ packet_format.md
â”œâ”€â”€ receiver/
â”‚   â”œâ”€â”€ include/udp_receiver.h
â”‚   â””â”€â”€ src/{main.c,udp_receiver.c}
â”œâ”€â”€ sender/
â”‚   â”œâ”€â”€ include/{packet_builder.h,sample_generator.h,udp_sender.h}
â”‚   â””â”€â”€ src/{main.c,packet_builder.c,sample_generator.c,udp_sender.c}
â”œâ”€â”€ storage/
â”‚   â”œâ”€â”€ include/{acquisition_diagnostics.h,mission_storage.h}
â”‚   â””â”€â”€ src/{chunk_integrity.c,chunk_integrity.h,mission_id_allocator.c,
â”‚            mission_id_allocator.h,mission_storage.c}
â”œâ”€â”€ tests/
â”œâ”€â”€ build/
â”œâ”€â”€ LICENSE
â””â”€â”€ README.md
```

`acquisition_diagnostics.h` defines a diagnostics API; a diagnostics implementation and integration into the receive path are not included in the current pipeline. The tests directory contains component test sources for packet format, sender, receiver, mission allocation/storage, and chunk integrity.

## Application packet format

Each UDP application datagram and each stored record is exactly **1,042 bytes**: an 18-byte header followed by a 1,024-byte payload. The payload is provisionally described as 256 consecutive four-byte values. These values are opaque bytes; they are not decoded as ADC samples.

![Packet format with provisional offsets and field meanings](docs/images/packet-format.svg)

| Field | Offset | Size | Status |
|---|---:|---:|---|
| Specification code | 0 | 2 bytes | Provisional |
| Packet counter | 2 | 4 bytes | Provisional |
| TS counter | 6 | 4 bytes | Provisional |
| PPS counter | 10 | 4 bytes | Provisional |
| ID characterization | 14 | 4 bytes | Provisional |
| Payload | 18 | 1,024 bytes | Representation and mapping unconfirmed |

The sender currently uses a fixed provisional header byte array. Its counter-like fields do **not** advance between packets. The receiver and storage layer preserve packet contents without interpreting them. Byte order, counter semantics, timestamp units, payload signedness/encoding, scaling, and channel mapping require confirmation against the FPGA wire specification. See [docs/packet_format.md](docs/packet_format.md).

## Mission storage

The default chunk-size limit is 256 MiB (268,435,456 bytes), and the default synchronization interval is 1,000 ms. The manager schedules explicit synchronization; packet writes do not perform timed synchronization. A packet is written as one complete record, and rotation occurs before a write would exceed the chunk limit.

At the default chunk limit, `floor(268,435,456 / 1,042) = 257,615` complete records fit in a full chunk. Chunk creation is lazy: a chunk file is opened when the first packet is written.

![Mission storage lifecycle](docs/images/mission-storage-flow.svg)

On Linux, the default storage root is `/data/balloon`; it must already exist. Each mission has its own directory and manifest. The allocator persists its high-water mark independently so deleting a mission directory does not make its ID reusable. Gaps in mission numbering are permitted.

![Example mission directory and files](docs/images/storage-layout.svg)

### Manifest and integrity

`mission_manifest.tsv` contains a versioned mission record and per-chunk metadata. Mission-level fields include mission ID/state, packet and chunk-size configuration, synchronization interval, records written/durable, chunk count, and clean-shutdown state. Chunk rows include filename, receive-sequence range, record count, byte count, durable record count, synchronization status, sequence-metadata status, and SHA-256 when available.

Chunk synchronization status is represented as `PENDING`, `PARTIAL`, `SYNCED`, or `ERROR`. Digests are stored as 64 lowercase hexadecimal characters after the chunk data has been synchronized and the manifest update succeeds. An unavailable digest is represented by `-`. Active chunks are not treated as finalized merely because they were synchronized. Binary chunk files remain the authoritative packet-byte data; recovery scanning is future work.

`records_written` counts complete records successfully written. `records_durable` counts records covered by a successful operating-system filesystem synchronization operation. This is not an absolute guarantee against every device-cache, hardware, or power-loss failure.

## Command-line usage

### Sender

```text
hab_sender <ip_address> <port> <duration_seconds> [interval_ms] [seed]
```

- `ip_address`: destination IPv4 address.
- `port`: destination UDP port, 1â€“65535.
- `duration_seconds`: required duration, 1â€“86,400 seconds.
- `interval_ms`: optional minimum interval between attempts, 0â€“60,000; default `0` means no intentional delay.
- `seed`: optional hexadecimal 32-bit PRNG seed; default `0x12345678`.

The sender uses a portable xorshift32 generator. Identical seeds produce identical payload byte streams across platforms. Seed zero is mapped to the documented nonzero fallback. Generated bytes are test data, not interpreted ADC samples.

### Receiver

```text
hab_receiver_storage <bind_ipv4> <port> [packet_count] [storage_root]
```

- `bind_ipv4`: local IPv4 address; `0.0.0.0` binds all IPv4 interfaces.
- `port`: `0` requests an ephemeral port; `1â€“65535` selects a port.
- `packet_count`: number of valid packets successfully stored; `0` means continue until Ctrl+C/Ctrl+Break.
- `storage_root`: optional existing directory. Default is `.` on Windows and `/data/balloon` on Linux.

The storage root argument follows `packet_count`; supply `0` when requesting continuous acquisition and a custom root. The acquisition manager performs periodic synchronization outside the receive/write operation and performs a final synchronization before clean close. Unexpected receive, storage, sync, or close errors produce a nonzero exit status and do not claim a clean mission close.

## Build instructions

The repository uses direct GCC commands and has no root-level Makefile or CMake project. Run commands from the repository root. Create the output directory first if it does not exist.

### Windows with MinGW/TDM-GCC

Receiver and storage (Winsock2 and Windows CNG):

```powershell
New-Item -ItemType Directory -Force .\build\windows | Out-Null
gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g `
    -Icommon/include -Ireceiver/include -Istorage/include -Istorage/src `
    receiver/src/main.c receiver/src/udp_receiver.c `
    storage/src/mission_storage.c storage/src/mission_id_allocator.c `
    storage/src/chunk_integrity.c `
    -o build/windows/hab_receiver.exe -lws2_32 -lbcrypt
```

Sender (Winsock2):

```powershell
gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g `
    -Icommon/include -Isender/include `
    sender/src/main.c sender/src/packet_builder.c `
    sender/src/sample_generator.c sender/src/udp_sender.c `
    -o build/windows/hab_sender.exe -lws2_32
```

### Raspberry Pi / Linux

Receiver and storage (OpenSSL EVP backend):

```bash
mkdir -p build
gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g \
    -Icommon/include -Ireceiver/include -Istorage/include -Istorage/src \
    receiver/src/main.c receiver/src/udp_receiver.c \
    storage/src/mission_storage.c storage/src/mission_id_allocator.c \
    storage/src/chunk_integrity.c \
    -o build/hab_receiver_storage -lcrypto
```

Sender (POSIX sockets; no extra library is required):

```bash
gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g \
    -Icommon/include -Isender/include \
    sender/src/main.c sender/src/packet_builder.c \
    sender/src/sample_generator.c sender/src/udp_sender.c \
    -o build/hab_sender
```

Windows chunk hashing uses BCrypt (`-lbcrypt`); Linux uses OpenSSL EVP (`-lcrypto`). Linux development headers for OpenSSL are required to compile the integrity module.

## Run an acquisition

Ensure the receiver storage root exists and is mounted before starting it. For example, on the Raspberry Pi:

```bash
./build/hab_receiver_storage 0.0.0.0 5000 0 /data/balloon
```

On the Windows sender computer, replace the destination with the Pi's reachable IPv4 address:

```powershell
.\build\windows\hab_sender.exe 192.168.50.2 5000 10 10 0xA1B2C3D4
```

The command sends synthetic test datagrams for 10 seconds with a 10 ms minimum interval. UDP is best-effort: a successful local `sendto()` call does not guarantee delivery to the receiver, so sender and receiver counts can differ. These commands describe usage; a successful live exchange depends on the actual network, firewall, mount, and target configuration.

## Testing and validation

Previously recorded Windows component results:

| Test suite | Result |
|---|---:|
| Chunk integrity | 11/11 |
| Mission ID allocator | 12/12 |
| Mission storage open | 10/10 |
| Mission storage write | 13/13 |
| Mission storage sync | 10/10 |
| Mission storage manifest | 33/33 |
| UDP receiver | 22/22 |
| Packet builder | 14/14 |
| Sample generator | 11/11 |
| UDP sender | 18/18 |
| **Total individual tests** | **154/154** |

Packet-format compile-time checks were also reported as passing. These are recorded component results, not a claim that every suite was rerun as part of preparing this README.

Previously recorded Raspberry Pi 5 synthetic-data demonstrations:

- Controlled run: 312 packets received and stored, one chunk, zero invalid-size packets and receiver errors, with the chunk SHA-256 independently verified.
- High-throughput run: 377,824 packets received and stored across two chunks, zero invalid-size packets, receiver errors, or storage errors, and clean shutdown. The sender reported 386,846 successful local send calls; the difference illustrates UDP delivery loss.

These are historical project results and were not rerun for this documentation update. They do not validate FPGA/ADC acquisition.

## Hardware and software environment

Target hardware recorded for the project:

- Raspberry Pi 5.
- WD Green SN350 500 GB NVMe SSD and M.2 HAT.
- Raspberry Pi OS Lite 64-bit (Debian 13 Trixie).
- Mission-data filesystem mounted at `/data/balloon`.
- Windows development computer connected to the Pi over Ethernet.

Build dependencies are GCC, the platform socket APIs (Winsock2 or POSIX), Windows BCrypt on Windows, and OpenSSL EVP on Linux.

## Limitations and roadmap

- The packet layout and field offsets are preliminary pending FPGA/mentor confirmation.
- The sender is a deterministic synthetic-data simulator, not an FPGA or ADC acquisition source.
- Header byte order, counter semantics, timestamp units, payload signedness/encoding, scaling, and channel mapping remain unconfirmed.
- Recovery scanning, retrieval, and diagnostic-event persistence are not implemented or integrated.
- Sustained-rate, network-loss, and power-interruption behavior require further target testing.

Planned work includes confirming the wire specification, integrating the actual FPGA/ADC source, implementing recovery and retrieval workflows, integrating acquisition diagnostics, and conducting longer-duration and interruption testing.

## Repository

[Vaibhav10k/balloon_udp_acquisition on GitHub](https://github.com/Vaibhav10k/balloon_udp_acquisition)
