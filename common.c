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

void line_reader_init(line_reader_t *r, int fd) {
    r->fd = fd;
    r->start = 0;
    r->end = 0;
}

int read_line(line_reader_t *r, char *out, size_t out_size) {
    if (out_size < 2) {
        errno = EINVAL;
        return READ_LINE_ERROR;
    }

    size_t max_len = out_size - 1;
    size_t len = 0;
    int pending_cr = 0; /* remembers a '\r' right at max_len in case '\n' follows */
    int discarding = 0; /* 1 after line exceeded max_len; drop bytes until '\n' */

    for (;;) {
        /* Refill the per-connection buffer when we run out of buffered bytes */
        if (r->start >= r->end) {
            ssize_t n = recv(r->fd, r->buf, sizeof(r->buf), 0);
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return READ_LINE_ERROR;
            }
            if (n == 0) {
                return READ_LINE_EOF;
            }
            r->start = 0;
            r->end = (size_t)n;
        }

        char c = r->buf[r->start++];

        if (c == '\n') {
            if (discarding) {
                return READ_LINE_TOO_LONG;
            }
            /* Remove one trailing '\r' (for Windows/telnet CRLF endings) */
            if (!pending_cr && len > 0 && out[len - 1] == '\r') {
                len--;
            }
            out[len] = '\0';
            return READ_LINE_OK;
        }

        if (discarding) {
            continue;
        }

        if (len < max_len) {
            out[len++] = c;
        } else if (!pending_cr && c == '\r') {
            /*
             * A '\r' at position max_len is still valid if the very next byte
             * is '\n' (since the '\r' is stripped). Any other byte makes it
             * too long.
             */
            pending_cr = 1;
        } else {
            discarding = 1;
        }
    }
}
