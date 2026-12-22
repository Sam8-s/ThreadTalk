#define _POSIX_C_SOURCE 200809L

#include "common.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

/* Room for "MSG " + 16-char name + " " + 1024-byte text + "\n\0" */
#define MAX_MSG_BUF (MAX_LINE_LEN + MAX_NAME_LEN + 64)

/* Send timeout so a slow client cannot hold clients_mutex indefinitely */
#define SEND_TIMEOUT_SEC 2

/*
 * One slot per possible connected client (BUILD_SPEC.md section 5).
 * Every read or write of `clients`, `client_count`, and `server_shutting_down`
 * happens while holding `clients_mutex`.
 */
typedef struct {
    int in_use;
    int fd;
    char name[MAX_NAME_LEN + 1]; /* empty string until username is accepted */
} client_slot_t;

static client_slot_t clients[MAX_CLIENTS];
static int client_count = 0;
static int server_shutting_down = 0;
static pthread_mutex_t clients_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t clients_cond = PTHREAD_COND_INITIALIZER;

/* Self-pipe used by the SIGINT/SIGTERM handler to wake up poll() safely */
static int shutdown_pipe[2] = { -1, -1 };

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

/*
 * Async-signal-safe handler: ONLY writes one byte to the self-pipe.
 * Preserves errno so interrupted code never sees a changed errno.
 */
static void handle_shutdown_signal(int sig) {
    (void)sig;
    int saved_errno = errno;
    char byte = 1;
    ssize_t n = write(shutdown_pipe[1], &byte, 1);
    (void)n; /* EAGAIN just means a shutdown byte is already queued */
    errno = saved_errno;
}

static int set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return -1;
    }
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        return -1;
    }
    return 0;
}

/*
 * Send a message to one slot while holding clients_mutex so messages from
 * different threads never interleave. If send_all() fails (including timeout),
 * shut down that socket so its own thread wakes up and handles cleanup.
 */
static int send_to_slot_locked(int slot, const char *msg, size_t len) {
    if (!clients[slot].in_use || clients[slot].fd < 0) {
        return -1;
    }
    if (send_all(clients[slot].fd, msg, len) < 0) {
        if (shutdown(clients[slot].fd, SHUT_RDWR) < 0 && errno != ENOTCONN) {
            perror("shutdown");
        }
        return -1;
    }
    return 0;
}

/*
 * Broadcast a message to all named clients except `exclude_slot`.
 * Unnamed connections receive no chat messages (BUILD_SPEC.md section 4).
 * Caller must hold clients_mutex.
 */
static void broadcast_locked(int exclude_slot, const char *msg, size_t len) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (i == exclude_slot) {
            continue;
        }
        if (clients[i].in_use && clients[i].name[0] != '\0') {
            (void)send_to_slot_locked(i, msg, len);
        }
    }
}

/*
 * Username rule (BUILD_SPEC.md section 4):
 * 1 to 16 ASCII characters from A-Z, a-z, 0-9, or '_'.
 */
static int is_valid_username(const char *name) {
    size_t len = strlen(name);
    if (len < 1 || len > MAX_NAME_LEN) {
        return 0;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        int ok = (c >= 'A' && c <= 'Z') ||
                 (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') ||
                 (c == '_');
        if (!ok) {
            return 0;
        }
    }
    return 1;
}

/*
 * Send the current online user list ("USERS <count> <a,b,c>\n") to `slot`.
 * Returns 0 on success, -1 if sending to `slot` failed.
 */
static int handle_users_cmd(int slot, char *out, size_t out_size) {
    char list[MAX_CLIENTS * (MAX_NAME_LEN + 1) + 1];
    size_t pos = 0;
    int count = 0;
    list[0] = '\0';

    lock_clients();
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (!clients[i].in_use || clients[i].name[0] == '\0') {
            continue;
        }
        if (count > 0 && pos < sizeof(list) - 1) {
            list[pos++] = ',';
        }
        size_t nlen = strlen(clients[i].name);
        if (pos + nlen < sizeof(list)) {
            memcpy(list + pos, clients[i].name, nlen);
            pos += nlen;
        }
        count++;
    }
    list[pos] = '\0';

    int sr = 0;
    int ulen = snprintf(out, out_size, "USERS %d %s\n", count, list);
    if (ulen > 0 && (size_t)ulen < out_size) {
        sr = send_to_slot_locked(slot, out, (size_t)ulen);
    }
    unlock_clients();
    return sr;
}

