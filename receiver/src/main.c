/*
 * HAB UDP Receiver - Main Program
 *
 * Receives HAB application datagrams on the Raspberry Pi 5.
 * Validates datagram size and preserves all bytes exactly.
 *
 * Usage:
 *   hab_receiver <bind_ipv4> <port> [packet_count]
 *
 * Arguments:
 *   bind_ipv4     - Local IPv4 address to bind to (e.g., "0.0.0.0" for all interfaces)
 *   port          - Local UDP port to bind to (1-65535)
 *   packet_count  - Number of VALID packets to receive (0 = infinite until Ctrl+C)
 *
 * Example:
 *   hab_receiver 0.0.0.0 5000 100
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include <errno.h>
#include <limits.h>
#include <ctype.h>
#include "udp_receiver.h"
#include "packet_format.h"

static volatile sig_atomic_t g_running = 1;

static void signal_handler(int sig) {
    (void)sig;
    g_running = 0;
}

static int parse_port(const char *str, uint16_t *out) {
    if (str == NULL || *str == '\0') {
        return -1;
    }
    /* Reject negative sign and plus sign */
    if (*str == '-' || *str == '+') {
        return -1;
    }
    /* Strict: only decimal digits allowed */
    for (const char *p = str; *p != '\0'; p++) {
        if (!isdigit((unsigned char)*p)) {
            return -1;
        }
    }
    char *endptr;
    errno = 0;
    long val = strtol(str, &endptr, 10);
    if (errno != 0 || endptr == str || *endptr != '\0') {
        return -1;
    }
    if (val < 0 || val > 65535) {
        return -1;
    }
    *out = (uint16_t)val;
    return 0;
}

static int parse_packet_count(const char *str, uint64_t *out) {
    if (str == NULL || *str == '\0') {
        return -1;
    }
    /* Reject negative sign and plus sign */
    if (*str == '-' || *str == '+') {
        return -1;
    }
    /* Strict: only decimal digits allowed */
    for (const char *p = str; *p != '\0'; p++) {
        if (!isdigit((unsigned char)*p)) {
            return -1;
        }
    }
    char *endptr;
    errno = 0;
    unsigned long long val = strtoull(str, &endptr, 10);
    if (errno != 0 || endptr == str || *endptr != '\0') {
        return -1;
    }
    *out = (uint64_t)val;
    return 0;
}

static void print_usage(const char *program_name) {
    printf("Usage: %s <bind_ipv4> <port> [packet_count]\n", program_name);
    printf("\n");
    printf("Arguments:\n");
    printf("  bind_ipv4     Local IPv4 address to bind to (e.g., 0.0.0.0 for all interfaces)\n");
    printf("  port          Local UDP port to bind to (0 = ephemeral, 1-65535 = specific)\n");
    printf("  packet_count  Number of VALID packets to receive (0 = infinite until Ctrl+C)\n");
    printf("\n");
    printf("Example:\n");
    printf("  %s 0.0.0.0 5000 100\n", program_name);
}

int main(int argc, char *argv[]) {
    if (argc < 3 || argc > 4) {
        print_usage(argv[0]);
        return 1;
    }

    const char *bind_address = argv[1];
    uint16_t port;
    uint64_t packet_count = 0;
    int fatal_error = 0;

    if (parse_port(argv[2], &port) != 0) {
        fprintf(stderr, "Error: Invalid port '%s'. Must be 0-65535 (0 = ephemeral).\n", argv[2]);
        return 1;
    }

    if (argc == 4) {
        if (parse_packet_count(argv[3], &packet_count) != 0) {
            fprintf(stderr, "Error: Invalid packet_count '%s'. Must be 0-UINT64_MAX.\n", argv[3]);
            return 1;
        }
    }

    /* Install signal handler for graceful shutdown */
    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);
#ifdef _WIN32
    signal(SIGBREAK, signal_handler);
