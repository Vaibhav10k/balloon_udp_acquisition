#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "udp_sender.h"
#include "packet_format.h"

#ifdef _WIN32
    #include <winsock2.h>
    #include <ws2tcpip.h>
    #define CLOSESOCKET closesocket
    #define SOCKET_ERROR_VAL SOCKET_ERROR
    typedef int socklen_t;
#else
    #include <sys/socket.h>
    #include <netinet/in.h>
    #include <arpa/inet.h>
    #include <unistd.h>
    #include <errno.h>
    #define CLOSESOCKET close
    #define SOCKET_ERROR_VAL (-1)
    #define INVALID_SOCKET (-1)
    typedef int SOCKET;
#endif

/* Test configuration */
#define TEST_PORT 54321
#define TEST_IP "127.0.0.1"
#define TEST_DATAGRAM_SIZE UDP_SENDER_HAB_DATAGRAM_SIZE

/* Simple UDP receiver for loopback testing */
static SOCKET create_test_receiver(uint16_t port) {
    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) {
        return INVALID_SOCKET;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);

    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) == SOCKET_ERROR_VAL) {
        CLOSESOCKET(sock);
        return INVALID_SOCKET;
    }

    /* Set receive timeout to avoid indefinite hangs */
    struct timeval tv;
    tv.tv_sec = 2;
    tv.tv_usec = 0;
#ifdef _WIN32
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv));
#else
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif

    return sock;
}

static int receive_datagram(SOCKET sock, uint8_t *buffer, size_t buffer_size, size_t *received) {
    struct sockaddr_in from;
    socklen_t from_len = sizeof(from);

#ifdef _WIN32
    int result = recvfrom(sock, (char *)buffer, (int)buffer_size, 0,
                          (struct sockaddr *)&from, &from_len);
#else
    ssize_t result = recvfrom(sock, buffer, buffer_size, 0,
                              (struct sockaddr *)&from, &from_len);
#endif

    if (result == SOCKET_ERROR_VAL) {
        return -1;
    }

    *received = (size_t)result;
    return 0;
}

/* Deterministic test that forces sendto to fail by temporarily invalidating the socket.
 * This test works reliably on both Windows and POSIX systems. */
static int test_deterministic_send_failure(void) {
    udp_sender_t sender = UDP_SENDER_INITIALIZER;
    int result = udp_sender_init(&sender, TEST_IP, TEST_PORT);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: deterministic_send_failure - sender init failed\n");
        return 1;
    }

    /* Save the valid socket handle */
    udp_socket_t valid_socket = sender.socket;

    /* Temporarily invalidate the socket to force sendto failure */
    sender.socket = UDP_SOCKET_INVALID;

    uint8_t datagram[TEST_DATAGRAM_SIZE];
    memset(datagram, 0xFE, TEST_DATAGRAM_SIZE);

    /* Send should fail with SEND_FAILED */
    result = udp_sender_send(&sender, datagram, TEST_DATAGRAM_SIZE);
    if (result != UDP_SENDER_ERR_SEND_FAILED) {
        printf("FAIL: deterministic_send_failure - expected SEND_FAILED, got %d\n", result);
        /* Restore socket before cleanup */
        sender.socket = valid_socket;
        udp_sender_cleanup(&sender);
        return 1;
    }

    /* Verify stats: packets_failed == 1, packets_sent == 0, bytes_transmitted == 0 */
    udp_sender_stats_t stats;
    udp_sender_get_stats(&sender, &stats);
    if (stats.packets_sent != 0 || stats.packets_failed != 1 || stats.bytes_transmitted != 0) {
        printf("FAIL: deterministic_send_failure - stats wrong: sent=%llu failed=%llu bytes=%llu\n",
               (unsigned long long)stats.packets_sent,
               (unsigned long long)stats.packets_failed,
               (unsigned long long)stats.bytes_transmitted);
        /* Restore socket before cleanup */
        sender.socket = valid_socket;
        udp_sender_cleanup(&sender);
        return 1;
    }

    /* Restore the original socket handle before cleanup */
    sender.socket = valid_socket;

    /* Verify normal cleanup succeeds */
    result = udp_sender_cleanup(&sender);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: deterministic_send_failure - cleanup failed\n");
        return 1;
    }

    printf("PASS: deterministic_send_failure\n");
    return 0;
}

