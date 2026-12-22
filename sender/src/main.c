/*
 * HAB UDP Sender - Duration-Based Main Program
 *
 * Sends complete 1042-byte HAB application datagrams for a caller-specified
 * duration. The optional inter-packet interval allows controlled simulation
 * pacing; interval_ms == 0 means maximum available sending speed.
 *
 * Usage:
 *   hab_sender <ip_address> <port> <duration_seconds> [interval_ms] [seed]
 *
 * Examples:
 *   hab_sender 127.0.0.1 5000 10
 *       Send for 10 seconds at maximum available speed.
 *
 *   hab_sender 127.0.0.1 5000 10 10
 *       Send for 10 seconds with a 10 ms minimum interval between attempts.
 *
 *   hab_sender 192.168.1.100 5000 30 8 0xDEADBEEF
 *       Send for 30 seconds with an 8 ms interval and the specified PRNG seed.
 *
 * IMPORTANT:
 *   The default header fields below are provisional test values, not confirmed
 *   FPGA protocol semantics. Select interval_ms based on the agreed data rate;
 *   this program does not assume that the unresolved "8 ms" note is a packet
 *   period.
 */

#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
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
#include <limits.h>
#include <ctype.h>

#include "sample_generator.h"
#include "packet_builder.h"
#include "packet_format.h"
#include "udp_sender.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

/* Provisional test header - opaque 18-byte value. */
static const uint8_t test_header[HAB_HEADER_SIZE] = {
    0x48, 0x41,                         /* Spec code: "HA" (provisional) */
    0x00, 0x00, 0x00, 0x00,             /* Packet counter (provisional) */
    0x00, 0x00, 0x00, 0x00,             /* TS counter (provisional) */
    0x00, 0x00, 0x00, 0x00,             /* PPS counter (provisional) */
    0x00, 0x00, 0x00, 0x01              /* ID characterization (provisional) */
};

#define MAX_CONSECUTIVE_SEND_FAILURES 10U
#define MAX_DURATION_SECONDS          86400ULL
#define MAX_INTERVAL_MS               60000ULL
#define DEFAULT_SEED                  0x12345678U

static volatile sig_atomic_t g_running = 1;

static void signal_handler(int sig)
{
    (void)sig;
    g_running = 0;
}

static int parse_unsigned_decimal(const char *str, uint64_t max_value,
                                  uint64_t *out_value)
{
    if (str == NULL || out_value == NULL || *str == '\0') {
        return -1;
    }

    /* Only unsigned decimal digits are accepted. */
    for (const char *p = str; *p != '\0'; ++p) {
        if (!isdigit((unsigned char)*p)) {
            return -1;
        }
    }

    errno = 0;
    char *endptr = NULL;
    unsigned long long value = strtoull(str, &endptr, 10);
    if (errno == ERANGE || endptr == str || endptr == NULL || *endptr != '\0') {
        return -1;
    }
    if ((uint64_t)value > max_value) {
        return -1;
    }

    *out_value = (uint64_t)value;
    return 0;
}

static int parse_seed(const char *str, uint32_t *out_seed)
{
    if (str == NULL || out_seed == NULL || *str == '\0') {
        return -1;
    }
    if (*str == '-' || *str == '+') {
        return -1;
    }

    const char *digits = str;
    if (digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X')) {
        digits += 2;
    }
    if (*digits == '\0') {
        return -1;
    }

    for (const char *p = digits; *p != '\0'; ++p) {
        if (!isxdigit((unsigned char)*p)) {
            return -1;
        }
    }

    errno = 0;
    char *endptr = NULL;
    unsigned long value = strtoul(digits, &endptr, 16);
    if (errno == ERANGE || endptr == digits || endptr == NULL || *endptr != '\0' ||
        value > UINT32_MAX) {
        return -1;
    }

    *out_seed = (uint32_t)value;
    return 0;
}

/* Monotonic milliseconds: unaffected by wall-clock adjustments. */
static int get_monotonic_ms(uint64_t *out_ms)
{
    if (out_ms == NULL) {
        return -1;
    }

#ifdef _WIN32
    *out_ms = (uint64_t)GetTickCount64();
    return 0;
#else
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        return -1;
    }
    *out_ms = ((uint64_t)now.tv_sec * 1000ULL) +
              ((uint64_t)now.tv_nsec / 1000000ULL);
    return 0;
#endif
}

