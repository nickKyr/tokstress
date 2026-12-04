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
| 2 | Open loop, healthy rate | no errors; few or no `retries`: idle connections are closed after 3 s (`--max-idle`), the server does it after about 5 s |
| 3 | Open loop, overload | completes; latency grows, or `ttft_timeout` / `first_byte_timeout`; never `mid_stream_disconnect` |
| 4 | Goodput | a goodput percentage instead of `n/a` |
| 5 | Wrong port | with pre-warm: exits 1 at once with `cannot connect`; without: aborts after about 10 s of `connect_refused` |
| 6 | Timeouts | all `ttft_timeout`, then mostly `request_timeout` (short answers may finish in time); an abort after 10 s is fine |
| 7 | Server killed mid-run | `incomplete_stream`, `mid_stream_disconnect` or `no_response`, possibly `http_error` 503, then `connect_refused` and an abort; partial results written |
| 8 | Server restarted mid-run | errors during the outage, successes before and after; no abort |
| 9 | Long shared prefix vs. control | shared: ~96 % cached prompt tokens, TTFT p50 ~40 ms; control: ~2 % cached, ~585 ms |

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

The second run aborts after the default `--abort-after` of 10 s.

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
`--abort-after 0` disables the abort, so the run survives an outage longer than 10 s:

```bash
run --url "$URL" --concurrency 4 --duration 90s --abort-after 0 \
    --output-dir results/err-restart
```

### 9. Long shared prefix vs. control

Two runs with the same prompt length, ~1,450 tokens: one shares a 1,400-token system prompt, the other
has none. Only the first can be served from the prompt cache, which must show in TTFT. These call the
binary directly, since `run` already sets `--input-mean` and `--output-mean`:

```bash
P=(--url "$URL" --model any --concurrency 1 --duration 30s --warmup 5s --output-mean 16)
./build/release/tokstress "${P[@]}" --prefix-groups 1 --prefix-tokens 1400 --input-mean 50 \
    --output-dir results/prefix-long
./build/release/tokstress "${P[@]}" --prefix-groups 0 --input-mean 1450 \
    --output-dir results/prefix-long-control
```

Expected with Qwen2.5-0.5B on a Mac:

| run | cached prompt tokens | TTFT p50 |
|---|---|---|
| shared prefix | ~96 % | ~40 ms |
| control | ~2 % | ~585 ms |

The control must not warn that the server had seen the prompts before. If it is cached too, the
prompts are not unique (see "Prompts and the prompt cache" in the [README](../README.md)).
`tools/real_server_check.sh 9` runs both and prints one line comparing them.