static int test_sender_initialization(void) {
    udp_sender_t sender = UDP_SENDER_INITIALIZER;
    int result = udp_sender_init(&sender, TEST_IP, TEST_PORT);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: sender_initialization returned %d\n", result);
        return 1;
    }

    if (!sender.initialized) {
        printf("FAIL: sender not marked as initialized\n");
        udp_sender_cleanup(&sender);
        return 1;
    }

    if (sender.socket == UDP_SOCKET_INVALID) {
        printf("FAIL: socket is invalid\n");
        udp_sender_cleanup(&sender);
        return 1;
    }

    result = udp_sender_cleanup(&sender);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: cleanup returned %d\n", result);
        return 1;
    }

    printf("PASS: sender_initialization\n");
    return 0;
}

static int test_invalid_ip_address(void) {
    udp_sender_t sender = UDP_SENDER_INITIALIZER;

    /* Invalid IP format */
    int result = udp_sender_init(&sender, "not.an.ip", TEST_PORT);
    if (result != UDP_SENDER_ERR_INVALID_ADDRESS) {
        printf("FAIL: invalid_ip_address returned %d expected %d\n", result, UDP_SENDER_ERR_INVALID_ADDRESS);
        return 1;
    }

    /* Out of range octets */
    result = udp_sender_init(&sender, "999.999.999.999", TEST_PORT);
    if (result != UDP_SENDER_ERR_INVALID_ADDRESS) {
        printf("FAIL: invalid_ip_address (range) returned %d\n", result);
        return 1;
    }

    /* Empty string */
    result = udp_sender_init(&sender, "", TEST_PORT);
    if (result != UDP_SENDER_ERR_INVALID_ADDRESS) {
        printf("FAIL: invalid_ip_address (empty) returned %d\n", result);
        return 1;
    }

    /* IPv6 address should fail */
    result = udp_sender_init(&sender, "::1", TEST_PORT);
    if (result != UDP_SENDER_ERR_INVALID_ADDRESS) {
        printf("FAIL: invalid_ip_address (IPv6) returned %d\n", result);
        return 1;
    }

    printf("PASS: invalid_ip_address\n");
    return 0;
}

static int test_invalid_port(void) {
    udp_sender_t sender = UDP_SENDER_INITIALIZER;

    /* Port 0 is invalid */
    int result = udp_sender_init(&sender, TEST_IP, 0);
    if (result != UDP_SENDER_ERR_INVALID_PORT) {
        printf("FAIL: invalid_port returned %d expected %d\n", result, UDP_SENDER_ERR_INVALID_PORT);
        return 1;
    }

    printf("PASS: invalid_port\n");
    return 0;
}

static int test_null_pointer_handling(void) {
    udp_sender_t sender = UDP_SENDER_INITIALIZER;

    /* NULL sender */
    int result = udp_sender_init(NULL, TEST_IP, TEST_PORT);
    if (result != UDP_SENDER_ERR_NULL_POINTER) {
        printf("FAIL: null sender init returned %d\n", result);
        return 1;
    }

    /* Initialize first */
    result = udp_sender_init(&sender, TEST_IP, TEST_PORT);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: init for null test failed\n");
        return 1;
    }

    /* NULL datagram */
    result = udp_sender_send(&sender, NULL, TEST_DATAGRAM_SIZE);
    if (result != UDP_SENDER_ERR_NULL_POINTER) {
        printf("FAIL: null datagram send returned %d\n", result);
        udp_sender_cleanup(&sender);
        return 1;
    }

    /* NULL stats */
    result = udp_sender_get_stats(&sender, NULL);
    if (result != UDP_SENDER_ERR_NULL_POINTER) {
        printf("FAIL: null stats get returned %d\n", result);
        udp_sender_cleanup(&sender);
        return 1;
    }

    /* NULL cleanup */
    result = udp_sender_cleanup(NULL);
    if (result != UDP_SENDER_ERR_NULL_POINTER) {
        printf("FAIL: null cleanup returned %d\n", result);
        return 1;
    }

    /* Clean up properly */
    udp_sender_cleanup(&sender);

    printf("PASS: null_pointer_handling\n");
    return 0;
}

