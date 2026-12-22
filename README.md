# Multithreaded TCP Chat Application

A group chat system with a multithreaded C11 POSIX TCP server, a C terminal client, and a browser UI connected through a Node.js WebSocket-to-TCP bridge.

```text
Browser <-> WebSocket <-> Node.js bridge <-> TCP (8080) <-> C server <-> TCP (8080) <-> terminal client
```

Clients never communicate directly with each other; all messages are routed through the C server.

## Features

- **C11 TCP Server (`server.c`)**:
  - Handles up to `50` concurrent clients (one detached `pthread` per client).
  - Fixed slot array, `client_count`, `pthread_mutex_t`, and `pthread_cond_t`.
  - Stateful buffered `read_line()` and partial-send-safe `send_all()` (`MSG_NOSIGNAL`, `EINTR` retry) in `common.h` / `common.c`.
  - Unique, case-sensitive usernames (`1-16` ASCII chars: `A-Z`, `a-z`, `0-9`, `_`) checked and claimed atomically under the mutex.
  - Public broadcast (`MSG`), private messaging (`PM` / `SENT`), online user list (`USERS`), `JOIN` / `LEFT` notices, and full `ERR` handling.
  - Rejects client lines over `1024` bytes (`ERR line too long`) while discarding through `\n` so the connection stays synced.
  - `SO_SNDTIMEO` set to `2` seconds per client socket so slow clients cannot block broadcasts indefinitely.
  - Graceful `SIGINT`/`SIGTERM` shutdown via a self-pipe and `poll()`, notifying all clients with `SYS Server shutting down`, shutting down sockets, and waiting on a condition variable until `client_count == 0`.
- **C Terminal Client (`client.c`)**:
  - Connects to port `8080` on `127.0.0.1` by default (optional IPv4 argument: `./client <server_ip>`).
  - Dedicated receive thread prints incoming messages while the main thread reads keyboard input with `fgets()`.
  - Exits cleanly on `/quit`, `Ctrl+D` (EOF), or server close.
- **Web Bridge & UI (`web/`)**:
  - Node.js bridge (`express` + `ws`) serves `web/public` on port `3000` and opens one TCP connection per WebSocket.
  - Buffers TCP chunks into complete `\n`-delimited lines; strips `\r`/`\n` from browser messages and appends exactly one `\n`.
  - Handles TCP errors without crashing if the C server is down.
  - Plain HTML/CSS/JS UI with username screen, online user list, click-to-PM, leave button, connection status, error messages, responsive laptop/phone layout, and `textContent`-only rendering (never `innerHTML`).

## Project Structure

```text
TCP_ChatServer/
  server.c        C11 multithreaded TCP chat server
  client.c        C11 terminal chat client
  common.h        Shared constants and helper declarations
  common.c        send_all() and buffered read_line()
  Makefile        all, debug, tsan, and clean targets
  test.sh         Automated nc test suite
  web/
    package.json  express and ws dependencies
    bridge.js     WebSocket-to-TCP bridge on port 3000
    public/
      index.html  Web UI markup
      style.css   Responsive styles
      app.js      WebSocket client (textContent only)
  BUILD_SPEC.md   Specification
  .gitignore
  README.md
```

## Requirements (Linux / WSL Ubuntu)

- `gcc`, `make`, `git` (`sudo apt update && sudo apt install -y build-essential git`)
- `netcat-openbsd` for `test.sh` (`sudo apt install -y netcat-openbsd`)
- `valgrind` for leak/FD checks (`sudo apt install -y valgrind`)
- `nodejs` and `npm` for the web bridge (`sudo apt install -y nodejs npm`)

Observed environment in WSL Ubuntu: `gcc 15.2.0`, `GNU Make 4.4.1`, `git 2.53.0`, `node v22.22.1`, `npm 10.9.2`.

## Build and Run

### 1. Build C server and terminal client

```bash
make clean && make
```

Compiler flags: `-std=c11 -Wall -Wextra -pedantic -pthread` (zero warnings required).

### 2. Start the C server

```bash
./server
```

