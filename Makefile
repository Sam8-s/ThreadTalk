# Compiler and flags required by BUILD_SPEC.md (section 2)
# -std=c11     : use the ISO C11 language standard
# -Wall -Wextra: enable broad compiler warnings to catch bugs early
# -pedantic    : enforce strict standard C compliance
# -pthread     : enable POSIX threads support (compile and link)
CC     = gcc
CFLAGS = -std=c11 -Wall -Wextra -pedantic -pthread

# Phony targets are not actual files on disk
.PHONY: all clean

# Step 1 placeholder target so `make` succeeds before .c files exist.
# In Step 2, this will compile server and client.
all:
	@echo "Step 1 complete: Makefile is valid. Source files will be added in Step 2."

# Remove build outputs (binaries and object files will be listed as we add them)
clean:
	@rm -f server client *.o
