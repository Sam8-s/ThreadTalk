#!/usr/bin/env bash
# End-to-end protocol and concurrency test suite for the TCP chat server.
# Uses nc (netcat-openbsd). Start ./server on port 8080 before running.

set -u

HOST="127.0.0.1"
PORT="8080"

PASS_COUNT=0
FAIL_COUNT=0
BG_PIDS=()

TMPDIR_TEST="$(mktemp -d)"

cleanup() {
    # Tell any waiting 50-client subshells to exit
    touch "$TMPDIR_TEST/go_quit" 2>/dev/null || true
    for pid in "${BG_PIDS[@]}"; do
        kill "$pid" 2>/dev/null || true
    done
    wait 2>/dev/null || true
    rm -rf "$TMPDIR_TEST"
}
trap cleanup EXIT

pass() {
    printf '[PASS] %s\n' "$1"
    PASS_COUNT=$((PASS_COUNT + 1))
}

fail() {
    printf '[FAIL] %s\n' "$1"
    if [ -n "${2:-}" ]; then
        printf '       %s\n' "$2"
    fi
    FAIL_COUNT=$((FAIL_COUNT + 1))
}

assert_contains() {
    local file="$1"
    local expected="$2"
    local label="$3"
    if grep -Fq -- "$expected" "$file"; then
        pass "$label"
    else
        fail "$label" "Expected '$expected' in output: $(tr '\n' '|' < "$file")"
    fi
}

assert_not_contains() {
    local file="$1"
    local forbidden="$2"
    local label="$3"
    if grep -Fq -- "$forbidden" "$file"; then
        fail "$label" "Did NOT expect '$forbidden' in output: $(tr '\n' '|' < "$file")"
    else
        pass "$label"
    fi
}

# Verify nc is installed and server is reachable
if ! command -v nc >/dev/null 2>&1; then
    echo "Error: nc not found. Install with: sudo apt install -y netcat-openbsd"
    exit 1
fi

if ! nc -z -w 1 "$HOST" "$PORT" >/dev/null 2>&1; then
    echo "Error: server is not listening on $HOST:$PORT."
    echo "Start ./server in another terminal first, then run ./test.sh"
    exit 1
fi

echo "=== Running TCP Chat Server tests against $HOST:$PORT ==="

# ------------------------------------------------------------------
# Test 1: Username rules, empty lines, duplicate (case-sensitive),
#         broadcast, unnamed client isolation, /users, /msg privacy,
#         all ERR cases, and /quit
# ------------------------------------------------------------------
FLAG_STOP_1="$TMPDIR_TEST/stop1"

# Client A (Alice_1): tests invalid name, empty line, login, broadcast,
# /users, /msg (valid + errors), unknown commands, and /quit
(
    printf '\n'
    printf 'bad name!\n'
    printf 'Alice_1\n'
    sleep 0.5
    printf 'hello everyone\n'
    sleep 0.3
    printf '/users\n'
    sleep 0.2
    printf '/msg alice_1 secret_xyz\n'
    sleep 0.2
    printf '/msg Ghost hi\n'
    printf '/msg alice_1\n'
    printf '/msg\n'
    printf '/unknowncmd\n'
    printf '/msgfoo\n'
    printf '/users extra\n'
    while [ ! -f "$FLAG_STOP_1" ]; do
        sleep 0.1
    done
    printf '/quit\n'
) | nc -N "$HOST" "$PORT" > "$TMPDIR_TEST/alice.out" 2>&1 &
BG_PIDS+=("$!")

# Client B (alice_1): tests duplicate refusal, case-sensitivity, receives broadcast & PM
(
    sleep 0.2
    printf 'Alice_1\n'
    printf 'alice_1\n'
    while [ ! -f "$FLAG_STOP_1" ]; do
        sleep 0.1
    done
    printf '/quit\n'
) | nc -N "$HOST" "$PORT" > "$TMPDIR_TEST/bob.out" 2>&1 &
BG_PIDS+=("$!")

# Client C (Charlie): third named user, MUST NOT see private message
(
    sleep 0.35
    printf 'Charlie\n'
    while [ ! -f "$FLAG_STOP_1" ]; do
        sleep 0.1
    done
    printf '/quit\n'
) | nc -N "$HOST" "$PORT" > "$TMPDIR_TEST/charlie.out" 2>&1 &
BG_PIDS+=("$!")

# Client D (unnamed): connects without sending a username; MUST NOT see chat messages
(
    while [ ! -f "$FLAG_STOP_1" ]; do
        sleep 0.1
    done
) | nc -N "$HOST" "$PORT" > "$TMPDIR_TEST/unnamed.out" 2>&1 &
BG_PIDS+=("$!")

sleep 3.0
touch "$FLAG_STOP_1"
wait "${BG_PIDS[@]}" 2>/dev/null || true
BG_PIDS=()

