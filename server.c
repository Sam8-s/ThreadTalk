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

/*
 * One slot per possible connected client (BUILD_SPEC.md section 5).
 * Every read or write of `clients` and `client_count` happens while
 * holding `clients_mutex`.
 */
typedef struct {
    int in_use;
    int fd;
    char name[MAX_NAME_LEN + 1]; /* unused until Step 4 usernames */
} client_slot_t;

static client_slot_t clients[MAX_CLIENTS];
static int client_count = 0;
static pthread_mutex_t clients_mutex = PTHREAD_MUTEX_INITIALIZER;

static void die_pthread(const char *what, int rc) {
    /*
     * pthread functions return an error code directly instead of setting errno,
     * so strerror(rc) must be used instead of perror().
     */
    fprintf(stderr, "%s: %s\n", what, strerror(rc));
    exit(EXIT_FAILURE);
}

static void lock_clients(void) {
    int rc = pthread_mutex_lock(&clients_mutex);
    if (rc != 0) {
        die_pthread("pthread_mutex_lock", rc);
    }
}

static void unlock_clients(void) {
    int rc = pthread_mutex_unlock(&clients_mutex);
    if (rc != 0) {
        die_pthread("pthread_mutex_unlock", rc);
    }
}

static void *client_thread(void *arg) {
    int slot = *(int *)arg;
    free(arg);

    /* Copy the socket fd while holding the mutex */
    lock_clients();
    int client_fd = clients[slot].fd;
    unlock_clients();

    /* Step 3: echo everything this client sends until disconnect or error */
    char buf[MAX_LINE_LEN + 2];
    for (;;) {
        ssize_t n = recv(client_fd, buf, sizeof(buf), 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("recv");
            break;
        }
        if (n == 0) {
            break;
        }
        if (send_all(client_fd, buf, (size_t)n) < 0) {
            perror("send_all");
            break;
        }
    }

    /* Release the slot under the mutex before closing the socket */
    lock_clients();
    clients[slot].in_use = 0;
    clients[slot].fd = -1;
    clients[slot].name[0] = '\0';
    client_count--;
    int active = client_count;
    unlock_clients();

    /* Only this client's thread closes its socket once spawned */
    if (close(client_fd) < 0) {
        perror("close(client_fd)");
    }

    printf("[slot %d] Client disconnected (active: %d/%d)\n",
           slot, active, MAX_CLIENTS);
    fflush(stdout);
    return NULL;
}

int main(void) {
    int listen_fd = -1;
    int exit_code = EXIT_FAILURE;

    for (int i = 0; i < MAX_CLIENTS; i++) {
        clients[i].in_use = 0;
        clients[i].fd = -1;
        clients[i].name[0] = '\0';
    }

    /* 1. Create an IPv4 TCP socket */
    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket");
        goto cleanup;
    }

    /* 2. Allow immediate restart on the same port after close */
    int opt = 1;
    if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        perror("setsockopt(SO_REUSEADDR)");
        goto cleanup;
    }

    /* 3. Bind to all local interfaces on port 8080 */
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(CHAT_PORT);

    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        goto cleanup;
    }

    /* 4. Listen with a backlog large enough for simultaneous test connections */
    if (listen(listen_fd, 64) < 0) {
        perror("listen");
        goto cleanup;
    }

    printf("Server listening on port %d (max %d clients, Step 3: multithreaded echo)...\n",
           CHAT_PORT, MAX_CLIENTS);
    fflush(stdout);

    /* 5. Accept loop: reserve a slot and spawn a detached thread per client */
    for (;;) {
        struct sockaddr_in client_addr;
        /* Reset client_len before every accept() because accept() modifies it */
        socklen_t client_len = sizeof(client_addr);
        int client_fd = accept(listen_fd, (struct sockaddr *)&client_addr, &client_len);
        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("accept");
            goto cleanup;
        }

        /* Find and reserve a free slot while holding the mutex */
        int slot = -1;
        int active = 0;
        lock_clients();
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (!clients[i].in_use) {
                clients[i].in_use = 1;
                clients[i].fd = client_fd;
                clients[i].name[0] = '\0';
                client_count++;
                slot = i;
                active = client_count;
                break;
            }
        }
        unlock_clients();

        if (slot < 0) {
            /* All 50 slots are occupied: refuse politely and close immediately */
            static const char full_msg[] = "ERR server full\n";
            if (send_all(client_fd, full_msg, sizeof(full_msg) - 1) < 0) {
                perror("send_all(full_msg)");
            }
            if (close(client_fd) < 0) {
                perror("close(full client_fd)");
            }
            printf("Rejected connection: server full (%d/%d)\n",
                   MAX_CLIENTS, MAX_CLIENTS);
            fflush(stdout);
            continue;
        }

        /*
         * Heap-allocate the slot index so each thread gets its own copy.
         * Passing &slot would be a race because the next loop iteration
         * could overwrite `slot` before the new thread reads it.
         */
        int *slot_arg = malloc(sizeof(*slot_arg));
        if (slot_arg == NULL) {
            perror("malloc");
            lock_clients();
            clients[slot].in_use = 0;
            clients[slot].fd = -1;
            clients[slot].name[0] = '\0';
            client_count--;
            unlock_clients();
            if (close(client_fd) < 0) {
                perror("close(client_fd)");
            }
            continue;
        }
        *slot_arg = slot;

        pthread_t tid;
        int rc = pthread_create(&tid, NULL, client_thread, slot_arg);
        if (rc != 0) {
            fprintf(stderr, "pthread_create: %s\n", strerror(rc));
            free(slot_arg);
            lock_clients();
            clients[slot].in_use = 0;
            clients[slot].fd = -1;
            clients[slot].name[0] = '\0';
            client_count--;
            unlock_clients();
            if (close(client_fd) < 0) {
                perror("close(client_fd)");
            }
            continue;
        }

        /*
         * Detach the thread so the OS automatically reclaims its resources
         * when it finishes, instead of requiring pthread_join().
         */
        rc = pthread_detach(tid);
        if (rc != 0) {
            fprintf(stderr, "pthread_detach: %s\n", strerror(rc));
        }

        char ip_buf[INET_ADDRSTRLEN];
        if (inet_ntop(AF_INET, &client_addr.sin_addr, ip_buf, sizeof(ip_buf)) != NULL) {
            printf("[slot %d] Client connected from %s:%u (active: %d/%d)\n",
                   slot, ip_buf, (unsigned)ntohs(client_addr.sin_port),
                   active, MAX_CLIENTS);
        } else {
            perror("inet_ntop");
            printf("[slot %d] Client connected (active: %d/%d)\n",
                   slot, active, MAX_CLIENTS);
        }
        fflush(stdout);
    }

    exit_code = EXIT_SUCCESS;

cleanup:
    if (listen_fd >= 0 && close(listen_fd) < 0) {
        perror("close(listen_fd)");
        exit_code = EXIT_FAILURE;
    }
    return exit_code;
}
