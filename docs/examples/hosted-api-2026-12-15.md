# A hosted API: tokstress results (2026-12-15)

A light load test of a hosted, OpenAI-compatible API serving a 27B open-weights model, from a Mac
over the internet. Unlike the [vLLM example](vllm-kaggle-t4-2026-12-05.md), the server is
shared, rate-limited and out of our control: these runs measure the service as one of its users sees it, not the model or the
hardware behind it, and the provider is not named.

Several hundred requests over one day, at 0.2-0.4 requests/s (a per-user rate limit kept the load
light). Three findings:

1. **A long prompt costs about 0.14 s per 1,000 tokens** before the first token, on top of a fixed
   ~1.6 s.
2. **97 % of the prompt served from the cache made the first token only 0.31 s (12 %) sooner.**
   The cache-hit counter alone would suggest far more.
3. **About 3 % of streams stall for seconds** mid-answer, and one run saw a short outage. Medians
   do not show either; the tail metrics do.

## Setup

| | |
|---|---|
| Server | A hosted OpenAI-compatible API; hardware, batching and routing unknown |
| Model | A 27B open-weights chat model, thinking off (`--extra-body '{"chat_template_kwargs":{"enable_thinking":false}}'`) |
| Client | tokstress 0.5.1, Debug build (it adds under 1 ms to TTFT, negligible next to 1.5 s and more), Apple M2, macOS, over the internet; the runs with prompts over 4,096 tokens used the length-bounds fix from 0.5.2 |
| Load | Open loop, `--mode constant_rate`, 0.2-0.4 requests/s, below the account's rate limit |
| Workload | Synthetic prompts with fresh random words (no cache hits unless shared on purpose), 32-128 output tokens |

Lengths below are the server's token counts (`prompt_tokens` in `raw.jsonl`). tokstress sizes
prompts at ~4 characters per token, which this model's tokenizer counted as ~0.85 tokens.

## 1. Prompt length: ~0.14 s per 1,000 tokens

One 10-minute run sent 120 requests whose prompt lengths were drawn uniformly from ~250 to ~13,800
tokens (`--input-dist uniform`), so every length saw the same server load. A line through them
(Theil-Sen: the median of the pairwise slopes, so stalled requests do not pull it) gives
**TTFT ≈ 1.6 s + 0.14 s per 1,000 prompt tokens**: the server processes prompts at roughly 7,000
tokens/s for this user, after ~1.6 s of network, routing and queueing that no prompt avoids.

![TTFT against prompt length](images/hosted_ttft_vs_prompt.png)

| Prompt tokens | Requests | TTFT p50 | TTFT min |
|---|---:|---:|---:|
| 0-2k | 21 | 1.53 s | 1.18 s |
| 2k-4k | 19 | 2.36 s | 1.61 s |
| 4k-6k | 14 | 2.15 s | 1.75 s |
| 6k-8k | 20 | 2.59 s | 2.11 s |
| 8k-10k | 19 | 2.78 s | 2.18 s |
| 10k-12k | 13 | 2.95 s | 2.48 s |
| 12k-14k | 14 | 3.42 s | 2.88 s |

The orange diamonds are separate runs, each at one length and at another time of day; all three
are within ~0.2 s of the line. Separate runs mix the server's load at their time into a curve
(another one, at ~3,500 tokens, was 0.34 s above it), which is why the line comes from the single
mixed run. Seven of the 120 requests (6 %) were 1-2.5 s slower than the line at every length: the stalls
of section 3. The line explains about half of the variation (R² 0.47).

A long prompt also slows the answer down after the first token: TPOT p50 was 29 ms with
~3,500-token prompts and 39 ms with ~13,900, since every new token attends to the whole prompt.

## 2. Prompt caching: 97 % cached, 12 % faster

Two 10-minute runs with identical prompt shapes, back to back: a ~6,800-token system prompt plus
~200 tokens of unique text, ~6,960 tokens in all. In one, every request had its own system prompt
(`--prefix-groups 1000`, so with 158 requests none repeated); in the other, all shared one
(`--prefix-groups 1`). The server reported its cache hits in `usage.prompt_tokens_details`:

| | Every prefix different | One prefix shared |
|---|---:|---:|
| prompt tokens (mean) | 6,963 | 6,963 |
| cached prompt tokens | 0 (0 %) | 6,784 (97.4 %) |
| TTFT p10 / p50 / p90 | 2.06 / 2.53 / 3.49 s | 1.70 / 2.21 / 3.53 s |
| errors | 0 | 5 × HTTP 429 |

![TTFT with and without prompt cache hits](images/hosted_prefix_cache.png)

The saving is real (the whole lower half of the distribution moved by ~0.35 s) but small. By
section 1, processing ~6,800 tokens costs ~0.95 s, so a cache that made them free would have
brought the median close to 1.6 s; it brought it to 2.2 s, a third of that. Why is not visible
from the client: loading cached state may not be free (another node, a slower memory tier), the
remaining 200 tokens still attend to all 6,800, or the service adds per-request work that grows
with the prompt. What it shows is the reason to measure TTFT, not only the cache-hit counter: the
counter said 97 %, the user got 12 %.

