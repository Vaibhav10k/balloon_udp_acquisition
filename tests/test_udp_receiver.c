#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "udp_receiver.h"
#include "packet_format.h"

#ifdef _WIN32
    #include <winsock2.h>
    #include <ws2tcpip.h>
    #define CLOSESOCKET closesocket
    #define SOCKET_ERROR_VAL SOCKET_ERROR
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
#define TEST_DATAGRAM_SIZE UDP_RECEIVER_HAB_DATAGRAM_SIZE

/* Simple UDP sender for loopback testing */
static SOCKET create_test_sender(void) {
    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) {
        return INVALID_SOCKET;
    }
    return sock;
}

static int send_datagram(SOCKET sock, const char *ip, uint16_t port, const uint8_t *data, size_t len) {
    struct sockaddr_in dest;
    memset(&dest, 0, sizeof(dest));
    dest.sin_family = AF_INET;
    dest.sin_port = htons(port);
#ifdef _WIN32
    dest.sin_addr.s_addr = inet_addr(ip);
#else
    if (inet_pton(AF_INET, ip, &dest.sin_addr) != 1) {
        return -1;
    }
#endif

#ifdef _WIN32
    int result = sendto(sock, (const char *)data, (int)len, 0,
                        (const struct sockaddr *)&dest, sizeof(dest));
#else
    ssize_t result = sendto(sock, data, len, 0,
                            (const struct sockaddr *)&dest, sizeof(dest));
#endif

    if (result == SOCKET_ERROR_VAL || result < 0 || (size_t)result != len) {
        return -1;
    }
    return 0;
}

static int test_receiver_initialization(void) {
    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: receiver_initialization returned %d\n", result);
        return 1;
    }

    if (!receiver.initialized) {
        printf("FAIL: receiver not marked as initialized\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    if (receiver.socket == UDP_SOCKET_INVALID) {
        printf("FAIL: socket is invalid\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    result = udp_receiver_cleanup(&receiver);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: cleanup returned %d\n", result);
        return 1;
    }

    printf("PASS: receiver_initialization\n");
    return 0;
}

static int test_invalid_ipv4_address(void) {
    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;

    /* Invalid IP format */
    int result = udp_receiver_init(&receiver, "not.an.ip", TEST_PORT);
    if (result != UDP_RECEIVER_ERR_INVALID_ADDRESS) {
        printf("FAIL: invalid_ipv4_address returned %d expected %d\n", result, UDP_RECEIVER_ERR_INVALID_ADDRESS);
        return 1;
    }

    /* Out of range octets */
    result = udp_receiver_init(&receiver, "999.999.999.999", TEST_PORT);
    if (result != UDP_RECEIVER_ERR_INVALID_ADDRESS) {
        printf("FAIL: invalid_ipv4_address (range) returned %d\n", result);
        return 1;
    }

    /* Empty string */
    result = udp_receiver_init(&receiver, "", TEST_PORT);
    if (result != UDP_RECEIVER_ERR_INVALID_ADDRESS) {
        printf("FAIL: invalid_ipv4_address (empty) returned %d\n", result);
        return 1;
    }

    /* IPv6 address should fail */
    result = udp_receiver_init(&receiver, "::1", TEST_PORT);
    if (result != UDP_RECEIVER_ERR_INVALID_ADDRESS) {
        printf("FAIL: invalid_ipv4_address (IPv6) returned %d\n", result);
        return 1;
    }

    printf("PASS: invalid_ipv4_address\n");
    return 0;
}

static int test_port_zero_allowed(void) {
    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;

    /* Port 0 is allowed for ephemeral binding */
    int result = udp_receiver_init(&receiver, TEST_IP, 0);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: port_zero_allowed - port 0 should be valid (ephemeral)\n");
        return 1;
    }
    result = udp_receiver_cleanup(&receiver);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: port_zero_allowed - cleanup failed\n");
        return 1;
    }

    printf("PASS: port_zero_allowed\n");
    return 0;
}

