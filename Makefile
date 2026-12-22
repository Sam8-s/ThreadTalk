# Compiler and flags required by BUILD_SPEC.md (section 2)
# -std=c11     : use the ISO C11 language standard
# -Wall -Wextra: enable broad compiler warnings to catch bugs early
# -pedantic    : enforce strict standard C compliance
# -pthread     : enable POSIX threads support (compile and link)
CC     = gcc
CFLAGS = -std=c11 -Wall -Wextra -pedantic -pthread

# Phony targets are not actual files on disk
.PHONY: all clean

all: server client

server: server.o common.o
	$(CC) $(CFLAGS) -o server server.o common.o

client: client.o common.o
	$(CC) $(CFLAGS) -o client client.o common.o

server.o: server.c common.h
	$(CC) $(CFLAGS) -c server.c -o server.o

client.o: client.c common.h
	$(CC) $(CFLAGS) -c client.c -o client.o

common.o: common.c common.h
	$(CC) $(CFLAGS) -c common.c -o common.o

clean:
	rm -f server client *.o
