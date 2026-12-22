#ifndef UDP_RECEIVER_H
#define UDP_RECEIVER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Cross-Platform UDP Receiver
 *
 * Receives complete 1042-byte HAB application datagrams.
 * Does not interpret packet fields or payload values - preserves all bytes exactly.
 * Ethernet, IPv4 and UDP headers are not part of the 1042-byte application datagram.
 */

#include "packet_format.h"

/* Platform-specific socket type */
#ifdef _WIN32
    #include <winsock2.h>
    #include <ws2tcpip.h>
    typedef SOCKET udp_socket_t;
    #define UDP_SOCKET_INVALID INVALID_SOCKET
    #define UDP_LAST_ERROR() WSAGetLastError()
#else
    #include <sys/socket.h>
    #include <netinet/in.h>
    #include <arpa/inet.h>
    #include <unistd.h>
    #include <errno.h>
    typedef int udp_socket_t;
    #define UDP_SOCKET_INVALID (-1)
    #define UDP_LAST_ERROR() errno
#endif

/* Expected HAB application datagram size */
#define UDP_RECEIVER_HAB_DATAGRAM_SIZE HAB_PACKET_SIZE

/* Maximum receive buffer size (one extra byte to detect oversized datagrams on POSIX) */
#define UDP_RECEIVER_MAX_BUFFER_SIZE (HAB_PACKET_SIZE + 1)

/* Receiver statistics */
typedef struct {
    uint64_t datagrams_received;   /* Total datagrams received from network (any size) */
    uint64_t valid_packets;        /* Datagrams exactly 1042 bytes */
    uint64_t invalid_size_packets; /* Datagrams not exactly 1042 bytes (including zero-length and oversized) */
    uint64_t receive_errors;       /* recvfrom errors (excluding timeout and size validation) */
    uint64_t bytes_received;       /* Total bytes from valid packets */
} udp_receiver_stats_t;

/* Receiver context - caller-owned, no dynamic allocation */
typedef struct {
    udp_socket_t socket;
    struct sockaddr_in local_addr;
    udp_receiver_stats_t stats;
    int initialized;          /* Non-zero if successfully initialized */
#ifdef _WIN32
    int owns_winsock;         /* Non-zero if this context initialized Winsock */
#endif
    /* Receive buffer with +1 byte to detect oversized datagrams on POSIX */
    uint8_t buffer[UDP_RECEIVER_MAX_BUFFER_SIZE];
} udp_receiver_t;

/* Error codes */
typedef enum {
    UDP_RECEIVER_OK = 0,
    UDP_RECEIVER_ERR_NULL_POINTER,
    UDP_RECEIVER_ERR_SOCKET_CREATE,
    UDP_RECEIVER_ERR_INVALID_ADDRESS,
    UDP_RECEIVER_ERR_INVALID_PORT,
    UDP_RECEIVER_ERR_BIND_FAILED,
    UDP_RECEIVER_ERR_NOT_INITIALIZED,
    UDP_RECEIVER_ERR_RECEIVE_TIMEOUT,
    UDP_RECEIVER_ERR_RECEIVE_FAILED,
    UDP_RECEIVER_ERR_INVALID_DATAGRAM_SIZE,
    UDP_RECEIVER_ERR_ALREADY_INITIALIZED,
    UDP_RECEIVER_ERR_SETSOCKOPT_FAILED,
    UDP_RECEIVER_ERR_INVALID_TIMEOUT
} udp_receiver_error_t;

/* Zero-initializer for receiver context. Every receiver context must be
 * zero-initialized before its first use (e.g., udp_receiver_t receiver = UDP_RECEIVER_INITIALIZER;).
 * This ensures clean state for the already-initialized detection in udp_receiver_init(). */
#define UDP_RECEIVER_INITIALIZER {0}

