# BUILD_SPEC: Multithreaded TCP Chat Application

## 0. Instructions to the AI agent

Read this whole file before doing anything. It is the single source of truth.

- Act as a mentor. The user is on Windows with WSL Ubuntu, is new to Linux and must explain this code in interviews.
- Build ONE step at a time (section 6). After each step, stop and wait for the user to type `next`.
- Do not skip, merge or reorder steps. Do not add features or libraries that are not listed here.
- If something is unclear or conflicts, ask before writing code.
- Never say a command or test passed unless you saw its output. If you cannot run it, ask the user to paste the output.
- When something fails, explain the root cause first, then make the smallest fix and rerun the earlier tests.

For every step, report in this order:
1. Goal
2. Theory in simple words
3. Files created or changed
4. Code, with comments explaining why
5. Explanation of each new function and system call
6. Exact commands to build, run and test
7. Expected output
8. Common errors and fixes
9. Three interview questions with answers
10. Git commit command

## 1. What we are building

A group chat: a C server, a C terminal client and a web UI.

`Browser <-> WebSocket <-> Node.js bridge <-> TCP <-> C server <-> TCP <-> terminal client`

Clients never talk to each other directly. Everything goes through the server.

## 2. Tech and rules

- C11, POSIX sockets, pthreads, gcc, make. Linux (WSL Ubuntu).
- Web: Node.js with `express` and `ws`; plain HTML, CSS and JavaScript. No frontend framework, no database.
- Start sources with `#define _POSIX_C_SOURCE 200809L`.
- Flags: `-std=c11 -Wall -Wextra -pedantic -pthread`, with zero warnings.
- Check the return value of every system and pthread call.
- Never use `gets`, `strcpy`, `strcat` or `sprintf`. Use `snprintf` and `memcpy` with length checks.

## 3. Folder structure

```
tcp-chat/
  server.c   client.c   common.h   common.c
  Makefile   test.sh    README.md  .gitignore   BUILD_SPEC.md
  web/bridge.js   web/package.json
  web/public/index.html   style.css   app.js
```

## 4. Protocol (follow exactly)

Text over TCP. Every message ends with `\n`. A trailing `\r` is removed.

Limits: port 8080; 50 connected clients; username of 1 to 16 characters from `A-Z a-z 0-9 _`, unique and case-sensitive; client line at most 1024 bytes, excluding the newline.

Client to server:

| Line | Meaning |
|---|---|
| first line | username |
| `/users` | list online users |
| `/msg <user> <text>` | private message |
| `/quit` | leave |
| any other text not starting with `/` | broadcast |

Server to client:

| Line | When |
|---|---|
| `SYS Enter username:` | on connect |
| `OK <name>` | username accepted |
| `ERR <reason>` | bad or taken name (ask again), server full, unknown command or user, missing text, line too long |
| `MSG <from> <text>` | broadcast, sent to all named users except the sender |
| `PM <from> <text>` | private message, to the recipient only |
| `SENT <to> <text>` | confirmation to the private sender |
| `JOIN <name>` / `LEFT <name>` | to all other named users |
| `USERS <count> <a,b,c>` | reply to `/users` |
| `SYS Server shutting down` | on shutdown |

Empty lines are ignored. Unnamed connections receive no chat messages.

## 5. Design

**Shared data:** an array of 50 client slots (`in_use`, `fd`, `name`), a client count, one mutex and one condition variable. Every read or write of the slots happens with the mutex locked.

**common.h / common.c:**
- `int send_all(int fd, const char *buf, size_t len)`: loop until all bytes are sent, retry on `EINTR`, use `MSG_NOSIGNAL`.
- `int read_line(...)`: keep a per-connection buffer, because one `recv` may hold half a line or several lines. Report a complete line, disconnect, error or line too long. For a long line, discard up to the next newline.

**Server main thread:** `socket`, `setsockopt(SO_REUSEADDR)`, `bind`, `listen`, then `poll` on the listening socket and a self-pipe. On a new connection, reserve a slot (or send `ERR server full` and close), then `pthread_create` and `pthread_detach`.

**Client thread:** ask for a username, check it and claim it under the same lock, announce `JOIN`, handle lines until `/quit` or disconnect, then free the slot, announce `LEFT`, close the socket and signal the condition variable. Only this thread closes its socket.

**Sending:** send while holding the mutex, so two messages never mix. Set `SO_SNDTIMEO` to 2 seconds on each client socket so a slow client cannot block everyone for long. If a send fails, call `shutdown()` on that socket and let its own thread clean up.

**Ctrl+C:** the `SIGINT`/`SIGTERM` handler only writes one byte to the self-pipe. The main thread then stops accepting, notifies clients, calls `shutdown()` on each socket, waits on the condition variable until the count is 0 and exits.

**Terminal client:** takes the server IP as an optional argument (default `127.0.0.1`). One thread receives and prints; the main thread reads the keyboard with `fgets`. Exit cleanly on `/quit`, end of input or server close.

**Web bridge:** serves `web/public` on port 3000 and opens one TCP connection per WebSocket. It buffers TCP data and forwards complete lines. It removes newlines from browser messages and adds exactly one. When either side closes or errors, close the other. It must not crash if the C server is down.

**Web UI:** username screen, chat area, online user list, private messaging by clicking a user, leave button, connection status and error messages. Update the list from `JOIN` and `LEFT`, and request `/users` after `OK`. Use `textContent` only, never `innerHTML`, for received data. Works on phone and laptop widths.

## 6. Build steps

Move on only when the "Done when" check passes.

| Step | Build | Done when |
|---|---|---|
| 1 | Check `gcc`, `make`, `git`, `node`; folders, `Makefile`, `.gitignore`, `git init` | `make` runs without errors |
| 2 | One server, one client, echo, `send_all` | Typed text comes back |
| 3 | A thread per client, slots, 50 limit | Three clients echo at once; the 51st is refused |
| 4 | `read_line`, usernames, mutex, broadcast, join and leave, receive thread | Three users chat; duplicate name refused; closing a terminal does not stop others |
| 5 | `/users`, `/msg`, `/quit`, all `ERR` cases | A third user cannot see a private message |
| 6 | Long input, send timeout, clean shutdown | Long line rejected; server restarts immediately after Ctrl+C |
| 7 | `test.sh` using `nc`; `make debug` and `make tsan` | 50 clients pass; no leaks or races reported |
| 8 | Bridge and web UI | Two browser tabs and one terminal client chat together; `<b>hi</b>` shows as plain text |
| 9 | `README.md`, GitHub push | A fresh clone builds and runs from the README |

Notes for step 7: run `make clean` between builds. Run Valgrind with `valgrind --leak-check=full --track-fds=yes ./server` and stop it with Ctrl+C. If ThreadSanitizer reports an unexpected memory mapping, run `setarch $(uname -m) -R ./server`. Install Node with `sudo apt install nodejs npm`.

## 7. Final checklist

Before declaring the project complete, go through sections 2 to 6 line by line. Show a table of each requirement, how it was tested and the result (pass, fail or not tested). Fix failures. The README must include only measured results, and list the limitations: no encryption, no passwords, no message history, intended for a trusted local network.

## Start

Confirm you have read this file, summarise the plan in five lines, ask any questions, then begin Step 1 only.
