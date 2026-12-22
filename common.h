#ifndef COMMON_H
#define COMMON_H

/* stddef.h provides size_t so this header is self-contained */
#include <stddef.h>

/* Protocol limits from BUILD_SPEC.md section 4 */
#define CHAT_PORT    8080
#define MAX_CLIENTS  50
#define MAX_NAME_LEN 16
#define MAX_LINE_LEN 1024

/* Return codes for read_line() */
#define READ_LINE_OK        1
#define READ_LINE_EOF       0
#define READ_LINE_ERROR    -1
#define READ_LINE_TOO_LONG -2

/*
 * Per-connection input buffer used by read_line().
 * TCP may deliver half a line or several lines in a single recv(),
 * so leftover bytes stay here until the next read_line() call.
 */
typedef struct {
    int fd;
    char buf[MAX_LINE_LEN + 2];
    size_t start;
    size_t end;
} line_reader_t;

/*
 * Send all `len` bytes from `buf` over socket `fd`.
 * Retries if interrupted by a signal (EINTR) and passes MSG_NOSIGNAL
 * so a closed peer returns EPIPE instead of killing the process with SIGPIPE.
 *
 * Returns 0 if all bytes were sent, or -1 on error (errno is preserved).
 */
int send_all(int fd, const char *buf, size_t len);

/* Initialize a line_reader_t for socket `fd`. */
void line_reader_init(line_reader_t *r, int fd);

/*
 * Read one newline-terminated line into `out` (size must be >= 2; normally
 * MAX_LINE_LEN + 1). The '\n' and a single trailing '\r' are removed.
 * If a line exceeds `out_size - 1` bytes, the remainder up to the next '\n'
 * is discarded and READ_LINE_TOO_LONG is returned.
 *
 * Returns READ_LINE_OK (1), READ_LINE_EOF (0), READ_LINE_ERROR (-1),
 * or READ_LINE_TOO_LONG (-2).
 */
int read_line(line_reader_t *r, char *out, size_t out_size);

#endif /* COMMON_H */
