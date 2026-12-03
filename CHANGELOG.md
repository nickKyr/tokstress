# Changelog

Format: [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## [Unreleased]

### Added

- `--first-byte-timeout` (YAML `first_byte_timeout`, default 30s): time until the first response
  byte, reported as `first_byte_timeout`. This is what `--ttft-timeout` used to bound, except that
  the clock starts at the scheduled time, like TTFT.
- `--abort-after` (YAML `abort_after`, default 10s): abort when no token and no successful request
  arrived for that long and at least 3 requests failed since, keeping partial results. (Replaces `--max-consecutive-errors`,
  which earlier development builds had.)
- `--connect-concurrency` (YAML `connect_concurrency`, default max(8, workers)): connects at once, before and during a run; waiting for a turn counts as `connection_wait`
  and toward `--connect-timeout`. Pre-warm retries refused connects with a backoff and warns if it
  ends short of the target.
- ctest label `slow`; the pre-push hook skips these tests, CI runs all.
- Mock server: explicit listen backlog (4096, subject to the kernel's limit).
- Error kinds `connect_refused` (nothing listens) and `connect_reset` (accept queue full, observed on macOS),
  split from `connect_failed`.
- Error kinds `no_response` and `incomplete_stream`; HTTP errors broken down by status code.
- One retry when a reused keep-alive connection turns out to be closed, counted as `retries`.
- `--max-connections` (YAML `max_connections`), with the `connection_wait` metric and the error kind
  `connection_wait_timeout`.
- `connection_wait_ms` in `raw.jsonl` and as the last column of `report.csv`; `connection_wait` and
  `connection_waits` in `summary.json`.
- `schema_version` in `summary.json`, starting at 2 (files without it are version 1).
- A startup warning if `--max-connections` is smaller than `--workers` or not a multiple of it.
- `--pin-threads` (YAML `pin_threads`): pins workers to CPUs on Linux.
- `--precise-timers` (YAML `precise_timers`, off by default): punctual open-loop sends at the cost
  of CPU.
- *Client saturated* warning when the p50 of `schedule_delay` or of the wait to connect exceeds 1 ms (documented, but never printed).
- `TOKSTRESS_REQUIRE_VALID=1` and a manual/nightly `accuracy` CI job.
- Mock server: `--spin-us` (poll before token deadlines, default 2000), `--ttft-jitter-ms`,
  `GET /__send_delay`.
- `attempted_requests_per_s`, `http_errors_by_status`, `retries` and `abort_reason` in
  `summary.json`; `retries` in `raw.jsonl` and `report.csv`.

### Changed

- `ttft_timeout`, `first_byte_timeout` and `request_timeout` are reported only for requests that were
  sent; a deadline passing before that is `connection_wait_timeout`.
- **Breaking:** `--ttft-timeout` (default 30s) now bounds the first content *token* instead of the
  first response byte, with the TTFT metric's definition and clock. Servers that send headers at
  once but need longer than 30s to produce a token now fail with `ttft_timeout`; raise the limit for
  long prefills. For the old limit use `--first-byte-timeout`.
- **Breaking:** reasoning deltas (`reasoning_content`, `reasoning`) count as content tokens for TTFT,
  TPOT, ITL and the fallback token count. On reasoning models TTFT is now the first reasoning token.
- **Breaking:** `--request-timeout` bounds the whole request; it used to restart on every read.
- **Breaking:** `requests_per_s` in `summary.json` is replaced by `successful_requests_per_s` (it used to
  include failures; those are in `attempted_requests_per_s`). Latency fields without samples are
  `null` in `summary.json`.
- The run clock starts after pre-warm; a run fails at startup if pre-warm opens no connection.
- Accuracy criterion: 1 ms (p50) at 100 streams and at 2,000 staggered streams up to 3,000 req/s,
  valid only if the mock's send delay is <= 0.2 ms. The tests now enforce 1 ms (they allowed 10/5).
- `benchmark/results/overhead.md` replaces `speedup.md` and `speedup.png`.
- `--request-timeout` defaults to 600s (was 120s), with a startup warning if the longest output at 10
  tokens/s would exceed it.
- **Breaking:** 0 means no limit for every timeout, including `--drain-timeout`.
- The host is resolved once at startup (within `--connect-timeout`) and again only after repeated
  connect failures; it used to be resolved for every connection. An unresolvable host fails the run.
- Closed-loop slots back off after failed connects and after `no_response`.

### Fixed

- Constant-rate mode sent one request per worker at the same instant; it now follows one global
  schedule, starting at time 0 instead of one interval later.
- Closed-loop runs ignored `--drain-timeout` and waited for every in-flight request. The drain starts
  at the planned end in every mode (in open loop it started at the last send).
- `--connect-timeout` did not cover the TLS handshake, which could hang forever.
- Timeouts were reported as `mid_stream_disconnect`.
- Requests failed on keep-alive connections the server had closed while idle.
- Streams without `[DONE]` or `finish_reason` counted as successes; failed streams leaked into ITL.
- Content in an event that also carries `usage` was dropped.