/*
 * Handle "/msg <user> <text>".
 * Sends "PM <from> <text>\n" only to the recipient and "SENT <to> <text>\n"
 * back to the sender. Returns 0 on success, -1 if sending to sender failed.
 */
static int handle_msg_cmd(int slot,
                          const char *my_name,
                          const char *line,
                          char *out,
                          size_t out_size) {
    if (strcmp(line, "/msg") == 0) {
        static const char err[] = "ERR missing user and text\n";
        lock_clients();
        int sr = send_to_slot_locked(slot, err, sizeof(err) - 1);
        unlock_clients();
        return sr;
    }

    const char *p = line + 5; /* skip "/msg " */
    while (*p == ' ') {
        p++;
    }
    if (*p == '\0') {
        static const char err[] = "ERR missing user and text\n";
        lock_clients();
        int sr = send_to_slot_locked(slot, err, sizeof(err) - 1);
        unlock_clients();
        return sr;
    }

    const char *target_start = p;
    while (*p != '\0' && *p != ' ') {
        p++;
    }
    size_t target_len = (size_t)(p - target_start);

    while (*p == ' ') {
        p++;
    }
    if (*p == '\0') {
        static const char err[] = "ERR missing text\n";
        lock_clients();
        int sr = send_to_slot_locked(slot, err, sizeof(err) - 1);
        unlock_clients();
        return sr;
    }

    if (target_len > MAX_NAME_LEN) {
        static const char err[] = "ERR unknown user\n";
        lock_clients();
        int sr = send_to_slot_locked(slot, err, sizeof(err) - 1);
        unlock_clients();
        return sr;
    }

    char target[MAX_NAME_LEN + 1];
    memcpy(target, target_start, target_len);
    target[target_len] = '\0';

    int sr = 0;
    lock_clients();
    int target_slot = -1;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].in_use &&
            clients[i].name[0] != '\0' &&
            strcmp(clients[i].name, target) == 0) {
            target_slot = i;
            break;
        }
    }

    if (target_slot < 0) {
        static const char err[] = "ERR unknown user\n";
        sr = send_to_slot_locked(slot, err, sizeof(err) - 1);
        unlock_clients();
        return sr;
    }

    int pm_len = snprintf(out, out_size, "PM %s %s\n", my_name, p);
    if (pm_len < 0 || (size_t)pm_len >= out_size) {
        unlock_clients();
        return 0;
    }

    if (send_to_slot_locked(target_slot, out, (size_t)pm_len) < 0) {
        static const char err[] = "ERR failed to deliver message\n";
        sr = send_to_slot_locked(slot, err, sizeof(err) - 1);
        unlock_clients();
        return sr;
    }

    int sent_len = snprintf(out, out_size, "SENT %s %s\n", target, p);
    if (sent_len > 0 && (size_t)sent_len < out_size) {
        sr = send_to_slot_locked(slot, out, (size_t)sent_len);
    }
    unlock_clients();
    return sr;
}