static int test_wrong_datagram_size(void) {
    udp_sender_t sender = UDP_SENDER_INITIALIZER;
    int result = udp_sender_init(&sender, TEST_IP, TEST_PORT);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: init failed\n");
        return 1;
    }

    uint8_t buffer[TEST_DATAGRAM_SIZE];

    /* Too short */
    result = udp_sender_send(&sender, buffer, TEST_DATAGRAM_SIZE - 1);
    if (result != UDP_SENDER_ERR_WRONG_DATAGRAM_SIZE) {
        printf("FAIL: wrong_datagram_size (short) returned %d\n", result);
        udp_sender_cleanup(&sender);
        return 1;
    }

    /* Too long */
    result = udp_sender_send(&sender, buffer, TEST_DATAGRAM_SIZE + 1);
    if (result != UDP_SENDER_ERR_WRONG_DATAGRAM_SIZE) {
        printf("FAIL: wrong_datagram_size (long) returned %d\n", result);
        udp_sender_cleanup(&sender);
        return 1;
    }

    /* Zero length */
    result = udp_sender_send(&sender, buffer, 0);
    if (result != UDP_SENDER_ERR_WRONG_DATAGRAM_SIZE) {
        printf("FAIL: wrong_datagram_size (zero) returned %d\n", result);
        udp_sender_cleanup(&sender);
        return 1;
    }

    /* Invalid API calls should NOT increment packets_failed */
    udp_sender_stats_t stats;
    udp_sender_get_stats(&sender, &stats);
    if (stats.packets_failed != 0) {
        printf("FAIL: wrong_datagram_size - invalid API calls should not increment packets_failed (got %llu)\n",
               (unsigned long long)stats.packets_failed);
        udp_sender_cleanup(&sender);
        return 1;
    }

    udp_sender_cleanup(&sender);
    printf("PASS: wrong_datagram_size\n");
    return 0;
}

static int test_not_initialized(void) {
    udp_sender_t sender = UDP_SENDER_INITIALIZER;
    uint8_t buffer[TEST_DATAGRAM_SIZE];

    int result = udp_sender_send(&sender, buffer, TEST_DATAGRAM_SIZE);
    if (result != UDP_SENDER_ERR_NOT_INITIALIZED) {
        printf("FAIL: not_initialized returned %d\n", result);
        return 1;
    }

    /* Not initialized should not increment packets_failed */
    udp_sender_stats_t stats;
    udp_sender_get_stats(&sender, &stats);
    if (stats.packets_failed != 0) {
        printf("FAIL: not_initialized - invalid API call should not increment packets_failed\n");
        return 1;
    }

    printf("PASS: not_initialized\n");
    return 0;
}

static int test_successful_transmission(void) {
    /* Create test receiver */
    SOCKET receiver = create_test_receiver(TEST_PORT);
    if (receiver == INVALID_SOCKET) {
        printf("FAIL: successful_transmission - could not create receiver\n");
        return 1;
    }

    udp_sender_t sender = UDP_SENDER_INITIALIZER;
    int result = udp_sender_init(&sender, TEST_IP, TEST_PORT);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: successful_transmission - sender init failed\n");
        CLOSESOCKET(receiver);
        return 1;
    }

    /* Prepare test datagram with known pattern */
    uint8_t datagram[TEST_DATAGRAM_SIZE];
    for (size_t i = 0; i < TEST_DATAGRAM_SIZE; i++) {
        datagram[i] = (uint8_t)(i & 0xFF);
    }

    /* Send */
    result = udp_sender_send(&sender, datagram, TEST_DATAGRAM_SIZE);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: successful_transmission - send returned %d\n", result);
        CLOSESOCKET(receiver);
        udp_sender_cleanup(&sender);
        return 1;
    }

    /* Receive */
    uint8_t received[TEST_DATAGRAM_SIZE];
    size_t received_len;
    result = receive_datagram(receiver, received, sizeof(received), &received_len);
    if (result != 0) {
        printf("FAIL: successful_transmission - receive failed\n");
        CLOSESOCKET(receiver);
        udp_sender_cleanup(&sender);
        return 1;
    }

    if (received_len != TEST_DATAGRAM_SIZE) {
        printf("FAIL: successful_transmission - wrong size received: %zu\n", received_len);
        CLOSESOCKET(receiver);
        udp_sender_cleanup(&sender);
        return 1;
    }

    if (memcmp(datagram, received, TEST_DATAGRAM_SIZE) != 0) {
        printf("FAIL: successful_transmission - data mismatch\n");
        CLOSESOCKET(receiver);
        udp_sender_cleanup(&sender);
        return 1;
    }

    /* Check stats */
    udp_sender_stats_t stats;
    udp_sender_get_stats(&sender, &stats);
    if (stats.packets_sent != 1 || stats.packets_failed != 0 || stats.bytes_transmitted != TEST_DATAGRAM_SIZE) {
        printf("FAIL: successful_transmission - stats mismatch: sent=%llu failed=%llu bytes=%llu\n",
               (unsigned long long)stats.packets_sent,
               (unsigned long long)stats.packets_failed,
               (unsigned long long)stats.bytes_transmitted);
        CLOSESOCKET(receiver);
        udp_sender_cleanup(&sender);
        return 1;
    }

    CLOSESOCKET(receiver);
    udp_sender_cleanup(&sender);
    printf("PASS: successful_transmission\n");
    return 0;
}