assert_contains "$TMPDIR_TEST/alice.out" "SYS Enter username:" "Prompt sent on connect"
assert_contains "$TMPDIR_TEST/alice.out" "ERR invalid username" "Invalid username rejected"
assert_contains "$TMPDIR_TEST/alice.out" "OK Alice_1" "Valid username accepted"
assert_contains "$TMPDIR_TEST/bob.out" "ERR username taken" "Duplicate username rejected"
assert_contains "$TMPDIR_TEST/bob.out" "OK alice_1" "Case-sensitive username accepted"
assert_contains "$TMPDIR_TEST/alice.out" "JOIN alice_1" "JOIN announced to existing users"
assert_contains "$TMPDIR_TEST/bob.out" "MSG Alice_1 hello everyone" "Broadcast received by other user"
assert_not_contains "$TMPDIR_TEST/alice.out" "MSG Alice_1 hello everyone" "Broadcast not echoed to sender"
assert_not_contains "$TMPDIR_TEST/unnamed.out" "MSG Alice_1" "Unnamed client receives no MSG"
assert_not_contains "$TMPDIR_TEST/unnamed.out" "JOIN " "Unnamed client receives no JOIN"
assert_contains "$TMPDIR_TEST/alice.out" "USERS 3 " "/users reports 3 online users"
assert_contains "$TMPDIR_TEST/alice.out" "SENT alice_1 secret_xyz" "PM confirmation SENT to sender"
assert_contains "$TMPDIR_TEST/bob.out" "PM Alice_1 secret_xyz" "PM delivered to recipient"
assert_not_contains "$TMPDIR_TEST/charlie.out" "secret_xyz" "Third user cannot see private message"
assert_contains "$TMPDIR_TEST/alice.out" "ERR unknown user" "Unknown /msg recipient rejected"
assert_contains "$TMPDIR_TEST/alice.out" "ERR missing text" "/msg missing text rejected"
assert_contains "$TMPDIR_TEST/alice.out" "ERR missing user and text" "Bare /msg rejected"
assert_contains "$TMPDIR_TEST/alice.out" "ERR unknown command" "Unknown command rejected"

sleep 0.3

# ------------------------------------------------------------------
# Test 2: Long line (>1024 bytes), exact 1024-byte line, and CRLF
# ------------------------------------------------------------------
(
    printf 'CRLF_User\r\n'
    sleep 0.15
    head -c 1025 /dev/zero | tr '\0' 'a'
    printf '\n'
    sleep 0.15
    head -c 1024 /dev/zero | tr '\0' 'b'
    printf '\n'
    sleep 0.15
    printf '/users\r\n'
    sleep 0.15
    printf '/quit\r\n'
) | nc -N "$HOST" "$PORT" > "$TMPDIR_TEST/long.out" 2>&1

assert_contains "$TMPDIR_TEST/long.out" "OK CRLF_User" "CRLF username stripped cleanly"
assert_contains "$TMPDIR_TEST/long.out" "ERR line too long" "1025-byte line rejected"
assert_contains "$TMPDIR_TEST/long.out" "USERS 1 CRLF_User" "Connection synced after long line"

# ------------------------------------------------------------------
# Test 3: 50 concurrent clients + 51st refused + slot reuse after quit
# ------------------------------------------------------------------
echo "--- Testing 50 concurrent clients and 51st rejection ---"
FLAG_QUIT_50="$TMPDIR_TEST/go_quit"
rm -f "$FLAG_QUIT_50"

for i in $(seq 1 50); do
    (
        printf 'u%d\n' "$i"
        while [ ! -f "$FLAG_QUIT_50" ]; do
            sleep 0.1
        done
        printf '/quit\n'
    ) | nc -N "$HOST" "$PORT" > "$TMPDIR_TEST/c_${i}.out" 2>&1 &
    BG_PIDS+=("$!")
done

# Wait up to 15 seconds for all 50 clients to finish logging in
READY_50=0
for _ in $(seq 1 75); do
    READY_50="$(grep -l '^OK u' "$TMPDIR_TEST"/c_*.out 2>/dev/null | wc -l)"
    if [ "$READY_50" -eq 50 ]; then
        break
    fi
    sleep 0.2
done

if [ "$READY_50" -eq 50 ]; then
    pass "All 50 concurrent clients connected and logged in"
else
    fail "All 50 concurrent clients connected and logged in" "Only $READY_50/50 received OK"
fi

# 51st client must be refused immediately with ERR server full
(sleep 0.5) | nc -N -w 2 "$HOST" "$PORT" > "$TMPDIR_TEST/c51.out" 2>&1 || true
assert_contains "$TMPDIR_TEST/c51.out" "ERR server full" "51st client refused with ERR server full"

# Release all 50 clients and wait for clean disconnects
touch "$FLAG_QUIT_50"
wait "${BG_PIDS[@]}" 2>/dev/null || true
BG_PIDS=()

# Small pause for server threads to finish freeing slots
sleep 0.5

# Confirm slots were freed by connecting a new client
(
    printf 'After50\n'
    sleep 0.1
    printf '/quit\n'
) | nc -N "$HOST" "$PORT" > "$TMPDIR_TEST/after50.out" 2>&1
assert_contains "$TMPDIR_TEST/after50.out" "OK After50" "Slots reusable after 50 clients quit"

echo "=== Summary: $PASS_COUNT passed, $FAIL_COUNT failed ==="
if [ "$FAIL_COUNT" -ne 0 ]; then
    exit 1
fi
exit 0
