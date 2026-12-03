# Manual tests against a real llama.cpp server

The automated tests use the mock server. These runs check tokstress against a real one; do them
before a release or after changing `src/net/` or `src/engine/`.

## Setup

Start a server as described in [load_llamacpp_server.md](load_llamacpp_server.md), build tokstress,
and define a helper (works in bash and zsh):

```bash
cmake --preset release && cmake --build --preset release
run() { ./build/release/tokstress --model any --input-mean 32 --output-mean 64 "$@"; }
URL=http://localhost:8080/v1
```

Results go to `results/`; do not commit them.

## Tests

| # | Test | Expected |
|---|---|---|
| 1 | Smoke and concurrency | no errors; TTFT rises once concurrency exceeds the server's `--parallel` |
| 2 | Open loop, healthy rate | no errors; `retries` may be non-zero, because the server closes idle connections after about 5 s |
| 3 | Open loop, overload | completes; latency grows, or `ttft_timeout` / `first_byte_timeout`; never `mid_stream_disconnect` |
| 4 | Goodput | a goodput percentage instead of `n/a` |
| 5 | Wrong port | with pre-warm: exits 1 at once with `cannot connect`; without: aborts after 100 consecutive `connect_failed` |
| 6 | Timeouts | all `ttft_timeout`, then mostly `request_timeout` (short answers may finish in time); aborts after 100 in a row are fine |
| 7 | Server killed mid-run | `incomplete_stream`, `mid_stream_disconnect` or `no_response`, possibly `http_error` 503, then `connect_failed` and an abort; partial results written |
| 8 | Server restarted mid-run | errors during the outage, successes before and after; no abort |

### 1. Smoke and concurrency

```bash
for c in 1 4 8; do
    run --url "$URL" --concurrency "$c" --duration 30s --warmup 5s --output-dir "results/c$c"
done
```

### 2. Open loop, healthy rate

```bash
run --url "$URL" --mode poisson --rate 2 --duration 60s --output-dir results/poisson
```

On macOS, a *client saturated* warning at this rate comes from OS timers; add `--precise-timers`
(see "Timer precision" in the [README](../README.md#timer-precision)).

### 3. Open loop, overload

```bash
run --url "$URL" --mode poisson --rate 10 --duration 60s --output-dir results/poisson-overload
```

### 4. Goodput

```bash
run --url "$URL" --concurrency 8 --duration 30s --warmup 5s \
    --slo-ttft 500ms --slo-tpot 100ms --output-dir results/slo
```

### 5. Wrong port, with and without pre-warm

```bash
run --url http://localhost:9999/v1 --concurrency 2 --duration 60s --output-dir results/err-port
run --url http://localhost:9999/v1 --concurrency 2 --duration 60s --no-prewarm \
    --output-dir results/err-port2
```

The second run needs about 25 s to reach 100 errors, because slots back off after each failure.

### 6. Timeouts

```bash
run --url "$URL" --concurrency 2 --duration 10s --ttft-timeout 1ms --output-dir results/err-ttft
run --url "$URL" --concurrency 2 --duration 10s --request-timeout 100ms --output-dir results/err-req
```

### 7. Server killed mid-run

Start this, then stop `llama-server` (Ctrl+C) after about 20 s:

```bash
run --url "$URL" --concurrency 4 --duration 60s --output-dir results/err-kill
```

### 8. Server restarted mid-run

Start this, stop `llama-server` after about 20 s and restart it about 10 s later.
`--max-consecutive-errors 0` disables the abort, so the run survives the outage:

```bash
run --url "$URL" --concurrency 4 --duration 90s --max-consecutive-errors 0 \
    --output-dir results/err-restart
```
