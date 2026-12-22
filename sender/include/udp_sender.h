#ifndef UDP_SENDER_H
#define UDP_SENDER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Cross-Platform UDP Sender
 *
 * Transmits complete 1042-byte HAB application datagrams.
 * Independent of sample generation and packet construction.
 * Accepts pre-constructed byte buffers.
 */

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
    typedef int udp_socket_t;
    #define UDP_SOCKET_INVALID (-1)
    #define UDP_LAST_ERROR() errno
#endif

/* Expected HAB application datagram size */
#define UDP_SENDER_HAB_DATAGRAM_SIZE 1042U

/* Transmission statistics */
typedef struct {
    uint64_t packets_sent;     /* Successfully transmitted packets (exactly 1042 bytes accepted by sendto) */
    uint64_t packets_failed;   /* Transmission attempts where sendto did not accept exactly 1042 bytes */
    uint64_t bytes_transmitted; /* Total bytes successfully sent (packets_sent * 1042) */
} udp_sender_stats_t;

/* Sender context - caller-owned, no dynamic allocation */
typedef struct {
    udp_socket_t socket;
    struct sockaddr_in dest_addr;
    udp_sender_stats_t stats;
    int initialized;          /* Non-zero if successfully initialized */
#ifdef _WIN32
    int owns_winsock;         /* Non-zero if this context initialized Winsock */
#endif
} udp_sender_t;

/* Zero-initializer for sender context. Every sender context must be
 * zero-initialized before its first use (e.g., udp_sender_t sender = UDP_SENDER_INITIALIZER;).
 * This ensures clean state for the already-initialized detection in udp_sender_init(). */
#define UDP_SENDER_INITIALIZER {0}

/* Error codes */
typedef enum {
    UDP_SENDER_OK = 0,
    UDP_SENDER_ERR_NULL_POINTER,
    UDP_SENDER_ERR_SOCKET_CREATE,
    UDP_SENDER_ERR_INVALID_ADDRESS,
    UDP_SENDER_ERR_INVALID_PORT,
    UDP_SENDER_ERR_SEND_FAILED,
    UDP_SENDER_ERR_WRONG_DATAGRAM_SIZE,
    UDP_SENDER_ERR_NOT_INITIALIZED,
    UDP_SENDER_ERR_ALREADY_INITIALIZED
} udp_sender_error_t;

/*
 * Initialize the UDP sender.
 *
 * Parameters:
 *   sender      - Sender context to initialize (must not be already initialized)
 *   ip_address  - Destination IPv4 address in dotted decimal (e.g., "192.168.1.100")
 *   port        - Destination UDP port (1-65535)
 *
 * Returns:
 *   UDP_SENDER_OK on success, or an error code on failure.
 *
 * On Windows, initializes Winsock (WSAStartup) for this context.
 * Each context owns its Winsock initialization and calls WSACleanup on cleanup.
 * Does not transmit any data.
 *
 * Precondition: Caller must call udp_sender_cleanup() on an already-initialized
 * context before calling udp_sender_init() again on the same context.
 */
int udp_sender_init(udp_sender_t *sender, const char *ip_address, uint16_t port);

/*
 * Send a complete HAB application datagram.
 *
 * Parameters:
 *   sender     - Initialized sender context
 *   datagram   - Pointer to exactly UDP_SENDER_HAB_DATAGRAM_SIZE (1042) bytes
 *   length     - Must equal UDP_SENDER_HAB_DATAGRAM_SIZE
 *
 * Returns:
 *   UDP_SENDER_OK on success, or an error code on failure.
 *
 * Makes exactly one sendto() call per application datagram.
 * Considers transmission successful only if sendto accepts exactly 1042 bytes.
 * Returns UDP_SENDER_ERR_SEND_FAILED otherwise.
 * Updates statistics: packets_sent/bytes_transmitted on success,
 * packets_failed on sendto failure.
 * Does not modify datagram contents.
 */
int udp_sender_send(udp_sender_t *sender, const uint8_t *datagram, size_t length);

/*
 * Get current transmission statistics.
 *
 * Parameters:
 *   sender  - Initialized sender context
 *   stats   - Output structure to receive statistics
 *
 * Returns:
 *   UDP_SENDER_OK on success, or UDP_SENDER_ERR_NULL_POINTER.
 *
 * Supported after cleanup (returns final statistics at time of cleanup).
 */
int udp_sender_get_stats(const udp_sender_t *sender, udp_sender_stats_t *stats);

/*
 * Clean up the UDP sender and release resources.
 *
 * Parameters:
 *   sender  - Sender context to clean up
 *
 * Returns:
 *   UDP_SENDER_OK on success, or UDP_SENDER_ERR_NULL_POINTER.
 *
 * On Windows, calls WSACleanup() if this context owns the Winsock initialization.
 * Safe to call multiple times.
 * Does nothing if sender was not successfully initialized.
 */
int udp_sender_cleanup(udp_sender_t *sender);

#ifdef __cplusplus
}
#endif

#endif /* UDP_SENDER_H */