static int test_exact_datagram_length(void) {
    SOCKET receiver = create_test_receiver(TEST_PORT + 1);
    if (receiver == INVALID_SOCKET) {
        printf("FAIL: exact_datagram_length - could not create receiver\n");
        return 1;
    }

    udp_sender_t sender = UDP_SENDER_INITIALIZER;
    int result = udp_sender_init(&sender, TEST_IP, TEST_PORT + 1);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: exact_datagram_length - sender init failed\n");
        CLOSESOCKET(receiver);
        return 1;
    }

    uint8_t datagram[TEST_DATAGRAM_SIZE];
    memset(datagram, 0xAA, TEST_DATAGRAM_SIZE);

    result = udp_sender_send(&sender, datagram, TEST_DATAGRAM_SIZE);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: exact_datagram_length - send failed\n");
        CLOSESOCKET(receiver);
        udp_sender_cleanup(&sender);
        return 1;
    }

    uint8_t received[TEST_DATAGRAM_SIZE];
    size_t received_len;
    result = receive_datagram(receiver, received, sizeof(received), &received_len);
    if (result != 0) {
        printf("FAIL: exact_datagram_length - receive failed\n");
        CLOSESOCKET(receiver);
        udp_sender_cleanup(&sender);
        return 1;
    }

    if (received_len != TEST_DATAGRAM_SIZE) {
        printf("FAIL: exact_datagram_length - received %zu bytes, expected %u\n", received_len, TEST_DATAGRAM_SIZE);
        CLOSESOCKET(receiver);
        udp_sender_cleanup(&sender);
        return 1;
    }

    CLOSESOCKET(receiver);
    udp_sender_cleanup(&sender);
    printf("PASS: exact_datagram_length\n");
    return 0;
}

static int test_byte_integrity(void) {
    SOCKET receiver = create_test_receiver(TEST_PORT + 2);
    if (receiver == INVALID_SOCKET) {
        printf("FAIL: byte_integrity - could not create receiver\n");
        return 1;
    }

    udp_sender_t sender = UDP_SENDER_INITIALIZER;
    int result = udp_sender_init(&sender, TEST_IP, TEST_PORT + 2);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: byte_integrity - sender init failed\n");
        CLOSESOCKET(receiver);
        return 1;
    }

    /* Create datagram with unique pattern at every byte */
    uint8_t datagram[TEST_DATAGRAM_SIZE];
    for (size_t i = 0; i < TEST_DATAGRAM_SIZE; i++) {
        datagram[i] = (uint8_t)((i * 31 + 17) & 0xFF);
    }

    result = udp_sender_send(&sender, datagram, TEST_DATAGRAM_SIZE);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: byte_integrity - send failed\n");
        CLOSESOCKET(receiver);
        udp_sender_cleanup(&sender);
        return 1;
    }

    uint8_t received[TEST_DATAGRAM_SIZE];
    size_t received_len;
    result = receive_datagram(receiver, received, sizeof(received), &received_len);
    if (result != 0) {
        printf("FAIL: byte_integrity - receive failed\n");
        CLOSESOCKET(receiver);
        udp_sender_cleanup(&sender);
        return 1;
    }

    if (received_len != TEST_DATAGRAM_SIZE || memcmp(datagram, received, TEST_DATAGRAM_SIZE) != 0) {
        printf("FAIL: byte_integrity - byte-for-byte mismatch\n");
        for (size_t i = 0; i < TEST_DATAGRAM_SIZE; i++) {
            if (datagram[i] != received[i]) {
                printf("  Mismatch at byte %zu: sent 0x%02X, received 0x%02X\n", i, datagram[i], received[i]);
                break;
            }
        }
        CLOSESOCKET(receiver);
        udp_sender_cleanup(&sender);
        return 1;
    }

    CLOSESOCKET(receiver);
    udp_sender_cleanup(&sender);
    printf("PASS: byte_integrity\n");
    return 0;
}

