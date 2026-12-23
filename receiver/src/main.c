/*
 * HAB UDP Receiver and Mission Storage Application
 *
 * Usage:
 *   hab_receiver <bind_ipv4> <port> [packet_count] [storage_root]
 *
 * packet_count is the number of valid packets successfully stored; zero
 * means continue until Ctrl+C. Port zero requests an ephemeral port.
 * The storage root must already exist. Linux defaults to /data/balloon;
 * Windows defaults to the current directory.
 */

#ifndef _WIN32
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#else
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#endif

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include <errno.h>
#include <inttypes.h>
#include <ctype.h>
#include <time.h>

#include "udp_receiver.h"
#include "mission_storage.h"

#ifdef _WIN32
#include <windows.h>
#endif

#define RECEIVER_POLL_TIMEOUT_MS 250

static volatile sig_atomic_t g_running = 1;

static void signal_handler(int sig) {
    (void)sig;
    g_running = 0;
}

static int parse_port(const char *str, uint16_t *out) {
    char *endptr;
    long value;

    if (str == NULL || out == NULL || *str == '\0' ||
        *str == '-' || *str == '+') {
        return -1;
    }
    for (const char *p = str; *p != '\0'; ++p) {
        if (!isdigit((unsigned char)*p)) {
            return -1;
        }
    }
    errno = 0;
    value = strtol(str, &endptr, 10);
    if (errno != 0 || endptr == str || *endptr != '\0' ||
        value < 0 || value > 65535) {
        return -1;
    }
    *out = (uint16_t)value;
    return 0;
}

static int parse_packet_count(const char *str, uint64_t *out) {
    char *endptr;
    unsigned long long value;

    if (str == NULL || out == NULL || *str == '\0' ||
        *str == '-' || *str == '+') {
        return -1;
    }
    for (const char *p = str; *p != '\0'; ++p) {
        if (!isdigit((unsigned char)*p)) {
            return -1;
        }
    }
    errno = 0;
    value = strtoull(str, &endptr, 10);
    if (errno != 0 || endptr == str || *endptr != '\0') {
        return -1;
    }
    *out = (uint64_t)value;
    return 0;
}

static int monotonic_milliseconds(uint64_t *out_ms) {
    if (out_ms == NULL) {
        return -1;
    }
#ifdef _WIN32
    *out_ms = (uint64_t)GetTickCount64();
    return 0;
#else
    {
        struct timespec now;
        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
            return -1;
        }
        *out_ms = (uint64_t)now.tv_sec * UINT64_C(1000) +
                  (uint64_t)now.tv_nsec / UINT64_C(1000000);
    }
    return 0;
#endif
}

static void print_usage(const char *program_name) {
    printf("Usage: %s <bind_ipv4> <port> [packet_count] [storage_root]\n",
           program_name);
    printf("  port: 0 = ephemeral, 1-65535 = specified port\n");
    printf("  packet_count: valid packets successfully stored; 0 = until Ctrl+C\n");
    printf("  storage_root: existing directory (Linux default: /data/balloon)\n");
    printf("               (Windows default: current directory)\n");
    printf("Example: %s 0.0.0.0 5000 100 /data/balloon\n", program_name);
}

static void print_statistics(const udp_receiver_t *receiver,
                             const mission_storage_t *storage) {
    udp_receiver_stats_t receive_stats;
    mission_storage_stats_t storage_stats;

    if (udp_receiver_get_stats(receiver, &receive_stats) == UDP_RECEIVER_OK) {
        printf("Receiver statistics:\n");
        printf("  Valid packets:       %" PRIu64 "\n", receive_stats.valid_packets);
        printf("  Invalid size:        %" PRIu64 "\n", receive_stats.invalid_size_packets);
        printf("  Receive errors:      %" PRIu64 "\n", receive_stats.receive_errors);
        printf("  Total datagrams:     %" PRIu64 "\n", receive_stats.datagrams_received);
        printf("  Valid bytes received: %" PRIu64 "\n", receive_stats.bytes_received);
    } else {
        printf("Receiver statistics unavailable.\n");
    }

    if (mission_storage_get_stats(storage, &storage_stats) == MISSION_STORAGE_OK) {
        printf("Storage statistics:\n");
        printf("  Records written:     %" PRIu64 "\n", storage_stats.records_written);
        printf("  Records durable:     %" PRIu64 "\n", storage_stats.records_durable);
        printf("  Bytes written:       %" PRIu64 "\n", storage_stats.bytes_written);
        printf("  Chunks created:      %" PRIu64 "\n", storage_stats.chunks_created);
        printf("  Storage errors:      %" PRIu64 "\n", storage_stats.storage_errors);
    } else {
        printf("Storage statistics unavailable.\n");
    }
}

