# vLLM on a Kaggle Tesla T4: tokstress results (2026-12-05)

A load test of vLLM serving a small model on a free Kaggle GPU, run with tokstress 0.1.0.
3,720 requests over 14 runs, **0 errors**. Every request had server-reported token counts
(none estimated), and every closed- and open-loop run generated exactly 128 output tokens per
request (`ignore_eos`), so the runs are directly comparable.

## Setup

| | |
|---|---|
| GPU | 1× NVIDIA Tesla T4, 15 GB (Kaggle "GPU T4 x2"; vLLM used one), driver 580.178.04 |
| Server | vLLM 0.34.0, `--dtype half --max-model-len 4096 --enable-prefix-caching --enable-prompt-tokens-details` |
| Model | `Qwen/Qwen2.5-1.5B-Instruct`, fp16. KV cache: 348,160 tokens, so these runs were never memory-bound |
| Client | tokstress 0.1.0 on the same machine (`localhost`), Linux x86_64 build |
| Workload | Synthetic random-word prompts, ~246 input tokens, exactly 128 output tokens (`--extra-body '{"ignore_eos": true}'`), a fresh random seed per run |
| Runs | 60 s each. Closed-loop runs had a 10 s warm-up; Poisson runs had none |

## Closed loop: N users, each sending the next request when the previous finishes

| Load | req/s | Output tok/s | TTFT p50 (ms) | TTFT p99 (ms) | TPOT p50 (ms) | ITL p99 (ms) | E2E p50 (s) | In flight (Little) | Errors |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 user | 0.37 | 47 | 72 | 80 | 20.9 | 41 | 2.72 | 1.0 | 0 |
| 4 users | 1.67 | 213 | 198 | 203 | 17.3 | 35 | 2.39 | 4.0 | 0 |
| 16 users | 4.80 | 614 | 687 | 749 | 22.1 | 57 | 3.50 | 16.8 | 0 |
| 32 users | 6.40 | 819 | 933 | 1,268 | 34.7 | 334 | 5.34 | 34.1 | 0 |
| 64 users | 7.57 | 969 | 1,158 | 1,170 | 55.2 | 385 | 8.17 | 61.1 | 0 |
| 128 users | 9.42 | 1,205 | 1,194 | 1,625 | 98.4 | 402 | 13.70 | 122.4 | 0 |
| 1 user (rerun at end) | 0.38 | 49 | 70 | 76 | 20.5 | 42 | 2.68 | 1.0 | 0 |

![Throughput vs concurrency](images/throughput_vs_concurrency.png)

## Open loop: Poisson arrivals at a fixed rate, independent of server speed

| Arrival rate | req/s | Output tok/s | TTFT p50 (ms) | TTFT p99 (ms) | TPOT p50 (ms) | ITL p99 (ms) | E2E p50 (s) | In flight (Little) | Errors |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 2 req/s | 2.05 | 262 | 89 | 135 | 19.5 | 56 | 2.57 | 5.3 | 0 |
| 4 req/s | 3.83 | 491 | 118 | 214 | 27.2 | 92 | 3.60 | 13.9 | 0 |
| 6 req/s | 5.48 | 702 | 153 | 309 | 38.8 | 126 | 5.11 | 28.9 | 0 |
| 8 req/s | 7.88 | 1,009 | 217 | 451 | 63.0 | 173 | 8.23 | 63.7 | 0 |
| 10 req/s | 10.47 | 1,340 | 458 | 795 | 156.6 | 400 | 20.42 | 195.0 | 0 |

![Latency vs throughput](images/latency_vs_throughput.png)

## Findings

**1. Capacity: about 1,000–1,300 output tokens/s, about 10 requests/s.** Throughput grows about
13× from 1 to 16 users as vLLM batches requests, then only about 2× more from 16 to 128 users.
Meanwhile each user's generation speed drops from about 48 tokens/s to about 10 tokens/s
(TPOT 21 → 98 ms). For interactive use (say TPOT under 50 ms), this setup handles roughly
**32 concurrent users, or about 6–7 requests/s**.