/*
 * Initialize the UDP receiver.
 *
 * Parameters:
 *   receiver     - Receiver context to initialize (must not be already initialized)
 *   bind_address - Local IPv4 address to bind to (e.g., "0.0.0.0" for all interfaces)
 *   port         - Local UDP port to bind to (0 = ephemeral port, 1-65535 = specific port)
 *
 * Returns:
 *   UDP_RECEIVER_OK on success, or an error code on failure.
 *
 * On Windows, initializes Winsock (WSAStartup) for this context.
 * Each context owns its Winsock initialization and calls WSACleanup on cleanup.
 * Does not receive any data.
 *
 * Precondition: Caller must call udp_receiver_cleanup() on an already-initialized
 * context before calling udp_receiver_init() again on the same context.
 */
int udp_receiver_init(udp_receiver_t *receiver, const char *bind_address, uint16_t port);

/*
 * Receive one datagram.
 *
 * Parameters:
 *   receiver       - Initialized receiver context
 *   timeout_ms     - Receive timeout in milliseconds (0 = blocking, must be >= 0)
 *   out_data       - Output buffer for valid datagram (must be >= HAB_PACKET_SIZE)
 *   out_length     - Output length of received datagram (set on success)
 *
 * Returns:
 *   UDP_RECEIVER_OK on success (exactly 1042 bytes received),
 *   UDP_RECEIVER_ERR_RECEIVE_TIMEOUT if timeout expired with no data,
 *   UDP_RECEIVER_ERR_INVALID_DATAGRAM_SIZE if datagram != 1042 bytes (including zero-length and oversized),
 *   UDP_RECEIVER_ERR_RECEIVE_FAILED on other receive errors,
 *   or other error codes for invalid arguments.
 *
 * Only datagrams of exactly 1042 bytes are accepted.
 * Oversized datagrams: detected via receive buffer +1 byte on POSIX; WSAEMSGSIZE on Windows.
 * Zero-length datagrams: accepted by recvfrom, then rejected as invalid size.
 * On timeout, no statistics are updated.
 * On invalid size, datagrams_received and invalid_size_packets incremented; receive_errors NOT incremented.
 * On receive error, receive_errors incremented; datagrams_received NOT incremented.
 * On success, valid_packets, bytes_received, and datagrams_received are incremented.
 *
 * The out_data buffer is only written on UDP_RECEIVER_OK.
 * The buffer remains valid until the next call to udp_receiver_receive().
 */
int udp_receiver_receive(udp_receiver_t *receiver, int timeout_ms,
                         uint8_t *out_data, size_t *out_length);

/*
 * Get current reception statistics.
 *
 * Parameters:
 *   receiver  - Initialized receiver context
 *   stats     - Output structure to receive statistics
 *
 * Returns:
 *   UDP_RECEIVER_OK on success, or UDP_RECEIVER_ERR_NULL_POINTER.
 *
 * Supported after cleanup (returns final statistics at time of cleanup).
 */
int udp_receiver_get_stats(const udp_receiver_t *receiver, udp_receiver_stats_t *stats);

/*
 * Get the actual local port the socket is bound to.
 * Useful when binding to port 0 (ephemeral port).
 *
 * Parameters:
 *   receiver  - Initialized receiver context
 *   port      - Output actual bound port
 *
 * Returns:
 *   UDP_RECEIVER_OK on success, or UDP_RECEIVER_ERR_NULL_POINTER.
 */
int udp_receiver_get_bound_port(const udp_receiver_t *receiver, uint16_t *port);

/*
 * Clean up the UDP receiver and release resources.
 *
 * Parameters:
 *   receiver  - Receiver context to clean up
 *
 * Returns:
 *   UDP_RECEIVER_OK on success, or UDP_RECEIVER_ERR_NULL_POINTER.
 *
 * On Windows, calls WSACleanup() if this context owns the Winsock initialization.
 * Safe to call multiple times.
 * Does nothing if receiver was not successfully initialized.
 */
int udp_receiver_cleanup(udp_receiver_t *receiver);

#ifdef __cplusplus
}
#endif

#endif /* UDP_RECEIVER_H */