static int test_repeated_transmission(void) {
    SOCKET receiver = create_test_receiver(TEST_PORT + 3);
    if (receiver == INVALID_SOCKET) {
        printf("FAIL: repeated_transmission - could not create receiver\n");
        return 1;
    }

    udp_sender_t sender = UDP_SENDER_INITIALIZER;
    int result = udp_sender_init(&sender, TEST_IP, TEST_PORT + 3);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: repeated_transmission - sender init failed\n");
        CLOSESOCKET(receiver);
        return 1;
    }

    const int num_packets = 20;
    uint8_t datagram[TEST_DATAGRAM_SIZE];
    uint8_t received[TEST_DATAGRAM_SIZE];
    size_t received_len;

    for (int i = 0; i < num_packets; i++) {
        /* Unique pattern per packet */
        for (size_t j = 0; j < TEST_DATAGRAM_SIZE; j++) {
            datagram[j] = (uint8_t)((i * 256 + j) & 0xFF);
        }

        result = udp_sender_send(&sender, datagram, TEST_DATAGRAM_SIZE);
        if (result != UDP_SENDER_OK) {
            printf("FAIL: repeated_transmission - send %d failed\n", i);
            CLOSESOCKET(receiver);
            udp_sender_cleanup(&sender);
            return 1;
        }

        result = receive_datagram(receiver, received, sizeof(received), &received_len);
        if (result != 0 || received_len != TEST_DATAGRAM_SIZE || memcmp(datagram, received, TEST_DATAGRAM_SIZE) != 0) {
            printf("FAIL: repeated_transmission - packet %d mismatch\n", i);
            CLOSESOCKET(receiver);
            udp_sender_cleanup(&sender);
            return 1;
        }
    }

    /* Check stats */
    udp_sender_stats_t stats;
    udp_sender_get_stats(&sender, &stats);
    if (stats.packets_sent != num_packets || stats.packets_failed != 0 || stats.bytes_transmitted != (uint64_t)num_packets * TEST_DATAGRAM_SIZE) {
        printf("FAIL: repeated_transmission - stats mismatch\n");
        CLOSESOCKET(receiver);
        udp_sender_cleanup(&sender);
        return 1;
    }

    CLOSESOCKET(receiver);
    udp_sender_cleanup(&sender);
    printf("PASS: repeated_transmission\n");
    return 0;
}

