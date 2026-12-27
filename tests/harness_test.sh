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
    ./harness --verbose 2> "$dir/harness.log" &
h=$!
for _ in $(seq 200); do grep -q 'game over' "$dir/harness.log" && break; sleep 0.1; done

fail=0
check() { grep -qxF "$1" "$dir/$2" || { echo "FAIL: missing in $2: $1"; fail=1; }; }
check "CHALLENGE c1 decline reason=tooFast" mock.log
check "CHALLENGE c2 accept " mock.log
check "CHALLENGE c3 decline reason=standard" mock.log
check "REQUEST_OK" mock.log
check "ASK test/model low ['DeepSeek', 'DeepInfra'] 5s" mock.log  # classical: thinking
check "TURN_MSG_OK" mock.log
check "CUTOFF_OK" mock.log
check "INFO_OK" mock.log
check "TRY_OK" mock.log
check "NOTE_ERR_OK" mock.log
check "MOVE e2e4" mock.log
check "CHALLENGE c12 accept " mock.log
check "CHALLENGE c13 decline reason=later" mock.log
check "CLAIM g1" mock.log
check "[g1] game over: timeout, winner white" harness.log
check "[g1] thinking: centre first" harness.log
grep -qF '[g1] info({"squares": ["e2", "d1"]})' "$dir/harness.log" || { echo "FAIL: verbose tool logging"; fail=1; }
if grep -q 'event stream closed (HTTP 200)' "$dir/harness.log"; then
    echo "FAIL: clean event-stream reconnects should be quiet"; fail=1
fi
# No model (bad key): the fallback must be our best legal move, not the opponent's threat b4c3.
kill $mock $h 2>/dev/null
MOCK_SPEED=rapid MOCK_FEN="r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1" \
    python3 "$src/tests/mock_server.py" > "$dir/mock2.log" &
mock=$!
for _ in $(seq 50); do [ -s "$dir/mock2.log" ] && break; sleep 0.1; done
port=$(head -1 "$dir/mock2.log")
LICHESS_URL=http://127.0.0.1:$port OPENROUTER_URL=http://127.0.0.1:$port/v1 LICHESS_TOKEN=lt \
OPENROUTER_API_KEY=bad OPENROUTER_MODEL=test/model OPENROUTER_PROVIDERS=Fast ./harness 2> "$dir/harness2.log" &
h=$!
for _ in $(seq 100); do grep -q '^MOVE' "$dir/mock2.log" && break; sleep 0.1; done
check "MOVE e2a6" mock2.log
check "ASK test/model none ['Fast'] 5s" mock2.log  # rapid: no thinking
# Correspondence: more thinking on its own (flex) providers, 30 minutes to think.
kill $mock $h 2>/dev/null
MOCK_SPEED=correspondence python3 "$src/tests/mock_server.py" > "$dir/mock3.log" &
mock=$!
for _ in $(seq 50); do [ -s "$dir/mock3.log" ] && break; sleep 0.1; done
port=$(head -1 "$dir/mock3.log")
LICHESS_URL=http://127.0.0.1:$port OPENROUTER_URL=http://127.0.0.1:$port/v1 LICHESS_TOKEN=lt OPENROUTER_API_KEY=bad \
OPENROUTER_MODEL=test/model OPENROUTER_PROVIDERS_CORR=Flex ./harness 2> "$dir/harness3.log" &
h=$!
for _ in $(seq 100); do grep -q '^MOVE' "$dir/mock3.log" && break; sleep 0.1; done
check "ASK test/model high ['Flex'] 1800s" mock3.log
[ $fail = 0 ] || { echo "--- mock.log"; cat "$dir/mock.log"; echo "--- harness.log"; cat "$dir/harness.log"; }
exit $fail
