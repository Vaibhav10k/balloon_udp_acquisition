#include "udp_sender.h"
#include <string.h>
#include <stdint.h>

/* Platform-specific includes */
#ifdef _WIN32
    #include <winsock2.h>
    #include <ws2tcpip.h>
#else
    #include <errno.h>
    #include <fcntl.h>
    #include <arpa/inet.h>
    #include <unistd.h>
#endif

/* Cross-platform IPv4 address parser using inet_pton where available,
 * otherwise falls back to inet_addr with proper validation. */
static int parse_ipv4_address(const char *ip_address, struct in_addr *addr_out) {
    if (ip_address == NULL || addr_out == NULL) {
        return 0;
    }

#if defined(_WIN32) && !defined(HAVE_INET_PTON)
    /* On older MinGW, use inet_addr with validation */
    unsigned long addr = inet_addr(ip_address);
    if (addr == INADDR_NONE) {
        return 0;
    }
    addr_out->s_addr = addr;
    return 1;
#else
    /* Use inet_pton on modern platforms */
    return inet_pton(AF_INET, ip_address, addr_out) == 1;
#endif
}

int udp_sender_init(udp_sender_t *sender, const char *ip_address, uint16_t port) {
    if (sender == NULL || ip_address == NULL) {
        return UDP_SENDER_ERR_NULL_POINTER;
    }

    /* Detect already-initialized context before zeroing (prevents socket leak).
     * Caller must call udp_sender_cleanup() before re-initializing.
     * Checks the initialized flag which is set to 1 only on successful init. */
    if (sender->initialized) {
        return UDP_SENDER_ERR_ALREADY_INITIALIZED;
    }

    /* Zero-initialize the structure */
    memset(sender, 0, sizeof(udp_sender_t));
    sender->socket = UDP_SOCKET_INVALID;
    sender->initialized = 0;
#ifdef _WIN32
    sender->owns_winsock = 0;
#endif

    /* Validate port */
    if (port == 0) {
        return UDP_SENDER_ERR_INVALID_PORT;
    }

#ifdef _WIN32
    /* Initialize Winsock for this context */
    WSADATA wsa_data;
    int wsa_result = WSAStartup(MAKEWORD(2, 2), &wsa_data);
    if (wsa_result != 0) {
        return UDP_SENDER_ERR_SOCKET_CREATE;
    }
    sender->owns_winsock = 1;
#endif

    /* Create UDP socket */
    sender->socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sender->socket == UDP_SOCKET_INVALID) {
#ifdef _WIN32
        if (sender->owns_winsock) {
            WSACleanup();
            sender->owns_winsock = 0;
        }
#endif
        return UDP_SENDER_ERR_SOCKET_CREATE;
    }

    /* Configure destination address */
    memset(&sender->dest_addr, 0, sizeof(sender->dest_addr));
    sender->dest_addr.sin_family = AF_INET;
    sender->dest_addr.sin_port = htons(port);

    /* Use cross-platform IPv4 parser */
    if (!parse_ipv4_address(ip_address, &sender->dest_addr.sin_addr)) {
        /* Invalid address format or not IPv4 */
#ifdef _WIN32
        closesocket(sender->socket);
        if (sender->owns_winsock) {
            WSACleanup();
            sender->owns_winsock = 0;
        }
#else
        close(sender->socket);
#endif
        sender->socket = UDP_SOCKET_INVALID;
        return UDP_SENDER_ERR_INVALID_ADDRESS;
    }

    sender->initialized = 1;
    return UDP_SENDER_OK;
}

int udp_sender_send(udp_sender_t *sender, const uint8_t *datagram, size_t length) {
    if (sender == NULL || datagram == NULL) {
        return UDP_SENDER_ERR_NULL_POINTER;
    }
    if (!sender->initialized) {
        return UDP_SENDER_ERR_NOT_INITIALIZED;
    }
    if (length != UDP_SENDER_HAB_DATAGRAM_SIZE) {
        return UDP_SENDER_ERR_WRONG_DATAGRAM_SIZE;
    }

    /* Make exactly one sendto() call for the complete datagram */
    int sent = sendto(sender->socket,
                      (const char *)datagram,
                      (int)length,
                      0,
                      (const struct sockaddr *)&sender->dest_addr,
                      sizeof(sender->dest_addr));

    if (sent != (int)UDP_SENDER_HAB_DATAGRAM_SIZE) {
        sender->stats.packets_failed++;
        return UDP_SENDER_ERR_SEND_FAILED;
    }

    sender->stats.packets_sent++;
    sender->stats.bytes_transmitted += UDP_SENDER_HAB_DATAGRAM_SIZE;
    return UDP_SENDER_OK;
}

int udp_sender_get_stats(const udp_sender_t *sender, udp_sender_stats_t *stats) {
    if (sender == NULL || stats == NULL) {
        return UDP_SENDER_ERR_NULL_POINTER;
    }

    *stats = sender->stats;
    return UDP_SENDER_OK;
}

int udp_sender_cleanup(udp_sender_t *sender) {
    if (sender == NULL) {
        return UDP_SENDER_ERR_NULL_POINTER;
    }

    if (sender->initialized && sender->socket != UDP_SOCKET_INVALID) {
#ifdef _WIN32
        closesocket(sender->socket);
        if (sender->owns_winsock) {
            WSACleanup();
            sender->owns_winsock = 0;
        }
#else
        close(sender->socket);
#endif
        sender->socket = UDP_SOCKET_INVALID;
        sender->initialized = 0;
    }

    return UDP_SENDER_OK;
}