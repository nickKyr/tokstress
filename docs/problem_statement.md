# Problem statement: tokstress

## Role
Act as a senior C++ systems engineer with experience in high-concurrency async networking (Asio, epoll), HTTP/1.1 and Server-Sent Events, and performance measurement methodology (latency percentiles, HDR histograms, coordinated omission). Familiar with how LLM inference servers (vLLM, SGLang, llama.cpp server, TGI) stream tokens over the OpenAI-compatible API.
Use SOLID principled whenever possible to make code maintainable and expandable.

## Context
Teams that deploy LLMs need to know how an inference server behaves under realistic
multi-user load: how long users wait for the first token, how smoothly tokens stream, how
many requests per second one server sustains, and the load level at which latency breaks down.

Existing tools (`vllm bench serve`, llmperf, genai-perf, guidellm, Locust-based scripts) are
mostly Python, can become the bottleneck at high concurrency, and many use closed-loop load
only, which hides queueing delay (coordinated omission).

tokstress is a single static C++ binary that generates realistic streaming load against any
OpenAI-compatible endpoint and reports token-level latency, throughput and goodput against
user-defined SLOs. Users: ML platform engineers (capacity planning), people comparing
inference engines or configurations, engine developers (regression checks in CI), and
hobbyists running local models.

References:
- OpenAI Chat Completions streaming format (SSE, `data: [DONE]`, `stream_options.include_usage`)
- Gil Tene, "How NOT to Measure Latency" (coordinated omission)
- HdrHistogram

## Task
Build a C++ library + CLI `tokstress` that:

1. Reads a run configuration from CLI flags and optionally a YAML file: endpoint URL, API key
   (from env var), model, backend kind, load mode, concurrency or request rate, duration,
   warm-up period, SLOs, output directory.
2. Generates requests from a workload source:
   - synthetic prompts with configurable input/output token-length distributions (fixed, uniform, normal);
   - dataset replay from a JSONL file of chat messages (ShareGPT-style);
   - shared-prefix groups (same long system prompt, different user turns) to exercise prefix caching.
3. Sends requests according to a load mode:
   - closed-loop: keep N requests in flight;
   - open-loop Poisson: target request rate, send on schedule even if the server falls behind;
   - burst (phase 2) and trace replay (phase 2).
4. Streams each response over SSE, timestamping (steady clock) send, first byte, first content
   token, every subsequent token and completion; reads token counts from the `usage` field.
5. Aggregates per-request records (warm-up excluded) into: TTFT, TPOT, inter-token latency and
   end-to-end latency (mean, p50, p90, p99, max), requests/s, output tokens/s, error rate by
   kind, and goodput (share of requests meeting all SLOs).
6. Shows live progress in the terminal and writes: a summary table to stdout, `summary.json`,
   per-request `raw.jsonl`, and `report.csv`.
7. Phase 2: sweep mode (step the load level, stop when goodput drops below a threshold, report
   the knee), HTML report with charts, burst and trace-replay arrivals, TGI native adapter.

## Constraints
- **Language/build:** C++20, CMake presets, vcpkg manifest mode (as in CLAUDE.md).
- **Dependencies allowed (vcpkg):** `asio` (standalone), `openssl`, `simdjson` (hot-path parsing),
  `nlohmann-json` (config/output), `cli11`, `yaml-cpp`, `fmt`. HdrHistogram if a vcpkg port is
  available, otherwise a small own log-bucketed histogram with documented error bound. No
  Boost unless justified in the design. No GPL dependencies.
- **Architecture:** extension points as interfaces: `WorkloadSource`, `ArrivalProcess`,
  `BackendAdapter`, `Reporter`. N worker threads, one event loop each; per-thread lock-free
  recording on the hot path; no locks or allocations per token where avoidable.
- **Measurement correctness:** open-loop mode must not wait for responses before sending
  (no coordinated omission); all timing via `std::chrono::steady_clock`; warm-up excluded.
- **Performance:** client overhead must not distort results: at 100 streams, and at 2,000
  staggered streams up to 3,000 req/s, against the mock server, the measured TTFT must stay within
  1 ms (p50) of the mock's configured TTFT, with the mock's own send delay <= 0.2 ms (p50);
  otherwise the run is invalid.
  Must sustain 10,000 concurrent streams on a single 8-core machine. (assumed targets)
- **Testing without GPUs:** include a mock OpenAI-compatible SSE server (C++, in `tests/` or
  `tools/`) with configurable TTFT, per-token delay, output length, error/disconnect injection.
  All unit and integration tests run against it; CI never needs a real model.