static int test_statistics_correctness(void) {
    SOCKET receiver = create_test_receiver(TEST_PORT + 4);
    if (receiver == INVALID_SOCKET) {
        printf("FAIL: statistics_correctness - could not create receiver\n");
        return 1;
    }

    udp_sender_t sender = UDP_SENDER_INITIALIZER;
    int result = udp_sender_init(&sender, TEST_IP, TEST_PORT + 4);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: statistics_correctness - sender init failed\n");
        CLOSESOCKET(receiver);
        return 1;
    }

    uint8_t datagram[TEST_DATAGRAM_SIZE];
    memset(datagram, 0x55, TEST_DATAGRAM_SIZE);

    /* Send 5 successful packets */
    for (int i = 0; i < 5; i++) {
        result = udp_sender_send(&sender, datagram, TEST_DATAGRAM_SIZE);
        if (result != UDP_SENDER_OK) {
            printf("FAIL: statistics_correctness - send %d failed\n", i);
            CLOSESOCKET(receiver);
            udp_sender_cleanup(&sender);
            return 1;
        }
    }

    /* Drain receiver */
    uint8_t dummy[TEST_DATAGRAM_SIZE];
    size_t dummy_len;
    for (int i = 0; i < 5; i++) {
        receive_datagram(receiver, dummy, sizeof(dummy), &dummy_len);
    }

    /* Check intermediate stats */
    udp_sender_stats_t stats;
    udp_sender_get_stats(&sender, &stats);
    if (stats.packets_sent != 5 || stats.packets_failed != 0 || stats.bytes_transmitted != 5 * TEST_DATAGRAM_SIZE) {
        printf("FAIL: statistics_correctness - intermediate stats wrong\n");
        CLOSESOCKET(receiver);
        udp_sender_cleanup(&sender);
        return 1;
    }

    /* Trigger a failure by using wrong size (won't actually send) */
    result = udp_sender_send(&sender, datagram, TEST_DATAGRAM_SIZE - 1);
    if (result != UDP_SENDER_ERR_WRONG_DATAGRAM_SIZE) {
        printf("FAIL: statistics_correctness - wrong size should fail\n");
        CLOSESOCKET(receiver);
        udp_sender_cleanup(&sender);
        return 1;
    }

    /* Check final stats - validation errors should NOT increment packets_failed */
    udp_sender_get_stats(&sender, &stats);
    if (stats.packets_sent != 5 || stats.packets_failed != 0 || stats.bytes_transmitted != 5 * TEST_DATAGRAM_SIZE) {
        printf("FAIL: statistics_correctness - final stats wrong: sent=%llu failed=%llu bytes=%llu\n",
               (unsigned long long)stats.packets_sent,
               (unsigned long long)stats.packets_failed,
               (unsigned long long)stats.bytes_transmitted);
        CLOSESOCKET(receiver);
        udp_sender_cleanup(&sender);
        return 1;
    }

    CLOSESOCKET(receiver);
    udp_sender_cleanup(&sender);
    printf("PASS: statistics_correctness\n");
    return 0;
}

static int test_cleanup(void) {
    udp_sender_t sender = UDP_SENDER_INITIALIZER;
    int result = udp_sender_init(&sender, TEST_IP, TEST_PORT + 5);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: cleanup - init failed\n");
        return 1;
    }

    /* Verify initialized */
    if (!sender.initialized || sender.socket == UDP_SOCKET_INVALID) {
        printf("FAIL: cleanup - sender not properly initialized\n");
        udp_sender_cleanup(&sender);
        return 1;
    }

    /* Cleanup once */
    result = udp_sender_cleanup(&sender);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: cleanup - first cleanup failed\n");
        return 1;
    }

    if (sender.initialized || sender.socket != UDP_SOCKET_INVALID) {
        printf("FAIL: cleanup - sender not marked as cleaned up\n");
        return 1;
    }

    /* Cleanup again (should be safe) */
    result = udp_sender_cleanup(&sender);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: cleanup - second cleanup failed\n");
        return 1;
    }

    /* Cleanup uninitialized sender */
    udp_sender_t sender2 = UDP_SENDER_INITIALIZER;
    result = udp_sender_cleanup(&sender2);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: cleanup - uninitialized cleanup failed\n");
        return 1;
    }

    printf("PASS: cleanup\n");
    return 0;
}

static int test_cleanup_after_failure(void) {
    udp_sender_t sender = UDP_SENDER_INITIALIZER;
    int result = udp_sender_init(&sender, TEST_IP, TEST_PORT + 6);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: cleanup_after_failure - init failed\n");
        return 1;
    }

    uint8_t datagram[TEST_DATAGRAM_SIZE];
    memset(datagram, 0x42, TEST_DATAGRAM_SIZE);

    /* Send a few packets */
    for (int i = 0; i < 3; i++) {
        udp_sender_send(&sender, datagram, TEST_DATAGRAM_SIZE);
    }

    /* Trigger validation error */
    udp_sender_send(&sender, datagram, 100); /* Wrong size */

    /* Cleanup should still work */
    result = udp_sender_cleanup(&sender);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: cleanup_after_failure - cleanup returned %d\n", result);
        return 1;
    }

    if (sender.initialized) {
        printf("FAIL: cleanup_after_failure - sender still initialized\n");
        return 1;
    }

    /* Stats should be accessible after cleanup */
    udp_sender_stats_t stats;
    result = udp_sender_get_stats(&sender, &stats);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: cleanup_after_failure - get_stats after cleanup failed\n");
        return 1;
    }
    if (stats.packets_sent != 3 || stats.packets_failed != 0) {
        printf("FAIL: cleanup_after_failure - stats not preserved after cleanup\n");
        return 1;
    }

    printf("PASS: cleanup_after_failure\n");
    return 0;
}

