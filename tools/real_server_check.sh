#!/usr/bin/env bash
# Run tokstress against a real local llama.cpp server (port 8080, --parallel 4).
# Usage (from the repo root, with llama-server already running):
#   ./tools/real_server_check.sh            # all tests
#   ./tools/real_server_check.sh 2 6        # only tests 2 and 6
#   ./tools/real_server_check.sh 9          # only the shared-prefix pair
# Tests 7 and 8 pause and ask you to stop/restart llama-server.
# Each run prints tokstress's exit code: 0 finished, 1 the run failed (abort, no connection),
# 2 a usage or configuration error.
set -uo pipefail   # no -e: some tests are expected to exit non-zero

cd "$(dirname "$0")/.."
T=./build/dev/tokstress
U=(--url http://localhost:8080/v1 --model any --input-mean 32 --output-mean 64)
BAD=(--url http://localhost:9999/v1 --model any)

[ -x "$T" ] || { echo "tokstress not built: cmake --build --preset dev"; exit 1; }
curl -sf http://localhost:8080/health >/dev/null || echo "WARNING: llama-server not reachable on :8080"

want() { [ $# -eq 0 ] && return 0; for t in "${SELECTED[@]}"; do [ "$t" = "$1" ] && return 0; done; return 1; }
SELECTED=("$@")
run() { echo; echo "=================== $1"; shift; "$T" "$@"; echo "(exit code $?)"; }

if want 1; then
  for c in 1 4 8; do
    run "1. concurrency $c" "${U[@]}" --concurrency "$c" --duration 30s --warmup 5s --output-dir "results/c$c"
  done
fi
want 2 && run "2. poisson 2/s (expect 0 errors)" "${U[@]}" --mode poisson --rate 2 --duration 60s --output-dir results/poisson
want 3 && run "3. poisson overload 10/s" "${U[@]}" --mode poisson --rate 10 --duration 60s --output-dir results/poisson-overload
want 4 && run "4. goodput with SLOs" "${U[@]}" --concurrency 8 --duration 30s --warmup 5s --slo-ttft 500ms --slo-tpot 100ms --output-dir results/slo
if want 5; then
  run "5a. wrong port (expect immediate clear error)" "${BAD[@]}" --concurrency 2 --duration 10s --output-dir results/err-port
  run "5b. wrong port, no pre-warm (expect backoff + abort)" "${BAD[@]}" --concurrency 2 --duration 10s --no-prewarm --output-dir results/err-port2
fi
if want 6; then
  run "6a. ttft timeout (expect ttft_timeout)" "${U[@]}" --concurrency 2 --duration 10s --ttft-timeout 1ms --output-dir results/err-ttft
  run "6b. request timeout (expect request_timeout)" "${U[@]}" --concurrency 2 --duration 10s --request-timeout 100ms --output-dir results/err-req
fi
if want 7; then
  echo; read -rp ">>> Test 7: press Enter to start, then stop llama-server (Ctrl+C in its terminal) after ~20 s. "
  run "7. kill mid-run" "${U[@]}" --concurrency 4 --duration 60s --output-dir results/err-kill
  read -rp ">>> Restart llama-server now, wait for 'listening', then press Enter. "
fi
if want 8; then
  echo; read -rp ">>> Test 8: press Enter to start; stop llama-server after ~20 s and restart it ~10 s later. "
  # adjust the flag name if --help calls it differently
  run "8. restart mid-run (expect recovery)" "${U[@]}" --concurrency 4 --duration 90s --abort-after 0 --output-dir results/err-restart
fi
if want 9; then
  # Long shared prefix vs. the same prompt length without one: cache hits must show in TTFT.
  P=(--url http://localhost:8080/v1 --model any --concurrency 1 --duration 30s --warmup 5s --output-mean 16)
  run "9a. shared prefix, 1400 tokens (expect ~96% cached)" "${P[@]}" --prefix-groups 1 --prefix-tokens 1400 --input-mean 50 --output-dir results/prefix-long
  run "9b. control, no prefix, 1450 tokens (expect ~2% cached)" "${P[@]}" --prefix-groups 0 --input-mean 1450 --output-dir results/prefix-long-control
  python3 - results/prefix-long/summary.json results/prefix-long-control/summary.json <<'PY'
import json, sys
def row(path):
    s = json.load(open(path))
    share, p50 = s.get("cached_prompt_share"), s["ttft"]["p50_ms"]
    cached = "n/a" if share is None else f"{share * 100:.1f}% cached"
    ttft = "n/a" if p50 is None else f"TTFT p50 {p50:.1f} ms"
    return f"{cached}, {ttft}"
print(f"9. shared prefix: {row(sys.argv[1])} | control: {row(sys.argv[2])}")
PY
fi
echo; echo "Done. Results in results/"