/* Sleep for at most the requested pacing interval; Ctrl+C can end the loop. */
static int sleep_ms(uint32_t milliseconds)
{
    if (milliseconds == 0U || !g_running) {
        return 0;
    }

#ifdef _WIN32
    /* Break long waits into short slices so Ctrl+C is handled promptly. */
    while (milliseconds > 0U && g_running) {
        DWORD slice = (milliseconds > 50U) ? 50U : (DWORD)milliseconds;
        Sleep(slice);
        milliseconds -= (uint32_t)slice;
    }
    return 0;
#else
    struct timespec requested;
    requested.tv_sec = (time_t)(milliseconds / 1000U);
    requested.tv_nsec = (long)(milliseconds % 1000U) * 1000000L;

    while (nanosleep(&requested, &requested) != 0) {
        if (errno == EINTR) {
            if (!g_running) {
                return 0;
            }
            continue;
        }
        return -1;
    }
    return 0;
#endif
}

static void print_usage(const char *program_name)
{
    printf("Usage: %s <ip_address> <port> <duration_seconds> [interval_ms] [seed]\n",
           program_name);
    printf("\nArguments:\n");
    printf("  ip_address       Destination IPv4 address\n");
    printf("  port             Destination UDP port (1-65535)\n");
    printf("  duration_seconds Sender run duration (1-%llu seconds)\n",
           (unsigned long long)MAX_DURATION_SECONDS);
    printf("  interval_ms      Optional minimum delay between send attempts (0-%llu; default 0 = maximum speed)\n",
           (unsigned long long)MAX_INTERVAL_MS);
    printf("  seed             Optional hexadecimal PRNG seed (default 0x%08X)\n",
           DEFAULT_SEED);
    printf("\nExamples:\n");
    printf("  %s 127.0.0.1 5000 10\n", program_name);
    printf("  %s 127.0.0.1 5000 10 10\n", program_name);
    printf("  %s 192.168.1.100 5000 30 8 0xDEADBEEF\n", program_name);
}

int main(int argc, char *argv[])
{
    if (argc < 4 || argc > 6) {
        print_usage(argv[0]);
        return 1;
    }

    const char *ip_address = argv[1];
    uint64_t port_value = 0;
    uint64_t duration_seconds = 0;
    uint64_t interval_value = 0;
    uint32_t seed = DEFAULT_SEED;

    if (parse_unsigned_decimal(argv[2], 65535ULL, &port_value) != 0 ||
        port_value == 0ULL) {
        fprintf(stderr, "Error: Invalid port '%s'. Must be 1-65535.\n", argv[2]);
        return 1;
    }

    if (parse_unsigned_decimal(argv[3], MAX_DURATION_SECONDS, &duration_seconds) != 0 ||
        duration_seconds == 0ULL) {
        fprintf(stderr, "Error: Invalid duration '%s'. Must be 1-%llu seconds.\n",
                argv[3], (unsigned long long)MAX_DURATION_SECONDS);
        return 1;
    }

    if (argc >= 5) {
        if (parse_unsigned_decimal(argv[4], MAX_INTERVAL_MS, &interval_value) != 0) {
            fprintf(stderr, "Error: Invalid interval_ms '%s'. Must be 0-%llu.\n",
                    argv[4], (unsigned long long)MAX_INTERVAL_MS);
            return 1;
        }
    }

    if (argc == 6 && parse_seed(argv[5], &seed) != 0) {
        fprintf(stderr,
                "Error: Invalid seed '%s'. Use hexadecimal digits in the range 0-0xFFFFFFFF.\n",
                argv[5]);
        return 1;
    }

    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);
#ifdef _WIN32
    signal(SIGBREAK, signal_handler);
