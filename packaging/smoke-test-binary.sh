#!/usr/bin/env bash
# Runs a tokstress executable against the mock server and checks the run, with nothing but bash
# and coreutils (the release binary is tested on systems without Python):
#
#   packaging/smoke-test-binary.sh TOKSTRESS MOCK_SERVER
#
# Prints `TOKSTRESS --version`, then runs it for 5 seconds against MOCK_SERVER (a
# tokstress_mock_server from the same build) and fails unless requests were made and none failed.
set -euo pipefail

exe=$1
mock=$2
work=$(mktemp -d)
mock_pid=
cleanup() {
    if [[ -n "$mock_pid" ]]; then
        kill "$mock_pid" 2>/dev/null || true
        wait "$mock_pid" 2>/dev/null || true
    fi
    rm -rf "$work"
}
trap cleanup EXIT

"$exe" --version

"$mock" --port 18080 --ttft-ms 20 --itl-ms 5 > "$work/mock.log" 2>&1 &
mock_pid=$!
for _ in $(seq 50); do
    grep -q "listening on" "$work/mock.log" && break
    sleep 0.1
done
"$exe" --url http://127.0.0.1:18080/v1 --model mock --concurrency 4 --duration 5s --warmup 0s \
    --no-progress --output-dir "$work/run"

# summary.json as tokstress writes it: one field per line, `"error_count": 0,`.
summary="$work/run/summary.json"
if ! grep -qE '"total_requests": [1-9][0-9]*,' "$summary" ||
    ! grep -qE '"error_count": 0,' "$summary"; then
    echo "smoke test failed: no requests, or some failed" >&2
    cat "$summary" >&2
    exit 1
fi
echo "smoke test passed: $(grep -oE '"total_requests": [0-9]+' "$summary" | grep -oE '[0-9]+$')" \
    "requests, no errors"
