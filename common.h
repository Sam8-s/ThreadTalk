#ifndef COMMON_H
#define COMMON_H

/* stddef.h provides size_t so this header is self-contained */
#include <stddef.h>

/* Protocol limits from BUILD_SPEC.md section 4 */
#define CHAT_PORT    8080
#define MAX_CLIENTS  50
#define MAX_NAME_LEN 16
#define MAX_LINE_LEN 1024

/*
 * Send all `len` bytes from `buf` over socket `fd`.
 * Retries if interrupted by a signal (EINTR) and passes MSG_NOSIGNAL
 * so a closed peer returns EPIPE instead of killing the process with SIGPIPE.
 *
 * Returns 0 if all bytes were sent, or -1 on error (errno is preserved).
 */
int send_all(int fd, const char *buf, size_t len);

#endif /* COMMON_H */
