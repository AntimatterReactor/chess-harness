#!/bin/sh
# End-to-end check of harness against tests/mock_server.py (no network).
src=${srcdir:-.}
dir=${KEEP:-$(mktemp -d)}
trap 'kill $mock $h 2>/dev/null; rm -rf "$dir"' EXIT
python3 "$src/tests/mock_server.py" > "$dir/mock.log" &
mock=$!
for _ in $(seq 50); do [ -s "$dir/mock.log" ] && break; sleep 0.1; done
port=$(head -1 "$dir/mock.log")
LICHESS_URL=http://127.0.0.1:$port OPENROUTER_URL=http://127.0.0.1:$port/v1 LICHESS_TOKEN=lt \
OPENROUTER_API_KEY=ok OPENROUTER_MODEL=test/model OPENROUTER_PROVIDERS="DeepSeek, DeepInfra" \
    ./harness 2> "$dir/harness.log" &
h=$!
for _ in $(seq 200); do grep -q 'game over' "$dir/harness.log" && break; sleep 0.1; done

fail=0
check() { grep -qxF "$1" "$dir/$2" || { echo "FAIL: missing in $2: $1"; fail=1; }; }
check "CHALLENGE c1 decline reason=tooFast" mock.log
check "CHALLENGE c2 accept " mock.log
check "CHALLENGE c3 decline reason=standard" mock.log
check "REQUEST_OK" mock.log
check "TURN_MSG_OK" mock.log
check "INFO_OK" mock.log
check "NOTE_ERR_OK" mock.log
check "MOVE e2e4" mock.log
check "CHALLENGE c12 accept " mock.log
check "CHALLENGE c13 decline reason=later" mock.log
check "CLAIM g1" mock.log
check "[g1] game over: timeout, winner white" harness.log
if grep -q 'event stream closed (HTTP 200)' "$dir/harness.log"; then
    echo "FAIL: clean event-stream reconnects should be quiet"; fail=1
fi
[ $fail = 0 ] || { echo "--- mock.log"; cat "$dir/mock.log"; echo "--- harness.log"; cat "$dir/harness.log"; }
exit $fail