Above p80 the two runs are the same: the tail is the stalls, which caching does not touch. The
five 429s came in one 16-second stretch, every request in it; the run without reuse sent the
same number of tokens and got none, so it was the service's state at the time, not the cache.

## 3. Reliability: stalls and an outage

Three runs at 0.3-0.4 requests/s with short prompts (~120 tokens, 128 output tokens), SLOs TTFT
≤ 2 s and TPOT ≤ 50 ms:

| Run | Measured | Succeeded | Stalled mid-stream | Longest gap between tokens | Goodput |
|---|---:|---:|---|---:|---:|
| 3 min at 0.4/s | 70 | 63 | 2 of 63 (13.5 s and 32.1 s end to end) | 28.2 s | 87 % |
| 5 min at 0.3/s | 90 | 90 | 3 of 90 (9.2-14.1 s end to end) | 10.2 s | 96 % |

When it streams normally, the service is steady: TTFT p50 ~1.2 s, p99 under 2 s, TPOT p50
~22 ms (~45 tokens/s per stream). But about 3 % of the streams stop mid-answer for 5-30 s and
then finish: the stream is not broken, the user just waits. Their medians do not change; ITL max,
TPOT p99 and E2E p99 (13.5-14 s against a 4 s median) do, and goodput counts them.

The first of the two runs ended in an outage, from the start of the measurement window:

| Time | What happened |
|---|---|
| 0-156 s | normal; the last success finished at 156 s |
| 137.5 s | a request got `200` but no token for 30 s: `ttft_timeout` at 167.5 s |
| 160-167.5 s | four requests got no response at all, not even headers (truncated) |
| 170 s, 172.5 s | two `HTTP 429`, at a rate well under the account's limit |
| ~173.5 s | no token for 10 s and 3 failures: `--abort-after` stopped the run, results kept |

The 429s came while nothing was being served, so they look like load shedding during the
incident rather than a lower limit. The 5-minute run after it, with `--abort-after 120s` so that
an outage would be recorded instead of ending the run, saw none.

Two more things the stream showed: during the long-prompt runs more than half the tokens arrived
in the same network read as the one before (ITL p50 0.04-2.7 ms against ~20 ms with short
prompts), so the service delivered tokens in bursts at those times; TPOT, averaged over the
stream, does not show it, ITL does.

## What it shows about load testing a hosted API

- **Report the tail, and goodput.** Every median here looks healthy; the stalls and the outage
  are visible only in p99, max and the share of requests that met the SLOs.
- **Measure TTFT, not proxies.** A 97 % cache-hit rate bought a 12 % faster first token.
- **Vary the input inside one run.** Separate runs at different lengths measured the time of day
  as much as the prompt length; one run with mixed lengths gave a clean line.
- **Open loop.** At a fixed rate, a 30-second stall is one slow request among many; in a closed
  loop with one user it held up the whole run, which measured two requests in 30 s.

## Caveats

- A hosted service changes under you: other users' load, deployments and routing all vary. These
  are a few runs on one day, not a characterization of the service.
- The stall rate rests on 6 stalls in ~160 short-prompt requests: "a few percent", not a precise
  number.
- Latency includes the internet path from the client to the service: the ~1.6 s base is what a
  user at that location sees.
- Light load only: the account's rate limit rules out finding the service's capacity.

## Reproduce

With the key in `TOKSTRESS_API_KEY` and your endpoint and model in `$URL` and `$MODEL`:

```bash
# 1. TTFT against prompt length: one run, prompt lengths uniform in ~256-16,384 (tokstress's units)
tokstress --url "$URL" --model "$MODEL" \
    --mode constant_rate --rate 0.2 --duration 10m --warmup 15s --abort-after 5m \
    --input-dist uniform --input-mean 8320 --input-spread 8064 --input-min 256 \
    --output-mean 32 --precise-timers --output-dir results/hosted-input-mixed

# 2. Prompt caching: the same prompt shape, every prefix different, then one shared prefix
tokstress --url "$URL" --model "$MODEL" \
    --mode constant_rate --rate 0.25 --duration 10m --warmup 30s --abort-after 5m \
    --input-mean 200 --output-mean 32 --prefix-groups 1000 --prefix-tokens 8000 --precise-timers \
    --output-dir results/hosted-prefix8k-unique
tokstress --url "$URL" --model "$MODEL" \
    --mode constant_rate --rate 0.25 --duration 10m --warmup 30s --abort-after 5m \
    --input-mean 200 --output-mean 32 --prefix-groups 1 --prefix-tokens 8000 --precise-timers \
    --output-dir results/hosted-prefix8k-shared

# 3. Reliability: short prompts at a steady rate, outages recorded rather than aborting
tokstress --url "$URL" --model "$MODEL" \
    --mode constant_rate --rate 0.3 --duration 300s --warmup 15s --drain-timeout 60s \
    --abort-after 120s --precise-timers --output-mean 128 --slo-ttft 2s --slo-tpot 50ms \
    --output-dir results/hosted-rate

# Charts (the separate one-length runs are optional: results/hosted-input-<n>)
python3 tools/plot_hosted.py results docs/examples/images
```

Add `--extra-body` for server-specific fields, such as turning a model's thinking off.