static int test_already_initialized(void) {
    udp_sender_t sender = UDP_SENDER_INITIALIZER;
    int result = udp_sender_init(&sender, TEST_IP, TEST_PORT + 7);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: already_initialized - first init failed\n");
        return 1;
    }

    /* Try to initialize again without cleanup */
    result = udp_sender_init(&sender, TEST_IP, TEST_PORT + 8);
    if (result != UDP_SENDER_ERR_ALREADY_INITIALIZED) {
        printf("FAIL: already_initialized - expected ERR_ALREADY_INITIALIZED, got %d\n", result);
        udp_sender_cleanup(&sender);
        return 1;
    }

    /* Original sender should still be valid */
    uint8_t datagram[TEST_DATAGRAM_SIZE];
    memset(datagram, 0x33, TEST_DATAGRAM_SIZE);
    result = udp_sender_send(&sender, datagram, TEST_DATAGRAM_SIZE);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: already_initialized - original sender broken\n");
        udp_sender_cleanup(&sender);
        return 1;
    }

    udp_sender_cleanup(&sender);
    printf("PASS: already_initialized\n");
    return 0;
}

static int test_multiple_contexts_windows(void) {
    udp_sender_t sender1 = UDP_SENDER_INITIALIZER, sender2 = UDP_SENDER_INITIALIZER;
    int result = udp_sender_init(&sender1, TEST_IP, TEST_PORT + 9);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: multiple_contexts - sender1 init failed\n");
        return 1;
    }

    result = udp_sender_init(&sender2, TEST_IP, TEST_PORT + 10);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: multiple_contexts - sender2 init failed\n");
        udp_sender_cleanup(&sender1);
        return 1;
    }

    /* Both should be initialized */
    if (!sender1.initialized || !sender2.initialized) {
        printf("FAIL: multiple_contexts - not both initialized\n");
        udp_sender_cleanup(&sender1);
        udp_sender_cleanup(&sender2);
        return 1;
    }

    /* Both should have valid sockets */
    if (sender1.socket == UDP_SOCKET_INVALID || sender2.socket == UDP_SOCKET_INVALID) {
        printf("FAIL: multiple_contexts - invalid socket\n");
        udp_sender_cleanup(&sender1);
        udp_sender_cleanup(&sender2);
        return 1;
    }

    /* Cleanup sender1 */
    result = udp_sender_cleanup(&sender1);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: multiple_contexts - sender1 cleanup failed\n");
        udp_sender_cleanup(&sender2);
        return 1;
    }

    /* sender2 should still work */
    if (!sender2.initialized || sender2.socket == UDP_SOCKET_INVALID) {
        printf("FAIL: multiple_contexts - sender2 disrupted by sender1 cleanup\n");
        udp_sender_cleanup(&sender2);
        return 1;
    }

    /* Send with sender2 to verify it still works */
    uint8_t datagram[TEST_DATAGRAM_SIZE];
    memset(datagram, 0x77, TEST_DATAGRAM_SIZE);
    result = udp_sender_send(&sender2, datagram, TEST_DATAGRAM_SIZE);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: multiple_contexts - sender2 send failed after sender1 cleanup\n");
        udp_sender_cleanup(&sender2);
        return 1;
    }

    udp_sender_cleanup(&sender2);
    printf("PASS: multiple_contexts_windows\n");
    return 0;
}