static void *client_thread(void *arg) {
    int slot = *(int *)arg;
    free(arg);

    /* Copy the socket fd while holding the mutex */
    lock_clients();
    int client_fd = clients[slot].fd;
    unlock_clients();

    line_reader_t reader;
    line_reader_init(&reader, client_fd);

    char line[MAX_LINE_LEN + 1];
    char out[MAX_MSG_BUF];
    char my_name[MAX_NAME_LEN + 1];
    my_name[0] = '\0';

    /* 1. Prompt for a unique valid username */
    static const char prompt[] = "SYS Enter username:\n";
    lock_clients();
    int prompt_rc = send_to_slot_locked(slot, prompt, sizeof(prompt) - 1);
    unlock_clients();
    if (prompt_rc < 0) {
        goto cleanup;
    }

    while (my_name[0] == '\0') {
        int r = read_line(&reader, line, sizeof(line));
        if (r == READ_LINE_EOF || r == READ_LINE_ERROR) {
            goto cleanup;
        }
        if (r == READ_LINE_TOO_LONG) {
            static const char err[] = "ERR line too long\n";
            lock_clients();
            int sr = send_to_slot_locked(slot, err, sizeof(err) - 1);
            unlock_clients();
            if (sr < 0) {
                goto cleanup;
            }
            continue;
        }

        /* Empty lines are ignored (BUILD_SPEC.md section 4) */
        if (line[0] == '\0') {
            continue;
        }

        if (!is_valid_username(line)) {
            static const char err[] =
                "ERR invalid username (use 1-16 chars: A-Z, a-z, 0-9, _)\n";
            lock_clients();
            int sr = send_to_slot_locked(slot, err, sizeof(err) - 1);
            unlock_clients();
            if (sr < 0) {
                goto cleanup;
            }
            continue;
        }

        /* Check uniqueness and claim the name under the same lock */
        size_t name_len = strlen(line);
        int taken = 0;

        lock_clients();
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (clients[i].in_use &&
                clients[i].name[0] != '\0' &&
                strcmp(clients[i].name, line) == 0) {
                taken = 1;
                break;
            }
        }

        if (taken) {
            static const char err[] = "ERR username taken\n";
            int sr = send_to_slot_locked(slot, err, sizeof(err) - 1);
            unlock_clients();
            if (sr < 0) {
                goto cleanup;
            }
            continue;
        }

        memcpy(clients[slot].name, line, name_len + 1);
        memcpy(my_name, line, name_len + 1);

        int ok_len = snprintf(out, sizeof(out), "OK %s\n", my_name);
        if (ok_len > 0 && (size_t)ok_len < sizeof(out)) {
            (void)send_to_slot_locked(slot, out, (size_t)ok_len);
        }

        int join_len = snprintf(out, sizeof(out), "JOIN %s\n", my_name);
        if (join_len > 0 && (size_t)join_len < sizeof(out)) {
            broadcast_locked(slot, out, (size_t)join_len);
        }
        unlock_clients();

        printf("[slot %d] Joined as '%s'\n", slot, my_name);
        fflush(stdout);
    }

    /* 2. Chat loop: handle slash commands or broadcast plain text */
    for (;;) {
        int r = read_line(&reader, line, sizeof(line));
        if (r == READ_LINE_EOF || r == READ_LINE_ERROR) {
            break;
        }
        if (r == READ_LINE_TOO_LONG) {
            static const char err[] = "ERR line too long\n";
            lock_clients();
            int sr = send_to_slot_locked(slot, err, sizeof(err) - 1);
            unlock_clients();
            if (sr < 0) {
                break;
            }
            continue;
        }

        if (line[0] == '\0') {
            continue;
        }

        if (line[0] == '/') {
            if (strcmp(line, "/quit") == 0) {
                break;
            }
            if (strcmp(line, "/users") == 0) {
                if (handle_users_cmd(slot, out, sizeof(out)) < 0) {
                    break;
                }
                continue;
            }
            if (strcmp(line, "/msg") == 0 || strncmp(line, "/msg ", 5) == 0) {
                if (handle_msg_cmd(slot, my_name, line, out, sizeof(out)) < 0) {
                    break;
                }
                continue;
            }

            static const char err[] = "ERR unknown command\n";
            lock_clients();
            int sr = send_to_slot_locked(slot, err, sizeof(err) - 1);
            unlock_clients();
            if (sr < 0) {
                break;
            }
            continue;
        }

        int msg_len = snprintf(out, sizeof(out), "MSG %s %s\n", my_name, line);
        if (msg_len < 0 || (size_t)msg_len >= sizeof(out)) {
            continue;
        }

        lock_clients();
        broadcast_locked(slot, out, (size_t)msg_len);
        unlock_clients();
    }