int main(int argc, char *argv[]) {
    const char *bind_address;
    const char *storage_root;
    uint16_t port;
    uint16_t actual_port;
    uint64_t packet_count = 0U;
    uint64_t receive_sequence = 1U;
    uint64_t next_sync_ms = 0U;
    uint32_t mission_id = 0U;
    int sequence_exhausted = 0;
    int fatal_error = 0;
    int storage_open = 0;
    int receiver_open = 0;
    int close_status = 0;
    int result;
    uint64_t last_receive_sequence = 0U;
    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    mission_storage_t storage = MISSION_STORAGE_INITIALIZER;
    mission_storage_config_t storage_config;
    uint8_t packet[HAB_PACKET_SIZE];
    size_t packet_length = 0U;
    uint64_t stored_packets = 0U;

    if (argc < 3 || argc > 5) {
        print_usage(argv[0]);
        return 1;
    }
    bind_address = argv[1];
    if (parse_port(argv[2], &port) != 0) {
        fprintf(stderr, "Error: invalid port '%s' (0 = ephemeral; valid range 0-65535).\n",
                argv[2]);
        return 1;
    }
    if (argc >= 4 && parse_packet_count(argv[3], &packet_count) != 0) {
        fprintf(stderr, "Error: invalid packet_count '%s' (decimal 0-UINT64_MAX).\n",
                argv[3]);
        return 1;
    }
#ifdef _WIN32
    storage_root = argc == 5 ? argv[4] : ".";
#else
    storage_root = argc == 5 ? argv[4] : "/data/balloon";
#endif

    (void)signal(SIGINT, signal_handler);
    (void)signal(SIGTERM, signal_handler);
#ifdef _WIN32
    (void)signal(SIGBREAK, signal_handler);
#endif

    result = udp_receiver_init(&receiver, bind_address, port);
    if (result != UDP_RECEIVER_OK) {
        fprintf(stderr, "Error: receiver initialization failed (code %d).\n", result);
        return 1;
    }
    receiver_open = 1;
    result = udp_receiver_get_bound_port(&receiver, &actual_port);
    if (result != UDP_RECEIVER_OK) {
        fprintf(stderr, "Error: cannot get actual bound port (code %d).\n", result);
        (void)udp_receiver_cleanup(&receiver);
        return 1;
    }

    storage_config.root_directory = storage_root;
    storage_config.chunk_size_bytes = MISSION_STORAGE_DEFAULT_CHUNK_SIZE_BYTES;
    storage_config.sync_interval_ms = MISSION_STORAGE_DEFAULT_SYNC_INTERVAL_MS;
    result = mission_storage_open(&storage, &storage_config, &mission_id);
    if (result != MISSION_STORAGE_OK) {
        fprintf(stderr, "Error: mission storage open failed (code %d); root must exist: %s\n",
                result, storage_root);
        (void)udp_receiver_cleanup(&receiver);
        return 1;
    }
    storage_open = 1;

    printf("HAB UDP Acquisition Receiver\n");
    printf("============================\n");
    printf("Bind address:       %s:%u\n", bind_address, actual_port);
    printf("Mission ID:         %06" PRIu32 "\n", mission_id);
    printf("Storage root:       %s\n", storage_root);
    printf("Datagram size:      %u bytes\n", (unsigned int)HAB_PACKET_SIZE);
    printf("Packet count:       %s\n",
           packet_count == 0U ? "infinite until signal" : "finite successful stores");
    printf("Sync interval:      %u ms\n", storage_config.sync_interval_ms);
    printf("Mission directory:  %s/mission_%06" PRIu32 "\n", storage_root, mission_id);
    printf("Reception started.\n");

    if (storage_config.sync_interval_ms > 0U) {
        uint64_t now_ms;
        if (monotonic_milliseconds(&now_ms) != 0 ||
            UINT64_MAX - now_ms < storage_config.sync_interval_ms) {
            fprintf(stderr, "Fatal error: monotonic clock unavailable.\n");
            fatal_error = 1;
        } else {
            next_sync_ms = now_ms + storage_config.sync_interval_ms;
        }
    }

    while (!fatal_error && g_running &&
           (packet_count == 0U || stored_packets < packet_count)) {
        result = udp_receiver_receive(&receiver, RECEIVER_POLL_TIMEOUT_MS,
                                      packet, &packet_length);

        if (result == UDP_RECEIVER_OK) {
            uint64_t assigned_sequence;
            if (sequence_exhausted) {
                fprintf(stderr, "Fatal error: receive sequence exhausted.\n");
                fatal_error = 1;
                break;
            }
            assigned_sequence = receive_sequence;
            last_receive_sequence = assigned_sequence;
            if (receive_sequence == UINT64_MAX) {
                sequence_exhausted = 1;
            } else {
                ++receive_sequence;
            }

            result = mission_storage_write_packet(&storage, packet, packet_length,
                                                  assigned_sequence);
            if (result != MISSION_STORAGE_OK) {
                fprintf(stderr,
                        "Fatal storage error (code %d) for receive sequence %" PRIu64
                        "; record may already be present in the mission data.\n",
                        result, assigned_sequence);
                fatal_error = 1;
                break;
            }
            ++stored_packets;
            if (stored_packets % 100U == 0U) {
                printf("Progress: stored=%" PRIu64 " last_receive_sequence=%" PRIu64 "\n",
                       stored_packets, last_receive_sequence);
            }
        } else if (result == UDP_RECEIVER_ERR_RECEIVE_TIMEOUT ||
                   result == UDP_RECEIVER_ERR_INVALID_DATAGRAM_SIZE) {
            /* Expected polling and invalid-size outcomes; check sync deadline below. */
        } else {
            fprintf(stderr, "Fatal receiver error (code %d).\n", result);
            fatal_error = 1;
            break;
        }

        if (storage_config.sync_interval_ms > 0U) {
            uint64_t now_ms;
            if (monotonic_milliseconds(&now_ms) != 0) {
                fprintf(stderr, "Fatal error: monotonic clock read failed.\n");
                fatal_error = 1;
                break;
            }
            if (now_ms >= next_sync_ms) {
                result = mission_storage_sync(&storage);
                if (result != MISSION_STORAGE_OK) {
                    fprintf(stderr, "Fatal storage synchronization error (code %d).\n",
                            result);
                    fatal_error = 1;
                    break;
                }
                next_sync_ms = UINT64_MAX - now_ms < storage_config.sync_interval_ms
                                   ? UINT64_MAX
                                   : now_ms + storage_config.sync_interval_ms;
            }
        }
    }

    if (!fatal_error && storage_open) {
        printf("Stopping reception; performing final explicit synchronization.\n");
        result = mission_storage_sync(&storage);
        if (result != MISSION_STORAGE_OK) {
            fprintf(stderr, "Final storage synchronization failed (code %d).\n", result);
            fatal_error = 1;
        }
    }

    printf("\nFinal mission statistics (received and stored counts are distinct):\n");
    if (receiver_open && storage_open) {
        print_statistics(&receiver, &storage);
    }

    if (storage_open) {
        if (!fatal_error) {
            result = mission_storage_close(&storage);
            if (result == MISSION_STORAGE_OK) {
                storage_open = 0;
                printf("Mission %06" PRIu32 " closed cleanly.\n", mission_id);
            } else {
                fprintf(stderr, "Mission clean close failed (code %d); data preserved for recovery.\n",
                        result);
                fatal_error = 1;
            }
        }
        if (storage_open) {
            close_status = mission_storage_cleanup(&storage);
            if (close_status != MISSION_STORAGE_OK) {
                fprintf(stderr, "Mission storage cleanup failed (code %d).\n", close_status);
                fatal_error = 1;
            }
            printf("Mission was not marked cleanly closed.\n");
        }
    }

    if (receiver_open) {
        result = udp_receiver_cleanup(&receiver);
        if (result != UDP_RECEIVER_OK) {
            fprintf(stderr, "Receiver cleanup failed (code %d).\n", result);
            fatal_error = 1;
        }
    }
    printf("Receiver shutdown complete.\n");
    return fatal_error ? 1 : 0;
}