- **Platforms:** Linux x86_64 (primary), macOS arm64 (best effort). Windows out of scope.
- **Distribution:** static Linux binary; Docker image < 100 MB. (assumed)
- **License:** Apache-2.0 (add `LICENSE`). (assumed)
- **Out of scope (v1):** GUI/web UI, tokenizer, output-quality evaluation, gRPC, non-streaming-only APIs.

## Output format
1. `docs/design.md`: components, threading model, data flow, how open-loop timing avoids
   coordinated omission, histogram choice, key decisions with alternatives, open questions.
2. `docs/diagrams/architecture.puml`, `sequence.puml`, `classes.puml`: updated to the final design.
3. Source in the standard layout (`include/tokstress/`, `src/`), CLI in `src/main.cpp`,
   unit tests (coverage >= 80 %) and integration tests against the mock server.
4. Benchmarks in `benchmark/`: micro-benchmarks for the SSE parser, chunk decoding and histogram
   recording following the n/threads convention, plus an end-to-end self-overhead benchmark
   against the mock server (results in `benchmark/results/`).
5. `README.md`: one-line pitch, quickstart, example output table, CLI reference, comparison of
   load modes, how to read the metrics.
6. Pipeline green.

## Acceptance criteria
- [x] `tokstress --url http://localhost:8000/v1 --model m --concurrency 32 --duration 30s`
      runs against the mock server and prints TTFT, TPOT, ITL, E2E percentiles, req/s, tok/s, error rate.
      (`ClosedLoopIntegration.*` in tests/integration/test_closed_loop.cpp; also run manually via the CLI.)
- [x] `--rate 20 --mode poisson` sends requests at 20 ± 1 req/s over 60 s regardless of server latency
      (verified with a mock configured to respond slowly).
      (`PoissonRateIntegration.HoldsTargetRateAgainstASlowServer`; CLI manual run held 19.35 req/s over 20s.)
- [x] `--slo-ttft 500ms --slo-tpot 50ms` reports goodput; a test with a known mock latency
      distribution checks the value.
      (`Aggregator.GoodputWithKnownLatencyDistributionAndSlo` checks an exact expected goodput of 0.70;
      `SloGoodputIntegration.*` checks both directions end-to-end.)
- [ ] Measured TTFT/TPOT match the mock's configured delays within 1 ms (p50) at 100 streams
      (TTFT 50 ms, ITL 10 ms), and at 2,000 staggered streams up to 3,000 req/s (TTFT 500 ms, ITL
      50 ms). The mock's send delay is reported and must be <= 0.2 ms (p50), otherwise the run is
      invalid and says nothing about the client. 2,000 streams at 50/10 ms (about 21,000 req/s) is a
      capacity trend, not a criterion: client and mock then compete for the same cores.
      (`AccuracyIntegration.*`, the 2,000-stream case with `TOKSTRESS_HEAVY_TESTS=1`; trend in
      `BM_E2eOverhead`. Rationale: decision 2 in docs/design.md.)
      **Met on macOS arm64** (Apple M2, Release, 10/10 runs: TTFT +0.2 ms at 100 streams, +0.2-0.4 ms
      at 2,000; TPOT +0.1 ms). Open until verified on Linux x86_64, the primary platform.
- [x] SSE parser unit tests: events split across reads at every byte offset, multi-line `data:`,
      comments/keep-alives, `[DONE]`, malformed JSON.
      (tests/unit/test_sse_parser.cpp for framing; malformed *JSON* specifically in
      `OpenAiChatAdapter.MalformedJsonClassifiedNotThrown`/`TrailingGarbageAfterJsonIsMalformed`.)
- [x] Errors are classified and counted, not crashes: connection refused, HTTP 4xx/5xx,
      mid-stream disconnect, timeout.
      (tests/integration/test_errors.cpp, one case per failure mode.)
- [x] Warm-up requests are excluded from statistics.
      (`Aggregator.WarmupRecordsExcludedFromEveryStatistic`; `WarmupExclusionIntegration.*` end-to-end.)
- [x] `summary.json`, `raw.jsonl` and `report.csv` are written and documented in the README.
      (`OutputsIntegration.AllThreeFilesExistParseAndAgreeWithReturnedSummary`; README "Example output".)
- [x] Shared-prefix workload sends identical system prompts within a group (verified by the mock).
      (`SharedPrefixIntegration.SystemPromptHashIsConstantWithinGroupAndDiffersAcrossGroups`.)
- [ ] Works unchanged against a real vLLM or llama.cpp server (manual check, documented in README).
