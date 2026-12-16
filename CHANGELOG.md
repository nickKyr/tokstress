# Changelog

Format: [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## [Unreleased]

## [0.6.0] - 2026-12-16

### Changed

- `summary.json` has `redirect_location`: where a redirect (3xx) sent the requests, or `null`.
  `schema_version` is 8, the one change of layout in this release; `tokstress report` reads 8
  and every older version.
- Messages on stderr have three levels, each line starting with its prefix: `tokstress: error:`,
  `tokstress: warning:` and `tokstress: note:`, from `tokstress report` too. Errors that had no
  prefix (`error: ...`, `invalid configuration:`, a bad flag or config file) and notes that had
  only `tokstress:` (the raised `--input-max`, how prompts are sized, the 404 hint) now have
  theirs. The startup lines that describe the run (URL, model, seed, extra body, the sweep's
  levels) and the progress line are as before, and so is stdout, the summary's own `ABORTED:` and
  `WARNING:` lines included. Exit codes are unchanged.

### Fixed

- A written config file (`--write-config`, and a run's `config.toml`) repeats the run exactly:
  decimal settings (`--input-mean`, the spreads, `--rate`, `--sweep-min-goodput`,
  `--sweep-plateau`) were written with 6 significant digits, so `--input-mean 1234567` came back
  as 1234570, and a duration with a fraction of a millisecond could be read back 1 ns short.
- HTTPS to an IP address (`--url https://10.0.0.5/v1`) no longer sends the address as the TLS
  server name (SNI), which RFC 6066 does not allow and strict servers reject. Host names are sent
  as before.
- A chunk size too large for the client (more than 64 bits) is a malformed response; it used to
  wrap around and end the response early.
- `--url` with an IPv6 address in brackets works (`http://[::1]:8000/v1`): the host was split at
  its first `:`. The `Host` header keeps the brackets. A URL with an empty port, a port that is
  not a number from 1 to 65535, an IPv6 address without brackets, or an IPv6 zone ID (not
  supported) is now a usage error (exit code 2) that says what is wrong, before anything starts.
- A `--url` with credentials (`user@` or `user:password@`), a query string (`?...`) or a fragment
  (`#...`) is a usage error (exit code 2). Credentials were taken as part of the host name, and a
  query or fragment ended up in the middle of every request's path. The credentials error points
  to `TOKSTRESS_API_KEY`/`OPENAI_API_KEY` and does not print the password; an `api-version` query
  points to Azure OpenAI's v1 endpoint (`https://<resource>.openai.azure.com/openai/v1`).
- Chunked responses are decoded as they arrive: a chunk's data is passed on piece by piece
  instead of being collected whole first. A chunk of any size, up to the 64-bit maximum
  (`ffffffffffffffff`, which used to wrap the arithmetic and end as a misleading error), no
  longer builds up in memory, and tokens inside a large chunk are now timestamped as they arrive,
  not all at the chunk's end. A chunk size of more than 16 hex digits is a malformed response.
- A redirect (3xx) is an `http_error`. It used to reach the stream code, so every request failed
  as `empty_response` with no explanation (for example `http://` to an HTTPS-only host). tokstress
  does not follow redirects; a run that fails on them ends with `hint: the server redirected to
  <location>`, plus `use --url <url>` when the location ends in the route tokstress appends, on
  stderr, in the sweep table and on the report page. The location comes from the server: control
  characters and escape sequences are replaced, credentials masked, and it is cut at 200
  characters. A 3xx without a `Location` (such as 304) is an `http_error` with no hint.
- Length and load settings that the standard library cannot use are usage errors: a negative
  `--input-spread`/`--output-spread` (it built a uniform distribution with its ends swapped, or a
  normal one with a negative standard deviation: undefined behaviour), a `--rate` that is NaN or
  infinite, an infinite `--sweep-plateau`, and a `--sweep` range that overflows to infinity. A
  uniform or normal length with spread 0 is the fixed length it describes; it used to build a
  normal distribution with a standard deviation of 0. The memory messages say "more than
  99999%" where a saturated estimate used to overflow the percentage.
- A response line (the status line, a header, a chunk-size line or a trailer) of more than
  64 KiB, or a header section of more than 64 KiB, is a malformed response. A server that never
  ended a line made the buffer grow until a timeout fired.
- An HTTP/1.0 response closes its connection unless it says `Connection: keep-alive`, as
  HTTP/1.0 specifies. The connection used to be kept, so the next request on it found it closed
  and needed the stale-connection retry.
- A response with neither Content-Length nor chunking (its body ends when the server closes the
  connection) no longer keeps its whole body in memory while it streams in.
- Parsing a read that holds many SSE lines is linear again: the parser searched for `\r` to the
  end of the read on every line of a stream that has none (and for `\n` in a CR-only stream). A
  64,000-event read took 1.07 s, and now takes 1.4 ms.
- Any unexpected error ends in `error: ...` and exit code 1, never an abort; so does a mock server
  whose port is in use.
- A length above 16,777,216 tokens is a usage error (exit code 2): `--input-mean`,
  `--output-mean`, their upper end with the spread, `--input-min`/`--input-max`,
  `--output-min`/`--output-max` and `--prefix-tokens`, from a flag or a config file. A mistyped
  `--input-mean 100000000` used gigabytes of memory before connecting, and `4294967295` never
  started. NaN and infinity are rejected too.
- Before connecting, tokstress estimates the memory its prompts need. Above half of the memory
  available (the machine's, or a container's limit) it stops with a usage error naming the flags
  to lower; above a tenth it warns. In open loop the requests in flight are an estimate and can
  only warn.
- In open loop, a server that falls behind `--rate` could pile up requests in flight until the
  machine ran out of memory. Their prompts are now counted during the run. Above half of memory,
  less the prompts the run holds anyway, the run is aborted like `--abort-after`: partial
  results, exit code 1, and a message that names the requests in flight, the bytes and the rate.
- `--dataset` is checked too: a file larger than half of memory is a usage error before it is
  loaded, and the memory estimate uses the longest prompt loaded. The file is loaded once per
  invocation, not once per sweep step.

### Security

- A URL with credentials (`user:password@`) was written in plain text by `--write-config` and
  echoed in command-line errors. Such URLs are now rejected before anything is written, and
  credentials are masked (`***@`) in every message.

## [0.5.2] - 2026-12-15

### Fixed

- A length mean outside its bounds was clamped without a word: `--input-mean 16384` sent
  ~4096-token prompts, because `--input-max` defaults to 4096 (the same for `--output-*`). A max you
  did not give is now raised to fit the mean and spread (mean + spread for `uniform`, mean + 3
  standard deviations for `normal`), and the startup line says so; the raised max is in
  `config.toml`. A max you gave below the mean, or a min above it, is a usage error (exit code 2)
  naming both flags. `--write-config` writes `input-max` and `output-max` commented out unless you
  gave them, so raising a mean in the file it writes raises the max too. A run's `config.toml`, and
  config files saved by earlier versions, have every key, `input-max = 4096` included: raising
  `input-mean` (or `output-mean`) in one of those now also needs its max raised.
- The startup line says that prompts are sized at ~4 characters per token and that the summary's
  `input mean` is the server's count.

## [0.5.1] - 2026-12-15

### Changed

- The accuracy test and benchmark measure tokstress's added latency exactly per request instead of
  from histogram steps: 0.09 ms at 2,000 streams, 0.12 ms at 100 (criterion ≤ 1 ms).

### Fixed

- `--output-dir` help lists every result file, including `config.toml` and `report.html`.
- README: exit codes, CLI reference, example output from a real llama.cpp run; images load on PyPI.

## [0.5.0] - 2026-12-14

### Added

- An HTML report: every run writes `report.html` to `--output-dir`, one self-contained page with
  the run's settings, the same warnings as the terminal, the headline numbers, charts over time
  (TTFT, E2E and TPOT percentiles, throughput, requests in flight, errors), TTFT, TPOT, E2E and ITL
  histograms, errors and outcomes, client health and the run's `config.toml`. Every chart has
  tooltips and a table view. A sweep also writes a page of its own, with the conclusion, the levels
  and charts of throughput, TTFT and goodput per level (the knee marked), linked both ways with each
  level's page; it is rewritten after every level, so an interrupted sweep still has one. The page
  works offline and makes no requests (a Content Security Policy forbids them), follows light and
  dark mode, fits a phone and prints. It stays small (about 65 KB for a minute's run, 125 KB for a
  million requests), and a failure to write it only warns: the exit code and the other files are
  unchanged. See [HTML report](README.md#html-report).
- `--no-html` (config key `html = false`) skips `report.html`.
- `tokstress report <results-dir>` builds the pages again from a run's or a sweep's files, also
  for results of older versions (without the charts over time before 0.5.0, and only what
  `summary.json` holds without `raw.jsonl`). Exit code 0 when written, 1 when the directory cannot
  be read (a `summary.json` or `sweep.json` from a newer tokstress is a clear error, and no page is
  written), 2 for a usage error.
- `raw.jsonl` and `report.csv` have `t_ms` and `end_ms`: when each request was scheduled and when it
  completed, in ms from the start of the measurement window (negative during warm-up). `end_ms` is
  there for failed requests too, unlike `e2e_ms`, and missing for truncated ones. They are the last
  two CSV columns, so the others keep their positions.
- `summary.json` has `tokstress_version` and `platform` (which tokstress ran the test, and where),
  `measured_s` (the time the rates are over: the duration, or less if the run aborted),
  `itl_bins`, the ITL histogram as at most 200 log-spaced `[lo_ms, hi_ms, count]` bins, and
  `pool_wait` and `connect_turn_wait`, the two parts of `connection_wait` (waiting for one of the
  `--max-connections`, and for a turn to connect), in the same shape as `connection_wait`.
  `schema_version` is 7.

### Fixed

- Random seeds are below 2^53 (about 9 * 10^15) instead of using all 64 bits. Half of the old ones
  were above 2^63, which made `config.toml` invalid TOML (integers are signed 64-bit) for strict
  parsers, and almost all were above 2^53, so JSON readers that use doubles, such as JavaScript's
  `JSON.parse` and jq, rounded the seed in `summary.json` and `sweep.json`: repeating the run with
  it sent different prompts. `--seed` still accepts any 64-bit number, so older runs can be
  repeated, and warns from 2^53 on, naming the tools that cannot read such a seed back exactly.
- `connection_wait` in `summary.json` was 1e-06 ms (p50, p99, ...) when no request waited: the
  histogram's floor of 1 ns. It is now 0, as are its new parts, and its mean is exact.

## [0.4.0] - 2026-12-13

### Added

- tokstress reports when it cannot prepare requests as fast as it sends them (very long prompts on few
  workers). The worker then waits, which delays the tokens of all its streams; until now nothing said
  so. `summary.json` has `prepare_waits`: `count`, `total_ms`, `longest_ms` and
  `worst_worker_blocked_share`, without warm-up. If the worst worker was blocked for more than 1% of
  the measured time, the run counts as `client_saturated`: a warning suggests more `--workers` or
  shorter prompts, and a sweep stops at that level.
- `schema_version` in `summary.json` is 6 (adds `prepare_waits`).
- Releases also appear on the GitLab mirror (<https://gitlab.com/NikolausK/tokstress>): the same
  notes, with links to the GitHub release's binaries and checksums.

### Changed

- A sweep stopped by a saturated client names the cause (late sends, waiting to connect or request
  preparation) with the matching remedy. It used to blame the schedule delay in every case.
- When several causes saturate the client, the run's warning and the sweep's note and conclusion name
  them all in one message and list each remedy once, instead of one warning per cause.

## [0.3.1] - 2026-12-12

### Added

- A run (or sweep) that aborts or in which every request failed, mostly with HTTP 404, prints a
  hint: check that `--url` ends in `/v1` and that `--model` is a model the server serves
  (`GET <url>/models` lists them).

### Fixed

- `report.csv` lacked the `prompt_hash` column of `raw.jsonl`, although the README says both carry
  the same per-request fields. It is now the last column; the others keep their positions.
- `report.csv` rounded times to 6 significant digits, so long requests lost up to 1 ms (123456.78 ms
  became 123457). It now writes them exactly as `raw.jsonl` does, the shortest form that reads back
  as the same number; zero times are written `0.0`, as in `raw.jsonl`.
- The client-saturated warning and the sweep's conclusion suggested `--precise-timers` on Linux,
  where it rarely helps. They suggest it only on macOS, where plain timers wake ~1 ms late; on Linux
  they suggest more `--workers`, a lower `--rate` or fewer other processes.

## [0.3.0] - 2026-12-11

### Added

- **Sweep mode** (`--sweep`): one complete run per load level, from low to high, stopping at the
  knee. The level is `--concurrency` in closed loop and `--rate` in open loop, given as a list
  (`1,4,16`) or a range (`1:1024:x2` doubles, `2:10:+2` adds). With SLOs, a level passes if its
  goodput is at least `--sweep-min-goodput` (default 0.9); without, if it raises output tok/s by at
  least `--sweep-plateau` (default 5%). The sweep also stops when a level fails, is aborted,
  saturates the client or cannot start. It reports the knee (always one of the listed levels: the
  limit lies between it and the next) or says that every level passed, plus the throughput peak.
  Each level writes its usual files to `step-NN-...` and uses its own seed, so no level is served
  from another's prompt cache; the sweep writes `sweep.json` and `sweep.csv`. It warns before
  starting if the highest level needs more connections than `ulimit -n` allows. See "Sweep mode" in
  the README.
- `tools/plot_sweep.py`: charts a sweep (throughput, TTFT, goodput per level, with the knee) from
  its `sweep.json`.
- Mock server: `--max-parallel N` (`MockConfig::max_parallel`) generates at most N responses at
  once and queues the rest, like llama.cpp's `--parallel`, so its TTFT grows with the load.

## [0.2.2] - 2026-12-09

### Fixed

- **Security:** HTTPS connections check that the server's certificate is for the host in `--url`.
  Before, any certificate that chained to a trusted CA was accepted, for any site, so a
  man-in-the-middle with a valid certificate of its own could read the prompts and the API key.
  A server whose certificate does not match its URL now fails to connect (`connect_failed`).

## [0.2.1] - 2026-12-07

### Changed

- The README's links to other files of the repository are absolute GitHub URLs, so that they also
  work on the PyPI page, which resolves relative links against pypi.org.

### Removed

- `docs/how_it_works.md`, the plain-English walkthrough, and the README's link to it.

## [0.2.0] - 2026-12-07

### Added

- `--write-config FILE` writes the settings a command line would run with (flags, `--config` file
  and defaults) as a config file with every setting and its description, and exits without
  running: a way to start a file.
- Every run writes its settings to `config.toml` in `--output-dir`, with the seed it used and never
  the API key: `--config results/config.toml` repeats the run.
- `--progress` and `--prewarm` flags, the settings behind `--no-progress` and `--no-prewarm`: a
  config file says `progress = false` and `prewarm = false`.
- CI: a `clang-tidy` job, report only for now: findings by check in the run's summary.
- `tokstress-macos-arm64`, a standalone binary for Apple silicon with macOS 11.0 or newer, in each
  GitHub release: the macOS wheel's executable, which links only libSystem and libc++, tested on a
  fresh macOS runner against the mock server before the release. It is not signed: download it with
  `curl`, or remove the quarantine flag of a browser download (see "Standalone binaries" in the
  README). `pipx install tokstress` or `uvx tokstress` remain the recommended way on macOS.
- `.sha256` checksum files next to both release binaries.

### Changed

- **Breaking:** config files are TOML-style (read by CLI11, not a strict TOML parser) instead of
  YAML, and their keys are the long flag names: `--config run.toml` with `concurrency = 64`, `slo-ttft = "500ms"`, `input-mean = 256`.
  The YAML names that differed from the flags are gone (`input_tokens.mode` and its other members,
  `slo.ttft`, `prewarm_connections`, `dump_stream` and the other snake_case keys). `extra-body` is
  a JSON string (`extra-body = '{"top_k": 20}'`), no longer a mapping. Tables and unknown keys are
  rejected, with a hint for a snake_case key; the API key is still rejected and comes from the
  environment only. Precedence is unchanged: flags, then the file, then the defaults. See "Config
  files" in the README.
- Every flag is defined once, in `src/cli.cpp`, which parses the flags and the config file with
  CLI11; `--help` lists the settings in groups, with their defaults.
- **Breaking:** exit codes. 0: the run finished. 1: the run failed (aborted, no connection at
  startup, every request failed). 2: nothing ran, because of a bad flag, a bad config file or an
  invalid configuration. An invalid configuration used to exit with 1, and a bad flag with CLI11's
  codes (100 and up). See "Exit codes" in the README.
- Validation messages name the flag (`--input-min must be <= --input-max`).
- The standalone Linux binary `tokstress-linux-x86_64` is the Linux wheel's executable, built in the
  manylinux_2_28 image, so it needs glibc 2.28 or newer (RHEL/Rocky/AlmaLinux 8+, Debian 10+, Ubuntu
  20.04+) instead of 2.35. The release workflow no longer builds it a second time on Ubuntu 22.04
  (the `dist-linux` job is gone); a new `binary-test-linux` job runs it on AlmaLinux 8 against the
  mock server before the release.

### Removed

- The YAML loader, and with it the yaml-cpp dependency.

## [0.1.2] - 2026-12-06

### Added

- Python wheels with the native executable only, installed as a script, so that `pip install
  tokstress`, `pipx install tokstress` and `uvx tokstress` run it from `PATH` with no Python shim:
  `py3-none-manylinux_2_28_x86_64` (built in the manylinux image, checked with auditwheel) and
  `py3-none-macosx_11_0_arm64`. Each is installed in a fresh venv and run against the mock server
  before it is published. See `packaging/README.md`.
- The `Release` workflow: on a `v*` tag it builds and tests both wheels and the Linux binary,
  publishes the wheels to TestPyPI and, after approval, PyPI (trusted publishing, no stored token),
  and creates a GitHub Release with the changelog section, the wheels and the Linux binary.

### Changed

- The version is set only in `CMakeLists.txt`: `tokstress --version` and the wheel read it from
  there, and `vcpkg.json` no longer has one.
- The project moved to GitHub (<https://github.com/nickKyr/tokstress>), and CI from GitLab CI to
  GitHub Actions (`.github/workflows/`). The standalone Linux binary is attached to each GitHub
  Release instead of being a CI artifact. The GitLab project is a mirror without CI.

### Removed

- The Docker image in the GitLab container registry; build it from the `Dockerfile` instead. The CI
  image (`ci/Dockerfile`): the GitHub runners have the toolchain.

### Fixed

- The `dist-linux` check that the binary does not link libstdc++, libgcc or OpenSSL dynamically
  could not fail (a `!` command does not stop a shell with `set -e`).
- `tools/mock_server/` was missing from the paths that start the build and test jobs.
- `PoissonRateIntegration.HoldsTargetRateAgainstASlowServer` failed by chance in about 1 run in 6:
  since the seed became random per run, its Poisson arrival count varied, and the tolerance was
  1.4 sigma. Integration tests now run with a fixed seed (`test::kTestSeed`), and the rate check
  allows 4 sigma of the Poisson spread.

## [0.1.1] - 2026-12-06

### Added

- `--dump-stream DIR` (YAML `dump_stream`): each response's raw bytes, headers and body as received,
  in `DIR/<seq>.http`, written off the measurement threads.
- Error kinds `empty_response` (a complete 200 response without a content token) and
  `unsupported_encoding` (a compressed response).
- `--extra-body '<json>'` (YAML `extra_body`, a JSON string or a mapping): a JSON object whose fields
  are added to every request body, e.g. `{"chat_template_kwargs":{"enable_thinking":false}}`.
  Checked at startup; fields tokstress sets itself are rejected. Printed at startup and written to
  `summary.json` as `extra_body`.
- CI job `dist-linux`: a standalone x86-64 Linux binary (built on Ubuntu 22.04, static libstdc++ and
  libgcc, stripped; needs glibc 2.35+) as the artifact `dist/tokstress-linux-x86_64`, on the default
  branch and tags.
- `docs/examples/vllm-kaggle-t4-2026-12-05.md`: a measured run against vLLM on a Kaggle T4, with
  charts and the script that draws them (`tools/plot_kaggle_results.py`).

### Changed

- **A response without a single content token is `empty_response`, not a success**, even with
  `[DONE]` or a `finish_reason`. Such requests had no TTFT and were counted as successes.
- A stream is complete with `[DONE]`, a `finish_reason` or usage (usage used to be insufficient).
- Requests send `Accept-Encoding: identity`.
- `schema_version` in `summary.json` is 5 (adds `extra_body`).
- CI: the build, test, benchmark, `dist-linux` and `docker` jobs run only when a push changes the
  sources, tests, benchmarks or build and CI configuration; a push of documentation, figures or
  `tools/` scripts runs only `pre-commit`. Tags run every job.
- CI: job retries use the failure reasons that replaced the deprecated `stuck_or_timeout_failure`.

### Removed

- `docs/design.md` and `docs/problem_statement.md`, and the references to them in the README,
  `docs/how_it_works.md` and code comments. `docs/how_it_works.md` describes how tokstress works;
  the accuracy criterion is in `benchmark/README.md`.

### Fixed

- A usage object without `prompt_tokens`/`completion_tokens` (e.g. only `input_tokens`) counted as
  usage of 0 tokens and could overwrite an earlier, correct one.
- A later chunk with `finish_reason: null` or another reason no longer replaces the first real one.
- Status lines, headers and chunk framing ending in a bare LF are accepted.

## [0.1.0] - 2026-12-04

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
- `connection_wait_ms` in `raw.jsonl` and `report.csv`; `connection_wait` and
  `connection_waits` in `summary.json`.
- `schema_version` in `summary.json`, now 4 (files without it are version 1).
- `seed` and `seed_random` in `summary.json`; the startup line prints the seed (`seed=N (random)`).
- `prompt_hash` in `raw.jsonl`: a stable 64-bit hash (16 hex digits) of each request's messages, to
  spot a prompt sent twice, within a run or across runs.
- A warning when the server had at least 80 % of the prompt tokens cached without `--prefix-groups`:
  it had most likely seen the prompts before, and TTFT is optimistic. `prompts_seen_before` in
  `summary.json`.
- Cached prompt tokens as reported by the server (`prompt_tokens_details.cached_tokens` or llama.cpp's
  `timings.cache_n`): in the summary, in `summary.json` (`cache_reported`,
  `mean_cached_prompt_tokens`, `cached_prompt_share`), `raw.jsonl` and as the last column of `report.csv`.
- The summary says how many requests timed out and are therefore missing from the latencies;
  `timed_out` in `summary.json`.
- `--max-idle` (YAML `max_idle`, default 3s): idle connections are closed before the server does it,
  which avoids most retries.
- A startup warning if `--max-connections` is smaller than `--workers` or not a multiple of it.
- `--pin-threads` (YAML `pin_threads`): pins workers to CPUs on Linux.
- `--precise-timers` (YAML `precise_timers`, off by default): punctual open-loop sends at the cost
  of CPU.
- *Client saturated* warning when the p50 of `schedule_delay` or of the wait to connect exceeds 1 ms (documented, but never printed).
- `TOKSTRESS_REQUIRE_VALID=1` and a manual/nightly `accuracy` CI job.
- ctest label `accuracy` for the `AccuracyIntegration` tests.
- Mock server: `--spin-us` (poll before token deadlines, default 2000), `--ttft-jitter-ms`,
  `GET /__send_delay`.
- `attempted_requests_per_s`, `http_errors_by_status`, `retries` and `abort_reason` in
  `summary.json`; `retries` in `raw.jsonl` and `report.csv`.

### Changed

- **Breaking:** the seed is random per run unless `--seed` (YAML `seed`) is given; it used to be 42.
  Pass the printed seed to repeat a run's prompts.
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
- Closed-loop slots back off after every failure (50 ms doubling to 500 ms, reset by a success) and
  honour `Retry-After` on 429 and 503.
- Synthetic prompts are random words instead of a repeated filler text, and differ for the same seed
  from those of earlier versions. Token counts per prompt change slightly.
- Request `seq` numbers are assigned when a request is prepared, so they can have gaps at the end.

### Fixed

- `Retry-After` dates after 2262 were read as 0 s on Linux (libstdc++ counts `system_clock` in
  nanoseconds, which overflow); they are now capped at 24 h on every platform.
- The unit test for `--precise-timers` failed on busy or virtualized runners: it checks behaviour now
  (in order, never early, p50 under 5 ms); the 0.5 ms precision is checked only in the Release
  `accuracy` job (`AccuracyIntegration.PreciseTimersFireWithinHalfAMillisecond`).
- **Results of repeated runs with the default seed were optimistic.** Every run without `--seed` used
  seed 42 and sent the same prompts as the previous one, which llama.cpp then answered from its
  prompt cache. Measured with Poisson 2/s and ~57-token prompts: 97 % of the prompt tokens cached and
  TTFT p50 23 ms on a rerun, against 42 % (the chat template) and 47-52 ms on a first run. Earlier
  real-server results, except the first run after a server start, are affected; repeat them.
- **TTFT results of earlier versions for long synthetic prompts were optimistic.** All synthetic prompts
  (and the prompts of different seeds) were nearly identical, so servers with a prompt cache, such as
  llama.cpp's per-slot cache, skipped most of the prefill. Repeat such measurements; results with
  short prompts are affected less. Results for shared prefixes are affected, too: the part after the
  prefix was also cached.
- Building long prompts delayed the send (`schedule_delay` ~0.9 ms for ~1,200 tokens in a debug build)
  and was included in TTFT; requests are now built ahead of time, on a helper thread per worker.
- Closed-loop runs sent thousands of requests per second to a server that failed them quickly.
- Constant-rate mode sent one request per worker at the same instant; it now follows one global
  schedule, starting at time 0 instead of one interval later.
- Closed-loop runs ignored `--drain-timeout` and waited for every in-flight request. The drain starts
  at the planned end in every mode (in open loop it started at the last send).
- `--connect-timeout` did not cover the TLS handshake, which could hang forever.
- Timeouts were reported as `mid_stream_disconnect`.
- Requests failed on keep-alive connections the server had closed while idle.
- Streams without `[DONE]` or `finish_reason` counted as successes; failed streams leaked into ITL.
- Content in an event that also carries `usage` was dropped.