static int test_ephemeral_port_binding(void) {
    /* Test that port 0 binds successfully and returns a valid nonzero port */
    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int init_result = udp_receiver_init(&receiver, TEST_IP, 0);  /* Ephemeral port */
    if (init_result != UDP_RECEIVER_OK) {
        printf("FAIL: ephemeral_port_binding - init failed\n");
        return 1;
    }

    uint16_t port;
    int port_result = udp_receiver_get_bound_port(&receiver, &port);
    if (port_result != UDP_RECEIVER_OK) {
        printf("FAIL: ephemeral_port_binding - get_bound_port failed\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    if (port == 0) {
        printf("FAIL: ephemeral_port_binding - got port 0\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* Verify we can actually receive on the ephemeral port */
    SOCKET sender = create_test_sender();
    if (sender == INVALID_SOCKET) {
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    uint8_t datagram[TEST_DATAGRAM_SIZE];
    memset(datagram, 0x42, TEST_DATAGRAM_SIZE);
    int send_result = send_datagram(sender, TEST_IP, port, datagram, TEST_DATAGRAM_SIZE);
    if (send_result != 0) {
        printf("FAIL: ephemeral_port_binding - send failed\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }
    CLOSESOCKET(sender);

    uint8_t received[TEST_DATAGRAM_SIZE];
    size_t received_len;
    int recv_result = udp_receiver_receive(&receiver, 2000, received, &received_len);
    if (recv_result != UDP_RECEIVER_OK || received_len != TEST_DATAGRAM_SIZE ||
        memcmp(datagram, received, TEST_DATAGRAM_SIZE) != 0) {
        printf("FAIL: ephemeral_port_binding - receive or data validation failed\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    recv_result = udp_receiver_cleanup(&receiver);
    if (recv_result != UDP_RECEIVER_OK) {
        printf("FAIL: ephemeral_port_binding - cleanup failed\n");
        return 1;
    }
    printf("PASS: ephemeral_port_binding\n");
    return 0;
}

static int test_null_pointer_handling(void) {
    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;

    /* NULL receiver */
    int result = udp_receiver_init(NULL, TEST_IP, TEST_PORT);
    if (result != UDP_RECEIVER_ERR_NULL_POINTER) {
        printf("FAIL: null receiver init returned %d\n", result);
        return 1;
    }

    /* Initialize first */
    result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: init for null test failed\n");
        return 1;
    }

    /* NULL out_data */
    uint8_t buffer[TEST_DATAGRAM_SIZE];
    size_t len;
    result = udp_receiver_receive(&receiver, 100, NULL, &len);
    if (result != UDP_RECEIVER_ERR_NULL_POINTER) {
        printf("FAIL: null out_data returned %d\n", result);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* NULL out_length */
    result = udp_receiver_receive(&receiver, 100, buffer, NULL);
    if (result != UDP_RECEIVER_ERR_NULL_POINTER) {
        printf("FAIL: null out_length returned %d\n", result);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* NULL stats */
    result = udp_receiver_get_stats(&receiver, NULL);
    if (result != UDP_RECEIVER_ERR_NULL_POINTER) {
        printf("FAIL: null stats get returned %d\n", result);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* NULL cleanup */
    result = udp_receiver_cleanup(NULL);
    if (result != UDP_RECEIVER_ERR_NULL_POINTER) {
        printf("FAIL: null cleanup returned %d\n", result);
        return 1;
    }

    /* Clean up properly */
    udp_receiver_cleanup(&receiver);

    printf("PASS: null_pointer_handling\n");
    return 0;
}

static int test_successful_1042_reception(void) {
    /* Create test sender */
    SOCKET sender = create_test_sender();
    if (sender == INVALID_SOCKET) {
        printf("FAIL: successful_1042_reception - could not create sender\n");
        return 1;
    }

    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: successful_1042_reception - receiver init failed\n");
        CLOSESOCKET(sender);
        return 1;
    }

    /* Prepare test datagram with known pattern */
    uint8_t datagram[TEST_DATAGRAM_SIZE];
    for (size_t i = 0; i < TEST_DATAGRAM_SIZE; i++) {
        datagram[i] = (uint8_t)(i & 0xFF);
    }

    /* Send */
    result = send_datagram(sender, TEST_IP, TEST_PORT, datagram, TEST_DATAGRAM_SIZE);
    if (result != 0) {
        printf("FAIL: successful_1042_reception - send failed\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* Receive */
    uint8_t received[TEST_DATAGRAM_SIZE];
    size_t received_len;
    result = udp_receiver_receive(&receiver, 2000, received, &received_len);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: successful_1042_reception - receive returned %d\n", result);
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    if (received_len != TEST_DATAGRAM_SIZE) {
        printf("FAIL: successful_1042_reception - wrong size: %zu\n", received_len);
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    if (memcmp(datagram, received, TEST_DATAGRAM_SIZE) != 0) {
        printf("FAIL: successful_1042_reception - data mismatch\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* Check stats */
    udp_receiver_stats_t stats;
    result = udp_receiver_get_stats(&receiver, &stats);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: successful_1042_reception - get_stats failed\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }
    if (stats.valid_packets != 1 || stats.invalid_size_packets != 0 || stats.receive_errors != 0 ||
        stats.datagrams_received != 1 || stats.bytes_received != TEST_DATAGRAM_SIZE) {
        printf("FAIL: successful_1042_reception - stats mismatch\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    CLOSESOCKET(sender);
    udp_receiver_cleanup(&receiver);
    printf("PASS: successful_1042_reception\n");
    return 0;
}

static int test_exact_datagram_length(void) {
    SOCKET sender = create_test_sender();
    if (sender == INVALID_SOCKET) {
        printf("FAIL: exact_datagram_length - could not create sender\n");
        return 1;
    }

    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT + 1);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: exact_datagram_length - receiver init failed\n");
        CLOSESOCKET(sender);
        return 1;
    }

    uint8_t datagram[TEST_DATAGRAM_SIZE];
    memset(datagram, 0xAA, TEST_DATAGRAM_SIZE);

    result = send_datagram(sender, TEST_IP, TEST_PORT + 1, datagram, TEST_DATAGRAM_SIZE);
    if (result != 0) {
        printf("FAIL: exact_datagram_length - send failed\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    uint8_t received[TEST_DATAGRAM_SIZE];
    size_t received_len;
    result = udp_receiver_receive(&receiver, 2000, received, &received_len);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: exact_datagram_length - receive failed\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    if (received_len != TEST_DATAGRAM_SIZE) {
        printf("FAIL: exact_datagram_length - received %zu bytes, expected %u\n", received_len, TEST_DATAGRAM_SIZE);
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    CLOSESOCKET(sender);
    udp_receiver_cleanup(&receiver);
    printf("PASS: exact_datagram_length\n");
    return 0;
}

static int test_byte_integrity(void) {
    SOCKET sender = create_test_sender();
    if (sender == INVALID_SOCKET) {
        printf("FAIL: byte_integrity - could not create sender\n");
        return 1;
    }

    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT + 2);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: byte_integrity - receiver init failed\n");
        CLOSESOCKET(sender);
        return 1;
    }

    /* Create datagram with unique pattern at every byte */
    uint8_t datagram[TEST_DATAGRAM_SIZE];
    for (size_t i = 0; i < TEST_DATAGRAM_SIZE; i++) {
        datagram[i] = (uint8_t)((i * 31 + 17) & 0xFF);
    }

    result = send_datagram(sender, TEST_IP, TEST_PORT + 2, datagram, TEST_DATAGRAM_SIZE);
    if (result != 0) {
        printf("FAIL: byte_integrity - send failed\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    uint8_t received[TEST_DATAGRAM_SIZE];
    size_t received_len;
    result = udp_receiver_receive(&receiver, 2000, received, &received_len);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: byte_integrity - receive failed\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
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
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    CLOSESOCKET(sender);
    udp_receiver_cleanup(&receiver);
    printf("PASS: byte_integrity\n");
    return 0;
}

static int test_short_datagram_rejection(void) {
    SOCKET sender = create_test_sender();
    if (sender == INVALID_SOCKET) {
        printf("FAIL: short_datagram_rejection - could not create sender\n");
        return 1;
    }

    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT + 3);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: short_datagram_rejection - receiver init failed\n");
        CLOSESOCKET(sender);
        return 1;
    }

    uint8_t datagram[TEST_DATAGRAM_SIZE - 1];
    memset(datagram, 0x55, sizeof(datagram));

    result = send_datagram(sender, TEST_IP, TEST_PORT + 3, datagram, sizeof(datagram));
    if (result != 0) {
        printf("FAIL: short_datagram_rejection - send failed\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    uint8_t received[TEST_DATAGRAM_SIZE];
    size_t received_len;
    result = udp_receiver_receive(&receiver, 2000, received, &received_len);
    if (result != UDP_RECEIVER_ERR_INVALID_DATAGRAM_SIZE) {
        printf("FAIL: short_datagram_rejection - expected INVALID_DATAGRAM_SIZE, got %d\n", result);
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* Check stats */
    udp_receiver_stats_t stats;
    result = udp_receiver_get_stats(&receiver, &stats);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: short_datagram_rejection - get_stats failed\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }
    if (stats.valid_packets != 0 || stats.invalid_size_packets != 1 ||
        stats.datagrams_received != 1 || stats.receive_errors != 0 ||
        stats.bytes_received != 0) {
        printf("FAIL: short_datagram_rejection - stats mismatch\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    CLOSESOCKET(sender);
    udp_receiver_cleanup(&receiver);
    printf("PASS: short_datagram_rejection\n");
    return 0;
}

static int test_oversized_datagram_rejection(void) {
    /* Test that an oversized datagram (>= 1044 bytes) is rejected as invalid size.
     * Sends at least 1044 bytes and verifies the receiver rejects it correctly. */
    SOCKET sender = create_test_sender();
    if (sender == INVALID_SOCKET) {
        printf("FAIL: oversized_datagram_rejection - could not create sender\n");
        return 1;
    }

    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT + 4);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: oversized_datagram_rejection - receiver init failed\n");
        CLOSESOCKET(sender);
        return 1;
    }

    /* Send oversized datagram (at least 1044 bytes) */
    uint8_t datagram[TEST_DATAGRAM_SIZE + 2];
    memset(datagram, 0x77, sizeof(datagram));

    result = send_datagram(sender, TEST_IP, TEST_PORT + 4, datagram, sizeof(datagram));
    if (result != 0) {
        printf("FAIL: oversized_datagram_rejection - send failed\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    uint8_t received[TEST_DATAGRAM_SIZE];
    size_t received_len;
    result = udp_receiver_receive(&receiver, 2000, received, &received_len);
    if (result != UDP_RECEIVER_ERR_INVALID_DATAGRAM_SIZE) {
        printf("FAIL: oversized_datagram_rejection - expected INVALID_DATAGRAM_SIZE, got %d\n", result);
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* Check stats */
    udp_receiver_stats_t stats;
    result = udp_receiver_get_stats(&receiver, &stats);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: oversized_datagram_rejection - get_stats failed\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }
    if (stats.valid_packets != 0 || stats.invalid_size_packets != 1 ||
        stats.datagrams_received != 1 || stats.receive_errors != 0) {
        printf("FAIL: oversized_datagram_rejection - stats mismatch\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    CLOSESOCKET(sender);
    udp_receiver_cleanup(&receiver);
    printf("PASS: oversized_datagram_rejection\n");
    return 0;
}

static int test_zero_length_datagram_rejection(void) {
    /* Test that a zero-byte UDP datagram is received and rejected as invalid size.
     * Sends an actual zero-byte UDP datagram and verifies the receiver handles it correctly. */
    SOCKET sender = create_test_sender();
    if (sender == INVALID_SOCKET) {
        printf("FAIL: zero_length_datagram_rejection - could not create sender\n");
        return 1;
    }

    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT + 5);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: zero_length_datagram_rejection - receiver init failed\n");
        CLOSESOCKET(sender);
        return 1;
    }

    /* Send actual zero-byte datagram - use a valid dummy buffer address */
    static uint8_t dummy_buf[1] = {0};
    result = send_datagram(sender, TEST_IP, TEST_PORT + 5, dummy_buf, 0);
    if (result != 0) {
        printf("FAIL: zero_length_datagram_rejection - sending zero-byte datagram failed\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* Receive - should get INVALID_DATAGRAM_SIZE */
    uint8_t received[TEST_DATAGRAM_SIZE];
    size_t received_len;
    result = udp_receiver_receive(&receiver, 2000, received, &received_len);
    if (result != UDP_RECEIVER_ERR_INVALID_DATAGRAM_SIZE) {
        printf("FAIL: zero_length_datagram_rejection - expected INVALID_DATAGRAM_SIZE, got %d\n", result);
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* Verify stats */
    udp_receiver_stats_t stats;
    result = udp_receiver_get_stats(&receiver, &stats);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: zero_length_datagram_rejection - get_stats failed\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }
    if (stats.datagrams_received != 1 || stats.invalid_size_packets != 1 ||
        stats.valid_packets != 0 || stats.receive_errors != 0) {
        printf("FAIL: zero_length_datagram_rejection - stats mismatch: received=%llu invalid=%llu valid=%llu errors=%llu\n",
               (unsigned long long)stats.datagrams_received,
               (unsigned long long)stats.invalid_size_packets,
               (unsigned long long)stats.valid_packets,
               (unsigned long long)stats.receive_errors);
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    CLOSESOCKET(sender);
    udp_receiver_cleanup(&receiver);
    printf("PASS: zero_length_datagram_rejection\n");
    return 0;
}

static int test_repeated_reception(void) {
    SOCKET sender = create_test_sender();
    if (sender == INVALID_SOCKET) {
        printf("FAIL: repeated_reception - could not create sender\n");
        return 1;
    }

    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT + 6);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: repeated_reception - receiver init failed\n");
        CLOSESOCKET(sender);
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

        result = send_datagram(sender, TEST_IP, TEST_PORT + 6, datagram, TEST_DATAGRAM_SIZE);
        if (result != 0) {
            printf("FAIL: repeated_reception - send %d failed\n", i);
            CLOSESOCKET(sender);
            udp_receiver_cleanup(&receiver);
            return 1;
        }

        result = udp_receiver_receive(&receiver, 2000, received, &received_len);
        if (result != UDP_RECEIVER_OK || received_len != TEST_DATAGRAM_SIZE || memcmp(datagram, received, TEST_DATAGRAM_SIZE) != 0) {
            printf("FAIL: repeated_reception - packet %d mismatch\n", i);
            CLOSESOCKET(sender);
            udp_receiver_cleanup(&receiver);
            return 1;
        }
    }

    /* Check stats */
    udp_receiver_stats_t stats;
    result = udp_receiver_get_stats(&receiver, &stats);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: repeated_reception - get_stats failed\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }
    if (stats.valid_packets != num_packets || stats.invalid_size_packets != 0 || stats.receive_errors != 0 ||
        stats.datagrams_received != num_packets || stats.bytes_received != (uint64_t)num_packets * TEST_DATAGRAM_SIZE) {
        printf("FAIL: repeated_reception - stats mismatch\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    CLOSESOCKET(sender);
    udp_receiver_cleanup(&receiver);
    printf("PASS: repeated_reception\n");
    return 0;
}

static int test_statistics_correctness(void) {
    SOCKET sender = create_test_sender();
    if (sender == INVALID_SOCKET) {
        printf("FAIL: statistics_correctness - could not create sender\n");
        return 1;
    }

    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT + 7);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: statistics_correctness - receiver init failed\n");
        CLOSESOCKET(sender);
        return 1;
    }

    uint8_t datagram[TEST_DATAGRAM_SIZE];
    memset(datagram, 0x55, TEST_DATAGRAM_SIZE);

    /* Send 5 successful packets */
    for (int i = 0; i < 5; i++) {
        int send_result = send_datagram(sender, TEST_IP, TEST_PORT + 7, datagram, TEST_DATAGRAM_SIZE);
        if (send_result != 0) {
            printf("FAIL: statistics_correctness - send %d failed\n", i);
            CLOSESOCKET(sender);
            udp_receiver_cleanup(&receiver);
            return 1;
        }
    }

    /* Send 3 invalid size packets */
    uint8_t short_datagram[TEST_DATAGRAM_SIZE - 1];
    memset(short_datagram, 0xAA, sizeof(short_datagram));
    for (int i = 0; i < 3; i++) {
        int send_result = send_datagram(sender, TEST_IP, TEST_PORT + 7, short_datagram, sizeof(short_datagram));
        if (send_result != 0) {
            printf("FAIL: statistics_correctness - invalid send %d failed\n", i);
            CLOSESOCKET(sender);
            udp_receiver_cleanup(&receiver);
            return 1;
        }
    }

    /* Drain all from receiver - verify each reception result */
    uint8_t received[TEST_DATAGRAM_SIZE];
    size_t received_len;
    for (int i = 0; i < 8; i++) {
        int recv_result = udp_receiver_receive(&receiver, 2000, received, &received_len);
        if (i < 5) {
            /* First 5 should be valid */
            if (recv_result != UDP_RECEIVER_OK) {
                printf("FAIL: statistics_correctness - expected OK for packet %d, got %d\n", i, recv_result);
                CLOSESOCKET(sender);
                udp_receiver_cleanup(&receiver);
                return 1;
            }
        } else {
            /* Last 3 should be invalid size */
            if (recv_result != UDP_RECEIVER_ERR_INVALID_DATAGRAM_SIZE) {
                printf("FAIL: statistics_correctness - expected INVALID_DATAGRAM_SIZE for packet %d, got %d\n", i, recv_result);
                CLOSESOCKET(sender);
                udp_receiver_cleanup(&receiver);
                return 1;
            }
        }
    }

    /* Check stats */
    udp_receiver_stats_t stats;
    result = udp_receiver_get_stats(&receiver, &stats);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: statistics_correctness - get_stats failed\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }
    if (stats.valid_packets != 5 || stats.invalid_size_packets != 3 || stats.datagrams_received != 8 ||
        stats.bytes_received != 5 * TEST_DATAGRAM_SIZE) {
        printf("FAIL: statistics_correctness - stats mismatch: valid=%llu invalid=%llu total=%llu bytes=%llu\n",
               (unsigned long long)stats.valid_packets,
               (unsigned long long)stats.invalid_size_packets,
               (unsigned long long)stats.datagrams_received,
               (unsigned long long)stats.bytes_received);
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    CLOSESOCKET(sender);
    udp_receiver_cleanup(&receiver);
    printf("PASS: statistics_correctness\n");
    return 0;
}

static int test_receive_timeout(void) {
    /* Test that a receive with timeout returns timeout error when no data. */
    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT + 8);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: receive_timeout - receiver init failed\n");
        return 1;
    }

    /* No sender - should timeout quickly */
    uint8_t buffer[TEST_DATAGRAM_SIZE];
    size_t len;
    result = udp_receiver_receive(&receiver, 100, buffer, &len);
    if (result != UDP_RECEIVER_ERR_RECEIVE_TIMEOUT) {
        printf("FAIL: receive_timeout - expected TIMEOUT, got %d\n", result);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* Timeout should not update stats and should not increment receive_errors */
    udp_receiver_stats_t stats;
    result = udp_receiver_get_stats(&receiver, &stats);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: receive_timeout - get_stats failed\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }
    if (stats.datagrams_received != 0 || stats.valid_packets != 0 ||
        stats.invalid_size_packets != 0 || stats.receive_errors != 0 ||
        stats.bytes_received != 0) {
        printf("FAIL: receive_timeout - stats incorrectly updated on timeout\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    udp_receiver_cleanup(&receiver);
    printf("PASS: receive_timeout\n");
    return 0;
}

static int test_cleanup(void) {
    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT + 9);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: cleanup - init failed\n");
        return 1;
    }

    /* Verify initialized */
    if (!receiver.initialized || receiver.socket == UDP_SOCKET_INVALID) {
        printf("FAIL: cleanup - receiver not properly initialized\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* Cleanup once */
    result = udp_receiver_cleanup(&receiver);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: cleanup - first cleanup failed\n");
        return 1;
    }

    if (receiver.initialized || receiver.socket != UDP_SOCKET_INVALID) {
        printf("FAIL: cleanup - receiver not marked as cleaned up\n");
        return 1;
    }

    /* Cleanup again (should be safe) */
    result = udp_receiver_cleanup(&receiver);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: cleanup - second cleanup failed\n");
        return 1;
    }

    /* Cleanup uninitialized receiver */
    udp_receiver_t receiver2 = UDP_RECEIVER_INITIALIZER;
    result = udp_receiver_cleanup(&receiver2);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: cleanup - uninitialized cleanup failed\n");
        return 1;
    }

    printf("PASS: cleanup\n");
    return 0;
}

static int test_already_initialized(void) {
    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT + 10);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: already_initialized - first init failed\n");
        return 1;
    }

    /* Try to initialize again without cleanup */
    result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT + 11);
    if (result != UDP_RECEIVER_ERR_ALREADY_INITIALIZED) {
        printf("FAIL: already_initialized - expected ALREADY_INITIALIZED, got %d\n", result);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* Original receiver should still be valid */
    uint8_t datagram[TEST_DATAGRAM_SIZE];
    memset(datagram, 0x33, TEST_DATAGRAM_SIZE);
    SOCKET sender = create_test_sender();
    if (sender == INVALID_SOCKET) {
        printf("FAIL: already_initialized - could not create sender\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }
    int send_result = send_datagram(sender, TEST_IP, TEST_PORT + 10, datagram, TEST_DATAGRAM_SIZE);
    CLOSESOCKET(sender);
    if (send_result != 0) {
        printf("FAIL: already_initialized - send failed\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    uint8_t received[TEST_DATAGRAM_SIZE];
    size_t received_len;
    result = udp_receiver_receive(&receiver, 2000, received, &received_len);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: already_initialized - original receiver broken\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    udp_receiver_cleanup(&receiver);
    printf("PASS: already_initialized\n");
    return 0;
}

static int test_multiple_contexts(void) {
    udp_receiver_t receiver1 = UDP_RECEIVER_INITIALIZER, receiver2 = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver1, TEST_IP, TEST_PORT + 12);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: multiple_contexts - receiver1 init failed\n");
        return 1;
    }

    result = udp_receiver_init(&receiver2, TEST_IP, TEST_PORT + 13);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: multiple_contexts - receiver2 init failed\n");
        udp_receiver_cleanup(&receiver1);
        return 1;
    }

    /* Both should be initialized */
    if (!receiver1.initialized || !receiver2.initialized) {
        printf("FAIL: multiple_contexts - not both initialized\n");
        udp_receiver_cleanup(&receiver1);
        udp_receiver_cleanup(&receiver2);
        return 1;
    }

    /* Both should have valid sockets */
    if (receiver1.socket == UDP_SOCKET_INVALID || receiver2.socket == UDP_SOCKET_INVALID) {
        printf("FAIL: multiple_contexts - invalid socket\n");
        udp_receiver_cleanup(&receiver1);
        udp_receiver_cleanup(&receiver2);
        return 1;
    }

    /* Cleanup receiver1 */
    result = udp_receiver_cleanup(&receiver1);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: multiple_contexts - receiver1 cleanup failed\n");
        udp_receiver_cleanup(&receiver2);
        return 1;
    }

    /* receiver2 should still work */
    if (!receiver2.initialized || receiver2.socket == UDP_SOCKET_INVALID) {
        printf("FAIL: multiple_contexts - receiver2 disrupted by receiver1 cleanup\n");
        udp_receiver_cleanup(&receiver2);
        return 1;
    }

    udp_receiver_cleanup(&receiver2);
    printf("PASS: multiple_contexts\n");
    return 0;
}

static int test_get_bound_port(void) {
    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT + 14);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: get_bound_port - init failed\n");
        return 1;
    }

    uint16_t port;
    result = udp_receiver_get_bound_port(&receiver, &port);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: get_bound_port - get failed\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    if (port != TEST_PORT + 14) {
        printf("FAIL: get_bound_port - wrong port: %u\n", port);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* Test with NULL */
    result = udp_receiver_get_bound_port(&receiver, NULL);
    if (result != UDP_RECEIVER_ERR_NULL_POINTER) {
        printf("FAIL: get_bound_port - NULL port should return error\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    udp_receiver_cleanup(&receiver);
    printf("PASS: get_bound_port\n");
    return 0;
}

static int test_get_stats_after_cleanup(void) {
    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT + 15);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: get_stats_after_cleanup - init failed\n");
        return 1;
    }

    /* Send one packet */
    SOCKET sender = create_test_sender();
    if (sender == INVALID_SOCKET) {
        printf("FAIL: get_stats_after_cleanup - create sender failed\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }
    uint8_t datagram[TEST_DATAGRAM_SIZE];
    memset(datagram, 0x99, TEST_DATAGRAM_SIZE);
    result = send_datagram(sender, TEST_IP, TEST_PORT + 15, datagram, TEST_DATAGRAM_SIZE);
    if (result != 0) {
        printf("FAIL: get_stats_after_cleanup - send failed\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }
    CLOSESOCKET(sender);

    uint8_t received[TEST_DATAGRAM_SIZE];
    size_t received_len;
    result = udp_receiver_receive(&receiver, 2000, received, &received_len);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: get_stats_after_cleanup - receive failed\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    udp_receiver_stats_t stats_before;
    result = udp_receiver_get_stats(&receiver, &stats_before);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: get_stats_after_cleanup - get stats before cleanup failed\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* Verify expected values before cleanup */
    if (stats_before.valid_packets != 1 ||
        stats_before.datagrams_received != 1 ||
        stats_before.bytes_received != UDP_RECEIVER_HAB_DATAGRAM_SIZE) {
        printf("FAIL: get_stats_after_cleanup - unexpected stats before cleanup\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    result = udp_receiver_cleanup(&receiver);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: get_stats_after_cleanup - cleanup failed\n");
        return 1;
    }

    udp_receiver_stats_t stats_after;
    result = udp_receiver_get_stats(&receiver, &stats_after);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: get_stats_after_cleanup - get after cleanup failed\n");
        return 1;
    }

    if (stats_before.datagrams_received != stats_after.datagrams_received ||
        stats_before.valid_packets != stats_after.valid_packets ||
        stats_before.invalid_size_packets != stats_after.invalid_size_packets ||
        stats_before.receive_errors != stats_after.receive_errors ||
        stats_before.bytes_received != stats_after.bytes_received) {
        printf("FAIL: get_stats_after_cleanup - stats not preserved\n");
        return 1;
    }

    printf("PASS: get_stats_after_cleanup\n");
    return 0;
}

static int test_deterministic_receive_failure(void) {
    /* Deterministic test that forces recvfrom to fail by temporarily invalidating the socket.
     * Verifies receive_errors increments exactly once and cleanup works afterward. */
    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT + 16);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: deterministic_receive_failure - receiver init failed\n");
        return 1;
    }

    /* Save the valid socket handle */
    udp_socket_t valid_socket = receiver.socket;

    /* Temporarily invalidate the socket to force recvfrom failure */
    receiver.socket = UDP_SOCKET_INVALID;

    uint8_t buffer[TEST_DATAGRAM_SIZE];
    size_t len;
    result = udp_receiver_receive(&receiver, 100, buffer, &len);
    if (result != UDP_RECEIVER_ERR_RECEIVE_FAILED) {
        printf("FAIL: deterministic_receive_failure - expected RECEIVE_FAILED, got %d\n", result);
        /* Restore socket before cleanup */
        receiver.socket = valid_socket;
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* Verify stats: receive_errors == 1, datagrams_received == 0 */
    udp_receiver_stats_t stats;
    result = udp_receiver_get_stats(&receiver, &stats);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: deterministic_receive_failure - get_stats failed\n");
        receiver.socket = valid_socket;
        udp_receiver_cleanup(&receiver);
        return 1;
    }
    if (stats.datagrams_received != 0 || stats.valid_packets != 0 ||
        stats.invalid_size_packets != 0 || stats.receive_errors != 1) {
        printf("FAIL: deterministic_receive_failure - stats wrong: received=%llu valid=%llu invalid=%llu errors=%llu\n",
               (unsigned long long)stats.datagrams_received,
               (unsigned long long)stats.valid_packets,
               (unsigned long long)stats.invalid_size_packets,
               (unsigned long long)stats.receive_errors);
        /* Restore socket before cleanup */
        receiver.socket = valid_socket;
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* Restore the original socket handle before cleanup */
    receiver.socket = valid_socket;

    /* Verify normal cleanup succeeds */
    result = udp_receiver_cleanup(&receiver);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: deterministic_receive_failure - cleanup failed\n");
        return 1;
    }

    printf("PASS: deterministic_receive_failure\n");
    return 0;
}

static int test_actual_recvfrom_failure(void) {
    /* Test that recvfrom() failure with an invalid OS socket handle (distinct from
     * our sentinel) correctly increments receive_errors and allows safe cleanup.
     * Uses a valid but unconnected TCP socket as the temporary socket handle:
     * - Preserve the original initialized UDP socket.
     * - Create a temporary SOCK_STREAM socket.
     * - Assign the temporary TCP socket to receiver.socket.
     * - Call udp_receiver_receive() with a positive timeout.
     * - SO_RCVTIMEO should be configured on the valid TCP socket.
     * - recvfrom() on the unconnected TCP socket should produce a receive error.
     * - Verify UDP_RECEIVER_ERR_RECEIVE_FAILED.
     * - Verify receive_errors == 1.
     * - Verify datagrams_received == 0.
     * - Restore the original UDP socket.
     * - Close the temporary TCP socket.
     * - Perform normal receiver cleanup.
     * Keep test_deterministic_receive_failure() as a separate test for the UDP_SOCKET_INVALID sentinel guard. */
    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT + 17);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: actual_recvfrom_failure - receiver init failed\n");
        return 1;
    }

    /* Save the valid UDP socket handle */
    udp_socket_t valid_udp_socket = receiver.socket;

    /* Create a temporary TCP socket (SOCK_STREAM) */
    udp_socket_t temp_tcp_socket;
#ifdef _WIN32
    temp_tcp_socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (temp_tcp_socket == INVALID_SOCKET) {
        printf("FAIL: actual_recvfrom_failure - failed to create temporary TCP socket\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }
#else
    temp_tcp_socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (temp_tcp_socket < 0) {
        printf("FAIL: actual_recvfrom_failure - failed to create temporary TCP socket\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }
#endif

    /* Assign the temporary TCP socket to receiver.socket */
    receiver.socket = temp_tcp_socket;

    uint8_t buffer[TEST_DATAGRAM_SIZE];
    size_t len;
    result = udp_receiver_receive(&receiver, 100, buffer, &len);
    if (result != UDP_RECEIVER_ERR_RECEIVE_FAILED) {
        printf("FAIL: actual_recvfrom_failure - expected RECEIVE_FAILED, got %d\n", result);
        /* Restore original UDP socket and close temporary TCP socket for cleanup */
        receiver.socket = valid_udp_socket;
#ifdef _WIN32
        CLOSESOCKET(temp_tcp_socket);
#else
        close(temp_tcp_socket);
#endif
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* Verify stats: receive_errors == 1, datagrams_received == 0 */
    udp_receiver_stats_t stats;
    result = udp_receiver_get_stats(&receiver, &stats);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: actual_recvfrom_failure - get_stats failed\n");
        receiver.socket = valid_udp_socket;
        CLOSESOCKET(temp_tcp_socket);
        udp_receiver_cleanup(&receiver);
        return 1;
    }
    if (stats.datagrams_received != 0 || stats.valid_packets != 0 ||
        stats.invalid_size_packets != 0 || stats.receive_errors != 1) {
        printf("FAIL: actual_recvfrom_failure - stats wrong: received=%llu valid=%llu invalid=%llu errors=%llu\n",
               (unsigned long long)stats.datagrams_received,
               (unsigned long long)stats.valid_packets,
               (unsigned long long)stats.invalid_size_packets,
               (unsigned long long)stats.receive_errors);
        /* Restore for cleanup */
        receiver.socket = valid_udp_socket;
#ifdef _WIN32
        CLOSESOCKET(temp_tcp_socket);
#else
        close(temp_tcp_socket);
#endif
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* Restore the original UDP socket */
    receiver.socket = valid_udp_socket;

    /* Close the temporary TCP socket */
#ifdef _WIN32
    CLOSESOCKET(temp_tcp_socket);
#else
    close(temp_tcp_socket);
#endif

    /* Perform normal receiver cleanup */
    result = udp_receiver_cleanup(&receiver);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: actual_recvfrom_failure - cleanup failed\n");
        return 1;
    }

    printf("PASS: actual_recvfrom_failure\n");
    return 0;
}

static int test_negative_timeout(void) {
    /* A negative timeout must be rejected without changing receiver state or stats.
     * The receiver must remain usable for a subsequent valid datagram. */
    udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;
    int result = udp_receiver_init(&receiver, TEST_IP, TEST_PORT + 18);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: negative_timeout - receiver init failed\n");
        return 1;
    }

    uint8_t buffer[TEST_DATAGRAM_SIZE];
    size_t received_len = 0;
    result = udp_receiver_receive(&receiver, -1, buffer, &received_len);
    if (result != UDP_RECEIVER_ERR_INVALID_TIMEOUT) {
        printf("FAIL: negative_timeout - expected INVALID_TIMEOUT, got %d\n", result);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    if (received_len != 0) {
        printf("FAIL: negative_timeout - output length changed on rejected call\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* The rejected call must not update any reception statistic. */
    udp_receiver_stats_t stats;
    result = udp_receiver_get_stats(&receiver, &stats);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: negative_timeout - get_stats failed\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }
    if (stats.datagrams_received != 0 || stats.valid_packets != 0 ||
        stats.invalid_size_packets != 0 || stats.receive_errors != 0 ||
        stats.bytes_received != 0) {
        printf("FAIL: negative_timeout - stats changed after invalid timeout\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    /* Prove that the receiver remains usable after rejecting the negative timeout. */
    SOCKET sender = create_test_sender();
    if (sender == INVALID_SOCKET) {
        printf("FAIL: negative_timeout - could not create sender\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    uint8_t datagram[TEST_DATAGRAM_SIZE];
    for (size_t i = 0; i < TEST_DATAGRAM_SIZE; i++) {
        datagram[i] = (uint8_t)((i * 17U + 23U) & 0xFFU);
    }

    result = send_datagram(sender, TEST_IP, TEST_PORT + 18, datagram, TEST_DATAGRAM_SIZE);
    if (result != 0) {
        printf("FAIL: negative_timeout - sending follow-up datagram failed\n");
        CLOSESOCKET(sender);
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    result = udp_receiver_receive(&receiver, 2000, buffer, &received_len);
    CLOSESOCKET(sender);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: negative_timeout - receiver unusable after invalid timeout, got %d\n", result);
        udp_receiver_cleanup(&receiver);
        return 1;
    }
    if (received_len != TEST_DATAGRAM_SIZE ||
        memcmp(datagram, buffer, TEST_DATAGRAM_SIZE) != 0) {
        printf("FAIL: negative_timeout - follow-up datagram mismatch\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    result = udp_receiver_get_stats(&receiver, &stats);
    if (result != UDP_RECEIVER_OK || stats.datagrams_received != 1 ||
        stats.valid_packets != 1 || stats.invalid_size_packets != 0 ||
        stats.receive_errors != 0 || stats.bytes_received != TEST_DATAGRAM_SIZE) {
        printf("FAIL: negative_timeout - stats incorrect after follow-up reception\n");
        udp_receiver_cleanup(&receiver);
        return 1;
    }

    result = udp_receiver_cleanup(&receiver);
    if (result != UDP_RECEIVER_OK) {
        printf("FAIL: negative_timeout - cleanup failed\n");
        return 1;
    }

    printf("PASS: negative_timeout\n");
    return 0;
}

int main(void) {
    int failed = 0;

    printf("UDP Receiver Tests\n");
    printf("==================\n\n");

    /* Initialize Winsock on Windows for the test sender */
#ifdef _WIN32
    WSADATA wsa_data;
    if (WSAStartup(MAKEWORD(2, 2), &wsa_data) != 0) {
        printf("FAIL: WSAStartup failed\n");
        return 1;
    }
#endif

    failed += test_receiver_initialization();
    failed += test_invalid_ipv4_address();
    failed += test_port_zero_allowed();
    failed += test_ephemeral_port_binding();
    failed += test_null_pointer_handling();
    failed += test_successful_1042_reception();
    failed += test_exact_datagram_length();
    failed += test_byte_integrity();
    failed += test_short_datagram_rejection();
    failed += test_oversized_datagram_rejection();
    failed += test_zero_length_datagram_rejection();
    failed += test_repeated_reception();
    failed += test_statistics_correctness();
    failed += test_receive_timeout();
    failed += test_cleanup();
    failed += test_already_initialized();
    failed += test_multiple_contexts();
    failed += test_get_bound_port();
    failed += test_get_stats_after_cleanup();
    failed += test_deterministic_receive_failure();
    failed += test_actual_recvfrom_failure();
    failed += test_negative_timeout();

#ifdef _WIN32
    WSACleanup();
#endif

    printf("\n==================\n");
    if (failed == 0) {
        printf("All tests PASSED\n");
        return 0;
    } else {
        printf("%d test(s) FAILED\n", failed);
        return 1;
    }
}