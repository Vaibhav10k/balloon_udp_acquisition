#include "udp_receiver.h"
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
    #include <sys/time.h>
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

int udp_receiver_init(udp_receiver_t *receiver, const char *bind_address, uint16_t port) {
    if (receiver == NULL || bind_address == NULL) {
        return UDP_RECEIVER_ERR_NULL_POINTER;
    }

    /* Detect already-initialized context before zeroing (prevents socket leak).
     * Caller must call udp_receiver_cleanup() before re-initializing.
     * Checks the initialized flag which is set to 1 only on successful init. */
    if (receiver->initialized) {
        return UDP_RECEIVER_ERR_ALREADY_INITIALIZED;
    }

    /* Zero-initialize the structure */
    memset(receiver, 0, sizeof(udp_receiver_t));
    receiver->socket = UDP_SOCKET_INVALID;
    receiver->initialized = 0;
#ifdef _WIN32
    receiver->owns_winsock = 0;
#endif

    /* Port 0 is now allowed for ephemeral port binding */

#ifdef _WIN32
    /* Initialize Winsock for this context */
    WSADATA wsa_data;
    int wsa_result = WSAStartup(MAKEWORD(2, 2), &wsa_data);
    if (wsa_result != 0) {
        return UDP_RECEIVER_ERR_SOCKET_CREATE;
    }
    receiver->owns_winsock = 1;
#endif

    /* Create UDP socket */
    receiver->socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (receiver->socket == UDP_SOCKET_INVALID) {
#ifdef _WIN32
        if (receiver->owns_winsock) {
            WSACleanup();
            receiver->owns_winsock = 0;
        }
#endif
        return UDP_RECEIVER_ERR_SOCKET_CREATE;
    }

    /* Configure local bind address */
    memset(&receiver->local_addr, 0, sizeof(receiver->local_addr));
    receiver->local_addr.sin_family = AF_INET;
    receiver->local_addr.sin_port = htons(port);

    /* Use cross-platform IPv4 parser */
    if (!parse_ipv4_address(bind_address, &receiver->local_addr.sin_addr)) {
        /* Invalid address format or not IPv4 */
#ifdef _WIN32
        closesocket(receiver->socket);
        if (receiver->owns_winsock) {
            WSACleanup();
            receiver->owns_winsock = 0;
        }
#else
        close(receiver->socket);
#endif
        receiver->socket = UDP_SOCKET_INVALID;
        return UDP_RECEIVER_ERR_INVALID_ADDRESS;
    }

    /* Allow address reuse for rapid test iteration */
    int reuse = 1;
#ifdef _WIN32
    if (setsockopt(receiver->socket, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse)) != 0) {
#else
    if (setsockopt(receiver->socket, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) != 0) {
#endif
#ifdef _WIN32
        closesocket(receiver->socket);
        if (receiver->owns_winsock) {
            WSACleanup();
            receiver->owns_winsock = 0;
        }
#else
        close(receiver->socket);
#endif
        receiver->socket = UDP_SOCKET_INVALID;
        return UDP_RECEIVER_ERR_SETSOCKOPT_FAILED;
    }

    /* Bind socket */
#ifdef _WIN32
    int bind_result = bind(receiver->socket,
                           (const struct sockaddr *)&receiver->local_addr,
                           sizeof(receiver->local_addr));
#else
    int bind_result = bind(receiver->socket,
                           (const struct sockaddr *)&receiver->local_addr,
                           sizeof(receiver->local_addr));
#endif

    if (bind_result == -1) {
#ifdef _WIN32
        closesocket(receiver->socket);
        if (receiver->owns_winsock) {
            WSACleanup();
            receiver->owns_winsock = 0;
        }
#else
        close(receiver->socket);
#endif
        receiver->socket = UDP_SOCKET_INVALID;
        return UDP_RECEIVER_ERR_BIND_FAILED;
    }

    /* If port 0 was requested, get the actual assigned port */
    if (port == 0) {
#ifdef _WIN32
        int addr_len = sizeof(receiver->local_addr);
#else
        socklen_t addr_len = sizeof(receiver->local_addr);
#endif
        if (getsockname(receiver->socket,
                        (struct sockaddr *)&receiver->local_addr,
                        &addr_len) != 0) {
            /* Failed to get assigned port - clean up and return error */
#ifdef _WIN32
            closesocket(receiver->socket);
            if (receiver->owns_winsock) {
                WSACleanup();
                receiver->owns_winsock = 0;
            }
#else
            close(receiver->socket);
#endif
            receiver->socket = UDP_SOCKET_INVALID;
            return UDP_RECEIVER_ERR_BIND_FAILED;
        }
    }

    receiver->initialized = 1;
    return UDP_RECEIVER_OK;
}

int udp_receiver_receive(udp_receiver_t *receiver, int timeout_ms,
                         uint8_t *out_data, size_t *out_length) {
    if (receiver == NULL || out_data == NULL || out_length == NULL) {
        return UDP_RECEIVER_ERR_NULL_POINTER;
    }
    if (!receiver->initialized) {
        return UDP_RECEIVER_ERR_NOT_INITIALIZED;
    }
    if (timeout_ms < 0) {
        return UDP_RECEIVER_ERR_INVALID_TIMEOUT;
    }
    /* Guard against invalid OS socket handles */
#ifdef _WIN32
    if (receiver->socket == INVALID_SOCKET) {
#else
    if (receiver->socket < 0) {
#endif
        receiver->stats.receive_errors++;
        return UDP_RECEIVER_ERR_RECEIVE_FAILED;
    }

    /* Set receive timeout if specified */
    if (timeout_ms > 0) {
#ifdef _WIN32
        DWORD tv = (DWORD)timeout_ms;
        if (setsockopt(receiver->socket, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv)) != 0) {
            return UDP_RECEIVER_ERR_SETSOCKOPT_FAILED;
        }
#else
        struct timeval tv;
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        if (setsockopt(receiver->socket, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) != 0) {
            return UDP_RECEIVER_ERR_SETSOCKOPT_FAILED;
        }
#endif
    } else {
        /* Disable timeout for blocking mode */
#ifdef _WIN32
        DWORD tv = 0;
        if (setsockopt(receiver->socket, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv)) != 0) {
            return UDP_RECEIVER_ERR_SETSOCKOPT_FAILED;
        }
#else
        struct timeval tv = {0, 0};
        if (setsockopt(receiver->socket, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) != 0) {
            return UDP_RECEIVER_ERR_SETSOCKOPT_FAILED;
        }
#endif
    }

    struct sockaddr_in from_addr;
