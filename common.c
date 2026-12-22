#define _POSIX_C_SOURCE 200809L

#include "common.h"

#include <errno.h>
#include <sys/socket.h>
#include <sys/types.h>

int send_all(int fd, const char *buf, size_t len) {
    size_t total_sent = 0;

    /*
     * TCP is a byte stream: a single send() is allowed to write fewer bytes
     * than requested (a "partial send"). Loop until all bytes are sent.
     */
    while (total_sent < len) {
        ssize_t n = send(fd, buf + total_sent, len - total_sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) {
                /* Interrupted by a signal before sending anything; safe to retry */
                continue;
            }
            return -1;
        }
        if (n == 0) {
            /* Guard against an unexpected zero-byte send causing an infinite loop */
            return -1;
        }
        total_sent += (size_t)n;
    }

    return 0;
}
