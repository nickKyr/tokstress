#!/usr/bin/env bash
# Installs a wheel the way a user would and runs it:
#
#   packaging/smoke-test-wheel.sh WHEEL MOCK_SERVER
#
# Checks, in a fresh venv: `tokstress` on PATH is the native executable itself (no Python shim),
# `tokstress --version` matches the wheel's version, and a 5-second run against the mock server
# succeeds without errors. MOCK_SERVER is a tokstress_mock_server binary from the same build.
set -euo pipefail

wheel=$1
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

python3 -m venv "$work/venv"
"$work/venv/bin/pip" install --quiet "$wheel"
exe="$work/venv/bin/tokstress"

python3 - "$exe" <<'EOF'
import sys
magic = open(sys.argv[1], "rb").read(4)
assert magic in (b"\x7fELF", b"\xcf\xfa\xed\xfe"), f"not a native executable: {magic!r}"
EOF

version=$(basename "$wheel" | cut -d- -f2)
"$exe" --version
[[ "$("$exe" --version)" == "tokstress $version" ]] || { echo "version is not $version" >&2; exit 1; }

"$mock" --port 18080 --ttft-ms 20 --itl-ms 5 > "$work/mock.log" 2>&1 &
mock_pid=$!
for _ in $(seq 50); do
    grep -q "listening on" "$work/mock.log" && break
    sleep 0.1
done
"$exe" --url http://127.0.0.1:18080/v1 --model mock --concurrency 4 --duration 5s --warmup 0s \
    --no-progress --output-dir "$work/run"

python3 - "$work/run/summary.json" <<'EOF'
import json, sys
s = json.load(open(sys.argv[1]))
assert s["total_requests"] > 0 and s["error_rate"] == 0, s
print(f"smoke test passed: {s['total_requests']} requests, no errors")
EOF
