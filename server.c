#define _POSIX_C_SOURCE 200809L

#include "common.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

int main(void) {
    int listen_fd = -1;
    int client_fd = -1;
    int exit_code = EXIT_FAILURE;

    /* 1. Create an IPv4 TCP socket */
    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket");
        goto cleanup;
    }

    /*
     * 2. Allow reusing the port immediately after restart, even if old
     *    connections are still in the TCP TIME_WAIT state.
     */
    int opt = 1;
    if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        perror("setsockopt(SO_REUSEADDR)");
        goto cleanup;
    }

    /* 3. Bind the socket to all local interfaces (0.0.0.0) on port 8080 */
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(CHAT_PORT);

    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        goto cleanup;
    }

    /* 4. Mark the socket as passive so the kernel queues incoming connections */
    if (listen(listen_fd, 16) < 0) {
        perror("listen");
        goto cleanup;
    }

    printf("Server listening on port %d (Step 2: single client echo)...\n", CHAT_PORT);
    fflush(stdout);

    /* 5. Wait for and accept one client connection (retry if interrupted) */
    struct sockaddr_in client_addr;
    socklen_t client_len = sizeof(client_addr);
    for (;;) {
        client_fd = accept(listen_fd, (struct sockaddr *)&client_addr, &client_len);
        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("accept");
            goto cleanup;
        }
        break;
    }

    char ip_buf[INET_ADDRSTRLEN];
    if (inet_ntop(AF_INET, &client_addr.sin_addr, ip_buf, sizeof(ip_buf)) == NULL) {
        perror("inet_ntop");
        goto cleanup;
    }
    printf("Client connected from %s:%u\n", ip_buf, (unsigned)ntohs(client_addr.sin_port));
    fflush(stdout);

    /* 6. Echo everything the client sends until disconnect or error */
    char buf[MAX_LINE_LEN + 2];
    for (;;) {
        ssize_t n = recv(client_fd, buf, sizeof(buf), 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("recv");
            goto cleanup;
        }
        if (n == 0) {
            /* Peer performed an orderly TCP shutdown (EOF) */
            printf("Client disconnected.\n");
            break;
        }

        if (send_all(client_fd, buf, (size_t)n) < 0) {
            perror("send_all");
            goto cleanup;
        }
    }

    exit_code = EXIT_SUCCESS;

cleanup:
    if (client_fd >= 0 && close(client_fd) < 0) {
        perror("close(client_fd)");
        exit_code = EXIT_FAILURE;
    }
    if (listen_fd >= 0 && close(listen_fd) < 0) {
        perror("close(listen_fd)");
        exit_code = EXIT_FAILURE;
    }
    return exit_code;
}