cleanup:
    /*
     * Free the slot and announce LEFT (unless shutting down) under the mutex,
     * then close the socket, and only then decrement client_count and signal
     * clients_cond so main() does not exit while any fd is still open.
     */
    lock_clients();
    int had_name = (clients[slot].name[0] != '\0');
    int announce_left = (had_name && !server_shutting_down);
    clients[slot].name[0] = '\0';
    clients[slot].in_use = 0;
    clients[slot].fd = -1;

    if (announce_left) {
        int left_len = snprintf(out, sizeof(out), "LEFT %s\n", my_name);
        if (left_len > 0 && (size_t)left_len < sizeof(out)) {
            broadcast_locked(slot, out, (size_t)left_len);
        }
    }
    unlock_clients();

    /* Only this client's thread closes its socket once spawned */
    if (close(client_fd) < 0) {
        perror("close(client_fd)");
    }

    lock_clients();
    client_count--;
    int active = client_count;
    if (active == 0) {
        int crc = pthread_cond_signal(&clients_cond);
        if (crc != 0) {
            die_pthread("pthread_cond_signal", crc);
        }
    }
    unlock_clients();

    if (had_name) {
        printf("[slot %d] '%s' disconnected (active: %d/%d)\n",
               slot, my_name, active, MAX_CLIENTS);
    } else {
        printf("[slot %d] Unnamed client disconnected (active: %d/%d)\n",
               slot, active, MAX_CLIENTS);
    }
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

    /* 1. Create the self-pipe BEFORE installing signal handlers */
    if (pipe(shutdown_pipe) < 0) {
        perror("pipe");
        goto cleanup;
    }
    if (set_nonblocking(shutdown_pipe[0]) < 0 ||
        set_nonblocking(shutdown_pipe[1]) < 0) {
        perror("fcntl(shutdown_pipe)");
        goto cleanup;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_shutdown_signal;
    if (sigemptyset(&sa.sa_mask) < 0) {
        perror("sigemptyset");
        goto cleanup;
    }
    sa.sa_flags = 0;
    if (sigaction(SIGINT, &sa, NULL) < 0 || sigaction(SIGTERM, &sa, NULL) < 0) {
        perror("sigaction");
        goto cleanup;
    }

    /* 2. Create an IPv4 TCP socket */
    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket");
        goto cleanup;
    }

    /* 3. Allow immediate restart on the same port after close */
    int opt = 1;
    if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        perror("setsockopt(SO_REUSEADDR)");
        goto cleanup;
    }

    /* 4. Bind to all local interfaces on port 8080 */
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(CHAT_PORT);

    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        goto cleanup;
    }

    /* 5. Listen with a backlog large enough for simultaneous connections */
    if (listen(listen_fd, 64) < 0) {
        perror("listen");
        goto cleanup;
    }

    /*
     * Non-blocking listen_fd avoids blocking inside accept() if a signal
     * arrives between poll() returning and accept() running.
     */
    if (set_nonblocking(listen_fd) < 0) {
        perror("fcntl(listen_fd)");
        goto cleanup;
    }

    printf("Server listening on port %d (max %d clients, press Ctrl+C to shut down)...\n",
           CHAT_PORT, MAX_CLIENTS);
    fflush(stdout);

    /* 6. poll() on both the listening socket and the shutdown self-pipe */
    struct pollfd fds[2];
    fds[0].fd = listen_fd;
    fds[0].events = POLLIN;
    fds[1].fd = shutdown_pipe[0];
    fds[1].events = POLLIN;

    int graceful_shutdown = 0;

    for (;;) {
        fds[0].revents = 0;
        fds[1].revents = 0;

        int prc = poll(fds, 2, -1);
        if (prc < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("poll");
            goto cleanup;
        }

        if (fds[1].revents & (POLLIN | POLLERR | POLLHUP)) {
            graceful_shutdown = 1;
            break;
        }

        if (!(fds[0].revents & POLLIN)) {
            continue;
        }

        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);
        int client_fd = accept(listen_fd, (struct sockaddr *)&client_addr, &client_len);
        if (client_fd < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            perror("accept");
            goto cleanup;
        }

        /* Apply a 2-second send timeout so a slow client cannot stall everyone */
        struct timeval snd_tv;
        snd_tv.tv_sec = SEND_TIMEOUT_SEC;
        snd_tv.tv_usec = 0;
        if (setsockopt(client_fd, SOL_SOCKET, SO_SNDTIMEO,
                       &snd_tv, sizeof(snd_tv)) < 0) {
            perror("setsockopt(SO_SNDTIMEO)");
            if (close(client_fd) < 0) {
                perror("close(client_fd)");
            }
            continue;
        }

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

        rc = pthread_detach(tid);
        if (rc != 0) {
            fprintf(stderr, "pthread_detach: %s\n", strerror(rc));
        }

        char ip_buf[INET_ADDRSTRLEN];
        if (inet_ntop(AF_INET, &client_addr.sin_addr, ip_buf, sizeof(ip_buf)) != NULL) {
            printf("[slot %d] Connected from %s:%u (active: %d/%d)\n",
                   slot, ip_buf, (unsigned)ntohs(client_addr.sin_port),
                   active, MAX_CLIENTS);
        } else {
            perror("inet_ntop");
            printf("[slot %d] Connected (active: %d/%d)\n",
                   slot, active, MAX_CLIENTS);
        }
        fflush(stdout);
    }

    if (graceful_shutdown) {
        printf("\nShutting down server...\n");
        fflush(stdout);

        /* Stop accepting new connections first */
        if (close(listen_fd) < 0) {
            perror("close(listen_fd)");
        }
        listen_fd = -1;

        /* Notify all connected clients and wake up their threads */
        static const char shutdown_msg[] = "SYS Server shutting down\n";
        lock_clients();
        server_shutting_down = 1;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (clients[i].in_use && clients[i].fd >= 0) {
                (void)send_all(clients[i].fd, shutdown_msg,
                               sizeof(shutdown_msg) - 1);
                if (shutdown(clients[i].fd, SHUT_RDWR) < 0 && errno != ENOTCONN) {
                    perror("shutdown");
                }
            }
        }

        /* Wait until every client thread has closed its socket and exited */
        while (client_count > 0) {
            int wrc = pthread_cond_wait(&clients_cond, &clients_mutex);
            if (wrc != 0) {
                die_pthread("pthread_cond_wait", wrc);
            }
        }
        unlock_clients();

        printf("All clients disconnected. Server exited cleanly.\n");
        fflush(stdout);
    }

    exit_code = EXIT_SUCCESS;

cleanup:
    if (listen_fd >= 0 && close(listen_fd) < 0) {
        perror("close(listen_fd)");
        exit_code = EXIT_FAILURE;
    }
    if (shutdown_pipe[0] >= 0 && close(shutdown_pipe[0]) < 0) {
        perror("close(shutdown_pipe[0])");
        exit_code = EXIT_FAILURE;
    }
    if (shutdown_pipe[1] >= 0 && close(shutdown_pipe[1]) < 0) {
        perror("close(shutdown_pipe[1])");
        exit_code = EXIT_FAILURE;
    }
    return exit_code;
}