#endif

    printf("HAB UDP Receiver\n");
    printf("================\n");
    printf("Bind address: %s\n", bind_address);
    printf("Port: %u\n", port);
    printf("Packet count: %s\n", packet_count == 0 ? "infinite (valid packets)" : "finite (valid packets)");
    printf("Datagram size: %u bytes\n", UDP_RECEIVER_HAB_DATAGRAM_SIZE);
    printf("\n");

    /* Initialize UDP receiver */
    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver, bind_address, port);
    if (result != UDP_RECEIVER_OK) {
        fprintf(stderr, "Error: Failed to initialize UDP receiver (code %d)\n", result);
        return 1;
    }

    /* Get actual bound port */
    uint16_t actual_port;
    result = udp_receiver_get_bound_port(&receiver, &actual_port);
    if (result != UDP_RECEIVER_OK) {
        fprintf(stderr, "Error: Failed to get bound port (code %d)\n", result);
        udp_receiver_cleanup(&receiver);
        return 1;
    }
    printf("UDP receiver initialized successfully on %s:%u\n", bind_address, actual_port);
    printf("Starting reception...\n\n");

    /* Buffer for received datagram */
    uint8_t packet[HAB_PACKET_SIZE];
    size_t packet_length;

    uint64_t valid_received = 0;

    /* Reception loop */
    while (g_running && (packet_count == 0 || valid_received < packet_count)) {
        result = udp_receiver_receive(&receiver, 1000, packet, &packet_length);

        if (result == UDP_RECEIVER_ERR_RECEIVE_TIMEOUT) {
            /* Timeout - continue loop to check g_running */
            continue;
        }

        if (result == UDP_RECEIVER_ERR_INVALID_DATAGRAM_SIZE) {
            /* Invalid size - stats updated, just continue */
            continue;
        }

        if (result != UDP_RECEIVER_OK) {
            if (result == UDP_RECEIVER_ERR_SETSOCKOPT_FAILED) {
                fprintf(stderr, "Fatal error: setsockopt failed (code %d)\n", result);
                fatal_error = 1;
            } else if (result == UDP_RECEIVER_ERR_RECEIVE_TIMEOUT) {
                /* Handled above - should not reach here */
                continue;
            } else if (result == UDP_RECEIVER_ERR_INVALID_DATAGRAM_SIZE) {
                /* Handled above - should not reach here */
                continue;
            } else {
                fprintf(stderr, "Fatal error: Receive failed (code %d)\n", result);
                fatal_error = 1;
            }
            break;
        }

        /* Valid packet received */
        valid_received++;

        /* Progress indicator */
        if (valid_received % 10 == 0) {
            udp_receiver_stats_t stats;
            udp_receiver_get_stats(&receiver, &stats);
            printf("\rValid: %llu  Invalid: %llu  Errors: %llu  Total: %llu  Bytes: %llu",
                   (unsigned long long)stats.valid_packets,
                   (unsigned long long)stats.invalid_size_packets,
                   (unsigned long long)stats.receive_errors,
                   (unsigned long long)stats.datagrams_received,
                   (unsigned long long)stats.bytes_received);
            fflush(stdout);
        }
    }

    printf("\n\n");

    /* Final statistics */
    udp_receiver_stats_t stats;
    udp_receiver_get_stats(&receiver, &stats);
    printf("Reception complete.\n");
    printf("Valid packets:     %llu\n", (unsigned long long)stats.valid_packets);
    printf("Invalid size:      %llu\n", (unsigned long long)stats.invalid_size_packets);
    printf("Receive errors:    %llu\n", (unsigned long long)stats.receive_errors);
    printf("Total datagrams:   %llu\n", (unsigned long long)stats.datagrams_received);
    printf("Bytes received:    %llu\n", (unsigned long long)stats.bytes_received);

    /* Cleanup */
    udp_receiver_cleanup(&receiver);

    /* Non-zero exit for:
     * - No valid packets received but datagrams were received (size issues)
     * - Receive errors occurred
     * - Fatal internal errors (e.g., SETSOCKOPT_FAILED)
     */
    if (fatal_error) {
        return 1;
    }
    if (stats.valid_packets == 0 && stats.datagrams_received > 0) {
        return 1;
    }
    if (stats.receive_errors > 0) {
        return 1;
    }
    return 0;
}