#ifdef _WIN32
    int from_len = sizeof(from_addr);
#else
    socklen_t from_len = sizeof(from_addr);
#endif

    /* Receive into buffer with +1 byte to detect oversized datagrams on POSIX */
    int received;
#ifdef _WIN32
    received = recvfrom(receiver->socket,
                        (char *)receiver->buffer,
                        UDP_RECEIVER_MAX_BUFFER_SIZE,
                        0,
                        (struct sockaddr *)&from_addr,
                        &from_len);
    if (received == SOCKET_ERROR) {
        int err = WSAGetLastError();
        if (err == WSAETIMEDOUT) {
            return UDP_RECEIVER_ERR_RECEIVE_TIMEOUT;
        }
        if (err == WSAEMSGSIZE) {
            /* Oversized datagram - received but truncated */
            receiver->stats.datagrams_received++;
            receiver->stats.invalid_size_packets++;
            return UDP_RECEIVER_ERR_INVALID_DATAGRAM_SIZE;
        }
        /* Other socket errors */
        receiver->stats.receive_errors++;
        return UDP_RECEIVER_ERR_RECEIVE_FAILED;
    }
    /* Check for zero-length datagram */
    if (received == 0) {
        receiver->stats.datagrams_received++;
        receiver->stats.invalid_size_packets++;
        return UDP_RECEIVER_ERR_INVALID_DATAGRAM_SIZE;
    }
#else
    ssize_t received_ssize = recvfrom(receiver->socket,
                                      receiver->buffer,
                                      UDP_RECEIVER_MAX_BUFFER_SIZE,
                                      0,
                                      (struct sockaddr *)&from_addr,
                                      &from_len);
    if (received_ssize < 0) {
        int err = errno;
        if (err == EAGAIN || err == EWOULDBLOCK || err == EINTR) {
            return UDP_RECEIVER_ERR_RECEIVE_TIMEOUT;
        }
        /* Other socket errors */
        receiver->stats.receive_errors++;
        return UDP_RECEIVER_ERR_RECEIVE_FAILED;
    }
    received = (int)received_ssize;
    /* Check for zero-length datagram */
    if (received == 0) {
        receiver->stats.datagrams_received++;
        receiver->stats.invalid_size_packets++;
        return UDP_RECEIVER_ERR_INVALID_DATAGRAM_SIZE;
    }
    /* Check for oversized datagram (buffer was 1043 bytes, so 1043 means truncated) */
    if (received == UDP_RECEIVER_MAX_BUFFER_SIZE) {
        receiver->stats.datagrams_received++;
        receiver->stats.invalid_size_packets++;
        return UDP_RECEIVER_ERR_INVALID_DATAGRAM_SIZE;
    }
#endif

    receiver->stats.datagrams_received++;

    /* Validate datagram size - exactly 1042 bytes required */
    if ((size_t)received != UDP_RECEIVER_HAB_DATAGRAM_SIZE) {
        receiver->stats.invalid_size_packets++;
        return UDP_RECEIVER_ERR_INVALID_DATAGRAM_SIZE;
    }

    /* Valid datagram - copy to output and update stats */
    memcpy(out_data, receiver->buffer, UDP_RECEIVER_HAB_DATAGRAM_SIZE);
    *out_length = UDP_RECEIVER_HAB_DATAGRAM_SIZE;

    receiver->stats.valid_packets++;
    receiver->stats.bytes_received += UDP_RECEIVER_HAB_DATAGRAM_SIZE;

    return UDP_RECEIVER_OK;
}

int udp_receiver_get_stats(const udp_receiver_t *receiver, udp_receiver_stats_t *stats) {
    if (receiver == NULL || stats == NULL) {
        return UDP_RECEIVER_ERR_NULL_POINTER;
    }

    *stats = receiver->stats;
    return UDP_RECEIVER_OK;
}

int udp_receiver_get_bound_port(const udp_receiver_t *receiver, uint16_t *port) {
    if (receiver == NULL || port == NULL) {
        return UDP_RECEIVER_ERR_NULL_POINTER;
    }
    if (!receiver->initialized) {
        return UDP_RECEIVER_ERR_NOT_INITIALIZED;
    }

    *port = ntohs(receiver->local_addr.sin_port);
    return UDP_RECEIVER_OK;
}

int udp_receiver_cleanup(udp_receiver_t *receiver) {
    if (receiver == NULL) {
        return UDP_RECEIVER_ERR_NULL_POINTER;
    }

    if (receiver->initialized && receiver->socket != UDP_SOCKET_INVALID) {
#ifdef _WIN32
        closesocket(receiver->socket);
        if (receiver->owns_winsock) {
            WSACleanup();
            receiver->owns_winsock = 0;
        }
#else
        close(receiver->socket);
#endif
        receiver->socket = UDP_SOCKET_INVALID;
        receiver->initialized = 0;
    }

    return UDP_RECEIVER_OK;
}