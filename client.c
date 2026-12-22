#define _POSIX_C_SOURCE 200809L

#include "common.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

typedef struct {
    int fd;
    pthread_mutex_t mutex;
    int local_closing; /* set by main thread when user exits (EOF or /quit) */
} client_state_t;

static int write_all_stdout(const char *buf, size_t len) {
    size_t total = 0;
    while (total < len) {
        ssize_t n = write(STDOUT_FILENO, buf + total, len - total);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        total += (size_t)n;
    }
    return 0;
}

static int is_local_closing(client_state_t *st) {
    int rc = pthread_mutex_lock(&st->mutex);
    if (rc != 0) {
        fprintf(stderr, "pthread_mutex_lock: %s\n", strerror(rc));
        return 1;
    }
    int closing = st->local_closing;
    rc = pthread_mutex_unlock(&st->mutex);
    if (rc != 0) {
        fprintf(stderr, "pthread_mutex_unlock: %s\n", strerror(rc));
        return 1;
    }
    return closing;
}

static void mark_local_closing(client_state_t *st) {
    int rc = pthread_mutex_lock(&st->mutex);
    if (rc != 0) {
        fprintf(stderr, "pthread_mutex_lock: %s\n", strerror(rc));
        return;
    }
    st->local_closing = 1;
    rc = pthread_mutex_unlock(&st->mutex);
    if (rc != 0) {
        fprintf(stderr, "pthread_mutex_unlock: %s\n", strerror(rc));
    }
}

/*
 * Dedicated receive thread: prints incoming server messages immediately
 * even while main() is blocked waiting on keyboard input (fgets).
 */
static void *recv_thread(void *arg) {
    client_state_t *st = (client_state_t *)arg;
    char buf[MAX_LINE_LEN + 128];

    for (;;) {
        ssize_t n = recv(st->fd, buf, sizeof(buf), 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("recv");
            break;
        }
        if (n == 0) {
            static const char msg[] = "Server closed the connection.\n";
            (void)write_all_stdout(msg, sizeof(msg) - 1);
            break;
        }
        if (write_all_stdout(buf, (size_t)n) < 0) {
            perror("write");
            break;
        }
    }

    /*
     * If the server closed while main() is still blocked inside fgets(stdin),
     * close the socket and exit immediately so the user does not have to press
     * Enter to quit. If main() initiated shutdown, simply return so main()
     * finishes pthread_join() and cleanup.
     */
    if (!is_local_closing(st)) {
        if (close(st->fd) < 0) {
            perror("close");
        }
        _exit(EXIT_SUCCESS);
    }

    return NULL;
}

int main(int argc, char *argv[]) {
    const char *server_ip = "127.0.0.1";
    int sock_fd = -1;
    int exit_code = EXIT_FAILURE;
    int mutex_ready = 0;
    int thread_started = 0;
    pthread_t tid;
    client_state_t state;

    if (argc > 2) {
        fprintf(stderr, "Usage: %s [server_ip]\n", argv[0]);
        return EXIT_FAILURE;
    }
    if (argc == 2) {
        server_ip = argv[1];
    }

    /* 1. Create and connect an IPv4 TCP socket */
    sock_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (sock_fd < 0) {
        perror("socket");
        goto cleanup;
    }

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

    if (connect(sock_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("connect");
        goto cleanup;
    }

    /* 2. Start the receive thread so incoming messages print immediately */
    state.fd = sock_fd;
    state.local_closing = 0;
    int rc = pthread_mutex_init(&state.mutex, NULL);
    if (rc != 0) {
        fprintf(stderr, "pthread_mutex_init: %s\n", strerror(rc));
        goto cleanup;
    }
    mutex_ready = 1;

    rc = pthread_create(&tid, NULL, recv_thread, &state);
    if (rc != 0) {
        fprintf(stderr, "pthread_create: %s\n", strerror(rc));
        goto cleanup;
    }
    thread_started = 1;

    /* 3. Main thread reads keyboard input and sends it to the server */
    char send_buf[MAX_LINE_LEN + 2];
    while (fgets(send_buf, sizeof(send_buf), stdin) != NULL) {
        size_t len = strlen(send_buf);
        if (len == 0) {
            continue;
        }
        if (send_all(sock_fd, send_buf, len) < 0) {
            perror("send_all");
            goto cleanup;
        }
        if (strcmp(send_buf, "/quit\n") == 0 || strcmp(send_buf, "/quit\r\n") == 0) {
            break;
        }
    }

    if (ferror(stdin)) {
        fprintf(stderr, "Error reading from stdin.\n");
        goto cleanup;
    }

    exit_code = EXIT_SUCCESS;

cleanup:
    if (thread_started) {
        mark_local_closing(&state);
        if (sock_fd >= 0 && shutdown(sock_fd, SHUT_WR) < 0 && errno != ENOTCONN) {
            perror("shutdown");
        }
        rc = pthread_join(tid, NULL);
        if (rc != 0) {
            fprintf(stderr, "pthread_join: %s\n", strerror(rc));
            exit_code = EXIT_FAILURE;
        }
    }
    if (mutex_ready) {
        rc = pthread_mutex_destroy(&state.mutex);
        if (rc != 0) {
            fprintf(stderr, "pthread_mutex_destroy: %s\n", strerror(rc));
            exit_code = EXIT_FAILURE;
        }
    }
    if (sock_fd >= 0 && close(sock_fd) < 0) {
        perror("close");
        exit_code = EXIT_FAILURE;
    }
    return exit_code;
}