**2. Closed-loop testing with fixed output lengths overstates TTFT 2–5×.** At about the same
request rate, TTFT p50 is 687 ms with 16 closed-loop users (4.8 req/s) but 153 ms with Poisson
arrivals (5.5 req/s). With identical output lengths, closed-loop requests finish and restart in
lockstep, so their prompts arrive at the server in bursts. At 4 users the TTFT distribution is
visibly bimodal: 30% of requests at about 74 ms, 70% at about 198 ms. Real users don't
synchronize like that, so open-loop numbers are the realistic ones. That's the main reason
tokstress supports open-loop load.

![TTFT: closed vs open loop](images/ttft_closed_vs_open.png)

**3. 10 req/s is the limit.** From 2 to 8 req/s, TTFT stays flat over the whole run. At 10 req/s
it keeps drifting up (median 271 ms in the first quarter of the run vs 530 ms in the last), and
about 195 requests are in flight at once. The server is admitting work faster than it can
finish it. Requests still succeed, but each one now takes about 20 s end to end.

![TTFT over time at 6, 8 and 10 req/s](images/poisson_ttft_over_time.png)

**4. Averages hide stalls.** At 32 users and above, ITL p99 is 330–400 ms while ITL p50 is
30–64 ms. When new requests arrive, vLLM processes their prompts and briefly pauses token
generation for everyone else. TPOT (an average per request) doesn't show these pauses; ITL
percentiles do.

**5. Prefix caching works at block granularity.** With a shared ~1,200-token system prompt,
92.8% of prompt tokens were cached (TTFT 89 ms at about 1,241 input tokens). The cached count is
exactly 1,152 = 72 × 16: vLLM reuses whole 16-token blocks only. Random prompts show 0% cached,
because requests share less than one full block (just the start of the chat template). llama.cpp
caches token by token and reported about 24 cached tokens for the same kind of prompts.

**6. tokstress didn't distort the measurements.** `schedule_delay` (how late tokstress sent each
request versus plan) stayed below 0.33 ms p99 in every run, including 128 concurrent streams on
Kaggle's CPU. In Poisson mode on Linux it was about 0.08 ms p50 without `--precise-timers`,
compared with about 0.75 ms on macOS, so precise timers aren't needed on Linux. Little's law
(req/s × mean e2e ≈ requests in flight) matches every closed-loop run within about 7%. The small
excess comes from requests that straddle the start or end of the 60 s window.

## Caveats

- **Shared hardware.** Kaggle GPUs are shared and their clocks vary. Single-user TPOT was
  20.5–20.9 ms in both sweep runs, but 15.6 ms in an earlier smoke test, and 17.3 ms at 4 users.
  The rerun at the end rules out first-run noise. GPU clock or thermal behaviour is the likely
  cause, but it wasn't measured. Next time, log `nvidia-smi --query-gpu=clocks.sm,temperature.gpu,power.draw`
  during the runs.
- **One run per point,** 60 s each, no repetitions. Treat differences under about 10% as noise.
- **Poisson runs had no warm-up,** so the first seconds include the server filling up (visible at
  the left of the TTFT-over-time chart). The time axis there is approximate (request number ÷ rate).
- **Synthetic prompts and fixed output length.** Real traffic has varied lengths, which changes
  batching. The numbers describe this workload, not the model in general.
- Only one of the two T4s was used.

## Reproduce

In a Kaggle notebook (GPU T4 x2, internet on), with the tokstress Linux binary in `/kaggle/working`:

```bash
pip install vllm
vllm serve Qwen/Qwen2.5-1.5B-Instruct --dtype half --port 8000 --max-model-len 4096 \
  --enable-prefix-caching --enable-prompt-tokens-details &

# closed loop
for c in 1 4 16 32 64 128; do
  ./tokstress --url http://localhost:8000/v1 --model Qwen/Qwen2.5-1.5B-Instruct \
    --extra-body '{"ignore_eos": true}' --concurrency $c --duration 60s --warmup 10s \
    --input-mean 256 --output-mean 128 --output-dir results/c$c --no-progress
done

# open loop
for r in 2 4 6 8 10; do
  ./tokstress --url http://localhost:8000/v1 --model Qwen/Qwen2.5-1.5B-Instruct \
    --extra-body '{"ignore_eos": true}' --mode poisson --rate $r --duration 60s \
    --input-mean 256 --output-mean 128 --output-dir results/poisson$r --no-progress
done
```

In a notebook cell, either run these as a shell script or double the JSON braces
(`'{{"ignore_eos": true}}'`). Otherwise Jupyter skips all `{variable}` substitution on the line.