#endif

    printf("HAB UDP Sender\n");
    printf("==============\n");
    printf("Destination: %s:%llu\n", ip_address, (unsigned long long)port_value);
    printf("Duration: %llu seconds\n", (unsigned long long)duration_seconds);
    if (interval_value == 0ULL) {
        printf("Pacing: maximum available sending speed (no interval delay)\n");
    } else {
        printf("Minimum send interval: %llu ms\n", (unsigned long long)interval_value);
        printf("Configured maximum rate: approximately %.2f packets/second\n",
               1000.0 / (double)interval_value);
    }
    printf("PRNG seed: 0x%08X\n", seed);
    printf("Datagram size: %u bytes\n", UDP_SENDER_HAB_DATAGRAM_SIZE);
    printf("\n");

    udp_sender_t sender = UDP_SENDER_INITIALIZER;
    int result = udp_sender_init(&sender, ip_address, (uint16_t)port_value);
    if (result != UDP_SENDER_OK) {
        fprintf(stderr, "Error: Failed to initialize UDP sender (code %d).\n", result);
        return 1;
    }

    sample_generator_t generator;
    result = sample_generator_init(&generator, seed);
    if (result != 0) {
        fprintf(stderr, "Error: Failed to initialize sample generator.\n");
        udp_sender_cleanup(&sender);
        return 1;
    }

    uint8_t payload[HAB_PAYLOAD_SIZE];
    uint8_t packet[HAB_PACKET_SIZE];
    uint64_t send_attempts = 0;
    uint32_t consecutive_failures = 0;
    int fatal_error = 0;

    uint64_t start_ms = 0;
    if (get_monotonic_ms(&start_ms) != 0) {
        fprintf(stderr, "Error: Could not read monotonic system clock.\n");
        udp_sender_cleanup(&sender);
        return 1;
    }
    const uint64_t duration_ms = duration_seconds * 1000ULL;
    uint64_t next_progress_ms = start_ms + 1000ULL;

    printf("UDP sender initialized successfully.\n");
    printf("Sending until the configured duration expires (Ctrl+C to stop early)...\n\n");

    while (g_running) {
        uint64_t now_ms = 0;
        if (get_monotonic_ms(&now_ms) != 0) {
            fprintf(stderr, "Error: Monotonic clock read failed.\n");
            fatal_error = 1;
            break;
        }
        if (now_ms - start_ms >= duration_ms) {
            break;
        }

        result = sample_generator_fill_payload(&generator, payload);
        if (result != 0) {
            fprintf(stderr, "Error: Sample generator failed.\n");
            fatal_error = 1;
            break;
        }

        result = packet_builder_build(packet, sizeof(packet),
                                      test_header, HAB_HEADER_SIZE,
                                      payload, HAB_PAYLOAD_SIZE);
        if (result != PACKET_BUILDER_OK) {
            fprintf(stderr, "Error: Packet builder failed (code %d).\n", result);
            fatal_error = 1;
            break;
        }

        result = udp_sender_send(&sender, packet, HAB_PACKET_SIZE);
        send_attempts++;
        if (result == UDP_SENDER_OK) {
            consecutive_failures = 0;
        } else {
            consecutive_failures++;
            fprintf(stderr,
                    "Warning: Send failed (code %d), consecutive failures %u/%u.\n",
                    result, consecutive_failures, MAX_CONSECUTIVE_SEND_FAILURES);
            if (consecutive_failures >= MAX_CONSECUTIVE_SEND_FAILURES) {
                fprintf(stderr,
                        "Error: Reached %u consecutive send failures; stopping.\n",
                        MAX_CONSECUTIVE_SEND_FAILURES);
                fatal_error = 1;
                break;
            }
        }

        if (get_monotonic_ms(&now_ms) != 0) {
            fprintf(stderr, "Error: Monotonic clock read failed.\n");
            fatal_error = 1;
            break;
        }

        if (now_ms >= next_progress_ms) {
            udp_sender_stats_t progress_stats;
            if (udp_sender_get_stats(&sender, &progress_stats) == UDP_SENDER_OK) {
                printf("Elapsed: %llu s  Sent: %llu  Failed: %llu  Bytes: %llu\n",
                       (unsigned long long)((now_ms - start_ms) / 1000ULL),
                       (unsigned long long)progress_stats.packets_sent,
                       (unsigned long long)progress_stats.packets_failed,
                       (unsigned long long)progress_stats.bytes_transmitted);
                fflush(stdout);
            }
            next_progress_ms = now_ms + 1000ULL;
        }

        if (interval_value > 0ULL && g_running &&
            (now_ms - start_ms) < duration_ms) {
            uint64_t remaining_ms = duration_ms - (now_ms - start_ms);
            uint32_t delay_ms = (uint32_t)interval_value;
            if ((uint64_t)delay_ms > remaining_ms) {
                delay_ms = (uint32_t)remaining_ms;
            }
            if (sleep_ms(delay_ms) != 0) {
                fprintf(stderr, "Error: Packet pacing sleep failed.\n");
                fatal_error = 1;
                break;
            }
        }
    }

    udp_sender_stats_t final_stats;
    memset(&final_stats, 0, sizeof(final_stats));
    int stats_result = udp_sender_get_stats(&sender, &final_stats);
    if (stats_result != UDP_SENDER_OK) {
        fprintf(stderr, "Error: Could not retrieve final sender statistics (code %d).\n",
                stats_result);
        fatal_error = 1;
    }

    printf("\nTransmission stopped.\n");
    printf("Configured duration: %llu seconds\n",
           (unsigned long long)duration_seconds);
    printf("Send attempts:       %llu\n", (unsigned long long)send_attempts);
    printf("Packets sent:        %llu\n",
           (unsigned long long)final_stats.packets_sent);
    printf("Packets failed:      %llu\n",
           (unsigned long long)final_stats.packets_failed);
    printf("Bytes transmitted:   %llu\n",
           (unsigned long long)final_stats.bytes_transmitted);

    if (udp_sender_cleanup(&sender) != UDP_SENDER_OK) {
        fprintf(stderr, "Warning: UDP sender cleanup reported an error.\n");
        fatal_error = 1;
    }

    return fatal_error ? 1 : 0;
}