Listens on port `8080`. Press `Ctrl+C` for a graceful shutdown.

### 3. Run the C terminal client

In another terminal:

```bash
./client
# or connect to another server IP:
./client 127.0.0.1
```

### 4. Start the web bridge and UI

In another terminal:

```bash
cd web
npm install
node bridge.js
```

Open `http://localhost:3000` in one or more browser tabs.

## Protocol Summary

Text over TCP on port `8080`, delimited by `\n` (trailing `\r` removed). Max `50` clients; max line `1024` bytes (excluding newline); username `1-16` chars (`A-Z a-z 0-9 _`, unique, case-sensitive).

**Client to server:**
- First non-empty line: username
- `/users`: list online users
- `/msg <user> <text>`: send a private message
- `/quit`: disconnect cleanly
- Any other non-empty line not starting with `/`: broadcast to all other named users

**Server to client:**
- `SYS Enter username:` — sent on connect
- `OK <name>` — username accepted
- `ERR <reason>` — invalid/taken username, server full, unknown command/user, missing text, line too long
- `MSG <from> <text>` — broadcast to all other named users
- `PM <from> <text>` — private message to recipient only
- `SENT <to> <text>` — confirmation to private message sender
- `JOIN <name>` / `LEFT <name>` — presence updates to other named users
- `USERS <count> <a,b,c>` — response to `/users`
- `SYS Server shutting down` — sent on server shutdown

Empty lines are ignored. Unnamed connections receive no chat messages.

## Testing

### Automated protocol and 50-client suite

With `./server` running in Terminal 1:

```bash
chmod +x test.sh
./test.sh
```

### Memory and file descriptor check (Valgrind)

Run `make clean` when switching build modes:

```bash
make clean && make debug
valgrind --leak-check=full --track-fds=yes ./server
```

Run `./test.sh` in a second terminal, then stop `./server` with `Ctrl+C` to inspect Valgrind's leak and open-FD summary.

### Data race check (ThreadSanitizer)

```bash
make clean && make tsan
./server
# If ThreadSanitizer reports an unexpected memory mapping:
setarch $(uname -m) -R ./server
```

Run `./test.sh` in a second terminal, then stop `./server` with `Ctrl+C`.

Return to a normal build afterward:

```bash
make clean && make
```

## Measured Test Results

Only results whose actual command output was verified during the build session are listed here:

- **Step 1 (environment & `make`):** Verified in WSL Ubuntu (`gcc 15.2.0`, `GNU Make 4.4.1`, `git 2.53.0`, `node v22.22.1`, `npm 10.9.2`); `make` exited cleanly with zero errors.
- **Step 3 (50-client limit):** Verified 50 concurrent connections (`[slot 0]` through `[slot 49]`, `active: 50/50`) and 51st connection rejected with `ERR server full` on both client and server (repeated twice).
- **Step 6 (warnings, long line, graceful shutdown & restart):**
  - `make clean && make` compiled `server` and `client` with zero warnings under `-std=c11 -Wall -Wextra -pedantic -pthread`.
  - Long-line test (`LongTest`): `1025`-char line returned `ERR line too long`, `1024`-char line was accepted, and `/users` returned `USERS 1 LongTest`.
  - `Ctrl+C` sent `SYS Server shutting down`, closed `Alice` (`active: 0/50`), exited the client cleanly, and allowed immediate restart of `./server` on port `8080`.
- **Not yet recorded in this README:** `./test.sh` full summary, Valgrind leak/FD report, ThreadSanitizer report, web UI browser test (two tabs + terminal client + `<b>hi</b>` XSS check + server-down check), and fresh-clone verification. Add the exact outputs here once you run them.

## Limitations

- **No encryption:** All TCP (`8080`) and WebSocket (`3000`) traffic is sent in plaintext (no TLS / `wss://`).
- **No passwords or authentication:** Anyone can pick any currently unused username.
- **No message history:** Messages are only relayed to currently connected users; there is no database or log replay.
- **Trusted local network only:** Designed for learning and local LAN use, not direct exposure to the public internet.