static int test_successful_sends_do_not_increment_failed(void) {
    /* This test verifies that successful sends increment packets_sent and NOT packets_failed. */
    SOCKET receiver = create_test_receiver(TEST_PORT + 11);
    if (receiver == INVALID_SOCKET) {
        printf("FAIL: successful_sends_do_not_increment_failed - could not create receiver\n");
        return 1;
    }

    udp_sender_t sender = UDP_SENDER_INITIALIZER;
    int result = udp_sender_init(&sender, TEST_IP, TEST_PORT + 11);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: successful_sends_do_not_increment_failed - sender init failed\n");
        CLOSESOCKET(receiver);
        return 1;
    }

    uint8_t datagram[TEST_DATAGRAM_SIZE];
    memset(datagram, 0x88, TEST_DATAGRAM_SIZE);

    /* Send 3 packets successfully */
    for (int i = 0; i < 3; i++) {
        result = udp_sender_send(&sender, datagram, TEST_DATAGRAM_SIZE);
        if (result != UDP_SENDER_OK) {
            printf("FAIL: successful_sends_do_not_increment_failed - send %d failed\n", i);
            CLOSESOCKET(receiver);
            udp_sender_cleanup(&sender);
            return 1;
        }
    }

    /* Drain receiver */
    uint8_t dummy[TEST_DATAGRAM_SIZE];
    size_t dummy_len;
    for (int i = 0; i < 3; i++) {
        receive_datagram(receiver, dummy, sizeof(dummy), &dummy_len);
    }

    udp_sender_stats_t stats;
    udp_sender_get_stats(&sender, &stats);
    if (stats.packets_sent != 3 || stats.packets_failed != 0) {
        printf("FAIL: successful_sends_do_not_increment_failed - stats: sent=%llu failed=%llu\n",
               (unsigned long long)stats.packets_sent,
               (unsigned long long)stats.packets_failed);
        CLOSESOCKET(receiver);
        udp_sender_cleanup(&sender);
        return 1;
    }

    CLOSESOCKET(receiver);
    udp_sender_cleanup(&sender);
    printf("PASS: successful_sends_do_not_increment_failed\n");
    return 0;
}

static int test_get_stats_after_cleanup(void) {
    udp_sender_t sender = UDP_SENDER_INITIALIZER;
    int result = udp_sender_init(&sender, TEST_IP, TEST_PORT + 12);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: get_stats_after_cleanup - init failed\n");
        return 1;
    }

    uint8_t datagram[TEST_DATAGRAM_SIZE];
    memset(datagram, 0x99, TEST_DATAGRAM_SIZE);

    result = udp_sender_send(&sender, datagram, TEST_DATAGRAM_SIZE);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: get_stats_after_cleanup - send failed\n");
        udp_sender_cleanup(&sender);
        return 1;
    }

    udp_sender_stats_t stats_before;
    udp_sender_get_stats(&sender, &stats_before);

    udp_sender_cleanup(&sender);

    udp_sender_stats_t stats_after;
    result = udp_sender_get_stats(&sender, &stats_after);
    if (result != UDP_SENDER_OK) {
        printf("FAIL: get_stats_after_cleanup - get_stats after cleanup failed\n");
        return 1;
    }

    if (stats_before.packets_sent != stats_after.packets_sent ||
        stats_before.packets_failed != stats_after.packets_failed ||
        stats_before.bytes_transmitted != stats_after.bytes_transmitted) {
        printf("FAIL: get_stats_after_cleanup - stats not preserved\n");
        return 1;
    }

    printf("PASS: get_stats_after_cleanup\n");
    return 0;
}

int main(void) {
    int failed = 0;

    printf("UDP Sender Tests\n");
    printf("================\n\n");

    /* Initialize Winsock on Windows for the test receiver */
#ifdef _WIN32
    WSADATA wsa_data;
    if (WSAStartup(MAKEWORD(2, 2), &wsa_data) != 0) {
        printf("FAIL: WSAStartup failed\n");
        return 1;
    }
#endif

    failed += test_sender_initialization();
    failed += test_invalid_ip_address();
    failed += test_invalid_port();
    failed += test_null_pointer_handling();
    failed += test_wrong_datagram_size();
    failed += test_not_initialized();
    failed += test_successful_transmission();
    failed += test_exact_datagram_length();
    failed += test_byte_integrity();
    failed += test_repeated_transmission();
    failed += test_statistics_correctness();
    failed += test_cleanup();
    failed += test_cleanup_after_failure();
    failed += test_already_initialized();
    failed += test_multiple_contexts_windows();
    failed += test_successful_sends_do_not_increment_failed();
    failed += test_deterministic_send_failure();
    failed += test_get_stats_after_cleanup();

#ifdef _WIN32
    WSACleanup();
#endif

    printf("\n================\n");
    if (failed == 0) {
        printf("All tests PASSED\n");
        return 0;
    } else {
        printf("%d test(s) FAILED\n", failed);
        return 1;
    }
}