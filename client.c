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

int main(int argc, char *argv[]) {
    const char *server_ip = "127.0.0.1";
    int sock_fd = -1;
    int exit_code = EXIT_FAILURE;

    if (argc > 2) {
        fprintf(stderr, "Usage: %s [server_ip]\n", argv[0]);
        return EXIT_FAILURE;
    }
    if (argc == 2) {
        server_ip = argv[1];
    }

    /* 1. Create an IPv4 TCP socket */
    sock_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (sock_fd < 0) {
        perror("socket");
        goto cleanup;
    }

    /* 2. Build the server address structure from IP string and port */
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(CHAT_PORT);

    int pton_rc = inet_pton(AF_INET, server_ip, &addr.sin_addr);
    if (pton_rc == 0) {
        fprintf(stderr, "Invalid IPv4 address: %s\n", server_ip);
        goto cleanup;
    }
    if (pton_rc < 0) {
        perror("inet_pton");
        goto cleanup;
    }

    /* 3. Establish the TCP connection to the server */
    if (connect(sock_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("connect");
        goto cleanup;
    }

    printf("Connected to %s:%d. Type text and press Enter (Ctrl+D to quit).\n",
           server_ip, CHAT_PORT);
    fflush(stdout);

    /*
     * 4. Read from keyboard, send to server, then receive back the same
     *    number of echoed bytes. Loop on recv() because TCP may split the
     *    echo across more than one packet.
     */
    char send_buf[MAX_LINE_LEN + 2]; /* room for text + '\n' + '\0' */
    char recv_buf[MAX_LINE_LEN + 2];

    while (fgets(send_buf, sizeof(send_buf), stdin) != NULL) {
        size_t len = strlen(send_buf);
        if (len == 0) {
            continue;
        }

        if (send_all(sock_fd, send_buf, len) < 0) {
            perror("send_all");
            goto cleanup;
        }

        size_t total_recv = 0;
        while (total_recv < len) {
            size_t remaining = len - total_recv;
            ssize_t n = recv(sock_fd, recv_buf, remaining, 0);
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                perror("recv");
                goto cleanup;
            }
            if (n == 0) {
                printf("Server closed the connection.\n");
                exit_code = EXIT_SUCCESS;
                goto cleanup;
            }

            if (fwrite(recv_buf, 1, (size_t)n, stdout) != (size_t)n) {
                fprintf(stderr, "Failed to write echo output to stdout.\n");
                goto cleanup;
            }
            if (fflush(stdout) == EOF) {
                perror("fflush");
                goto cleanup;
            }
            total_recv += (size_t)n;
        }
    }

    if (ferror(stdin)) {
        fprintf(stderr, "Error reading from stdin.\n");
        goto cleanup;
    }

    exit_code = EXIT_SUCCESS;

cleanup:
    if (sock_fd >= 0 && close(sock_fd) < 0) {
        perror("close");
        exit_code = EXIT_FAILURE;
    }
    return exit_code;
}
