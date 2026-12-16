# tokstress

[![CI](https://github.com/nickKyr/tokstress/actions/workflows/ci.yml/badge.svg)](https://github.com/nickKyr/tokstress/actions/workflows/ci.yml)
[![PyPI](https://img.shields.io/pypi/v/tokstress?style=flat)](https://pypi.org/project/tokstress/)
![C++20](https://img.shields.io/badge/C%2B%2B-20-blue)

A high-performance **C++20 load tester for LLM inference servers**. Point it at any
OpenAI-compatible endpoint (vLLM, SGLang, llama.cpp, hosted APIs) and it streams realistic traffic
and measures what each user experiences, token by token: time to first token, time per token,
every gap between tokens, and how many requests met your latency targets.

Written in C++ so the client never becomes the bottleneck: asynchronous I/O on one event loop per
worker thread drives thousands of concurrent streams from a single machine while adding well under
a millisecond to the latencies it reports. It ships as one standalone binary, with no Python or
other runtime to install.

**Contents:** [Why tokstress](#why-tokstress) · [How accurate is it?](#how-accurate-is-it) · [Example results](#example-results) · [Quick start](#quick-start) · [Standalone binaries](#standalone-binaries) · [Example output](#example-output) · [HTML report](#html-report) · [CLI reference](#cli-reference) · [How to read the metrics](#how-to-read-the-metrics) · [Load modes](#load-modes) · [Sweep mode](#sweep-mode-finding-the-knee) · [more…](#benchmarks)

## Why tokstress

- **Built for performance in modern C++.** C++20 with asynchronous networking, simdjson for
  parsing the token stream, and requests prepared ahead of time off the timed path. One standalone
  binary with nothing to install: copy it next to the server and run it (supported systems in
  [Standalone binaries](#standalone-binaries)).
- **Metrics users actually feel.** Time to first token (TTFT: how long until text starts to
  appear), time per output token (TPOT: how fast it then streams) and every gap between tokens
  (ITL), as p50/p90/p99/max, plus whether each answer hit its length limit or finished on its
  own. Total request time alone hides most of this.
- **Goodput: how many requests were fast enough.** Set your targets (SLOs), e.g.
  `--slo-ttft 500ms --slo-tpot 50ms`, and tokstress reports the share of requests that met all
  of them. A server can produce plenty of tokens per second while only 5% of users get an
  acceptable response.
- **Finds your server's limit.** `--sweep 1:256:x2` runs one load level after another and stops
  at the knee: the highest load that still meets your targets, and the range where the real
  limit lies.
- **A report you can share.** Every run writes a self-contained `report.html` (latency over
  time, distributions, errors, client health) that opens offline in any browser.
- **Server-confirmed caching.** Cached prompt tokens come from the server's own counters (vLLM,
  llama.cpp), and tokstress warns when a run was mostly served from cache, e.g. a rerun that sent
  the same prompts.
- **Open- and closed-loop load, done right.** Closed loop keeps N users busy. The open-loop
  modes (Poisson, constant rate) send on a fixed schedule whatever the server does, and latency
  runs from the *planned* send time, so a server that falls behind shows up as rising latency
  instead of quietly fewer requests (no [coordinated omission](#load-modes)).
- **Errors that say what went wrong.** 17 error kinds instead of "failed": nothing
  listening, a full accept queue, no headers, no first token, a stream cut off, your own
  connection limit. Each one points at a different cause ([details](#how-to-read-the-metrics)).
- **Safe against real servers.** After a failure, closed-loop users back off (50 → 500 ms,
  honouring `Retry-After`), and a run stops with a clear message once nothing has worked for
  10 s, instead of hammering a struggling server thousands of times per second.
- **Verified accuracy.** Tested against a bundled mock server that knows the exact delays it
  sends, and that invalidates any run in which it was late itself, so a slow test machine can't
  be mistaken for a slow client ([numbers below](#how-accurate-is-it)).

## How accurate is it?

tokstress is checked against its own mock server, where the true delays are known, and against
consistency checks on real servers:

| Check | Result |
|---|---|
| TTFT added by tokstress, 100 streams | +0.12 ms, median over the requests (0.117–0.126 ms in 6 runs; criterion: ≤ 1 ms) |
| TTFT added by tokstress, 2,000 staggered streams at ~2,800 req/s | +0.09 ms, median over the requests (0.091–0.093 ms in 6 runs; criterion: ≤ 1 ms) |
| How late requests were sent (`schedule_delay`): 3,720 requests to vLLM, up to 128 streams | ≤ 0.33 ms p99 |
| Little's law (completed req/s × mean latency ≈ requests in flight) | within ~7% in every closed-loop run |

The mock-server numbers come from a Release build of 0.5.0 on an Apple M2 (method and caveats in
[benchmark/results/overhead.md](https://github.com/nickKyr/tokstress/blob/main/benchmark/results/overhead.md)); the real-server numbers come from
the example reports below.

## Example results

Same server, same model, same GPU, measured two ways: closed-loop users that finish and restart in
lockstep, and Poisson arrivals that behave like independent users.

![Same request rate, very different TTFT](https://raw.githubusercontent.com/nickKyr/tokstress/main/docs/examples/images/ttft_closed_vs_open.png)

*vLLM 0.34 · Qwen2.5-1.5B-Instruct · Tesla T4 (Kaggle). These are the server's numbers, measured
with tokstress; your hardware and model will give different ones.*

The full report, with setup, more charts and commands to reproduce:
[vLLM on a free Kaggle T4](https://github.com/nickKyr/tokstress/blob/main/docs/examples/vllm-kaggle-t4-2026-12-05.md): capacity sweep (1–128
users), closed vs open loop, the overload point, block-granular prefix caching.

Against a hosted API, one run with random prompt lengths shows what a long prompt costs before the
first token:

![TTFT against prompt length on a hosted API](https://raw.githubusercontent.com/nickKyr/tokstress/main/docs/examples/images/hosted_ttft_vs_prompt.png)

*A 27B open-weights model behind a hosted OpenAI-compatible API, measured from a Mac over the
internet.* On the same service, a system prompt that was 97 % served from the prompt cache made the
first token only 12 % sooner, and about 3 % of streams stalled for seconds mid-answer while every
median looked healthy:
[a hosted API](https://github.com/nickKyr/tokstress/blob/main/docs/examples/hosted-api-2026-12-15.md).

## Quick start

### Install

```bash
pip install tokstress              # or: pipx install tokstress
uvx tokstress --help               # run without installing
```

The wheels hold only the native executable (Linux x86-64 with glibc 2.28+, macOS arm64 11.0+), so
`tokstress` runs at full speed whatever Python is installed. Other ways:

- **Standalone binary**, no Python needed: download
  [`tokstress-linux-x86_64`](https://github.com/nickKyr/tokstress/releases/latest/download/tokstress-linux-x86_64)
  or [`tokstress-macos-arm64`](https://github.com/nickKyr/tokstress/releases/latest/download/tokstress-macos-arm64)
  from the latest [release](https://github.com/nickKyr/tokstress/releases) (see
  [Standalone binaries](#standalone-binaries)).
- **Docker**: build the image yourself (see [Docker](#docker)).
- **From source**: as below. How the wheels are built and published: [packaging/README.md](https://github.com/nickKyr/tokstress/blob/main/packaging/README.md).

### Run it

Against a real server, here a local llama.cpp `llama-server` (its output is under
[Example output](#example-output)):

```bash
tokstress --url http://localhost:8080/v1 --model qwen2.5-0.5b-instruct \
    --concurrency 8 --duration 60s --slo-ttft 500ms --slo-tpot 50ms \
    --output-dir results/readme-example
```

If the server needs an API key, set `TOKSTRESS_API_KEY` (or `OPENAI_API_KEY`) first. No server at
hand? Build from source and try the bundled mock server, below.

### Build from source

```bash
./scripts/bootstrap.sh          # local toolchain + git hooks, no sudo needed
source .venv/bin/activate       # cmake, ninja, clang-format, gcovr, pre-commit
cmake --preset dev && cmake --build --preset dev
ctest --preset dev                # -LE slow skips the slow tests, as the pre-push hook does
```

Try it against the bundled mock server (no GPU, no API key needed):

```bash
./build/dev/tools/mock_server/tokstress_mock_server --port 8000 --ttft-ms 50 --itl-ms 10 &
./build/dev/tokstress --url http://localhost:8000/v1 --model demo --concurrency 32 --duration 30s
```

The `dev` preset is a Debug build: it adds under 1 ms to each TTFT. For measurements, use the
installed `tokstress` or a Release build (`cmake --preset release && cmake --build --preset release`,
then `./build/release/tokstress`).

## Standalone binaries

Every [release](https://github.com/nickKyr/tokstress/releases) has the wheels' executables as
standalone binaries, each with its SHA-256 next to it (`<name>.sha256`). They are the same programs
`pip install tokstress` installs, and are run against the mock server before each release.

### Linux

`tokstress-linux-x86_64`: the executable of the Linux wheel, built in the manylinux_2_28 image with
libstdc++, libgcc and OpenSSL linked statically. It needs only glibc 2.28 or newer, e.g.
RHEL/Rocky/AlmaLinux 8+, Debian 10+, Ubuntu 20.04+, and is tested on AlmaLinux 8.

```bash
curl -LO https://github.com/nickKyr/tokstress/releases/latest/download/tokstress-linux-x86_64
curl -LO https://github.com/nickKyr/tokstress/releases/latest/download/tokstress-linux-x86_64.sha256
sha256sum -c tokstress-linux-x86_64.sha256
chmod +x tokstress-linux-x86_64
./tokstress-linux-x86_64 --help
```

### macOS

On macOS, prefer `pipx install tokstress` or `uvx tokstress` (see [Install](#install)): no download
to unblock, and updates with the package manager. The alternative is `tokstress-macos-arm64`, the
executable of the macOS wheel, for Apple silicon with macOS 11.0 (Big Sur) or newer, the wheel's
`macosx_11_0_arm64` tag. vcpkg's libraries are linked statically, so it needs only macOS's own
libSystem and libc++.

The binary is not signed or notarized, so macOS blocks it if it was downloaded by a browser, which
marks the file as quarantined. `curl` does not set that flag, so download it with `curl`:

```bash
curl -LO https://github.com/nickKyr/tokstress/releases/latest/download/tokstress-macos-arm64
curl -LO https://github.com/nickKyr/tokstress/releases/latest/download/tokstress-macos-arm64.sha256
shasum -a 256 -c tokstress-macos-arm64.sha256
chmod +x tokstress-macos-arm64
./tokstress-macos-arm64 --help
```

If you downloaded it with a browser, remove the quarantine flag first:

```bash
xattr -d com.apple.quarantine tokstress-macos-arm64
```

## Example output

```
tokstress: http://localhost:8080/v1 model=qwen2.5-0.5b-instruct seed=6819227862582658 (random) api_key=(none)
tokstress: prompts are sized at ~4 characters per token; the summary's "input mean" is the server's count
[  60.0s /   60.0s] drain  2.4s / 30.0s started=192    completed=192    errors=0    tokens=15291

=== tokstress summary ===
requests: 192 measured, 192 succeeded, 0 truncated, 0 errors (0.00% error rate)
throughput: 3.20 req/s, 254.8 tok/s (attempted: 3.20 req/s)
tokens/request: input mean=138.1, output mean=79.6 (max_tokens mean=128.0)
cached prompt tokens: mean=23.5, 17.0% of input
finish: 68 hit length limit, 124 stopped early
goodput: 2.60%
latency:
  ttft            mean= 1352.00ms  p50= 1355.81ms  p90= 1865.42ms  p99= 2027.95ms  max= 2107.64ms  (n=192)
  tpot            mean=   15.23ms  p50=   15.35ms  p90=   17.45ms  p99=   19.78ms  max=   23.27ms  (n=192)
  itl             mean=   15.25ms  p50=   12.68ms  p90=   14.46ms  p99=   85.46ms  max=  150.47ms  (n=14975)
  e2e             mean= 2551.72ms  p50= 2520.78ms  p90= 3625.98ms  p99= 3972.01ms  max= 4032.82ms  (n=192)
  schedule_delay  mean=    0.01ms  p50=    0.01ms  p90=    0.01ms  p99=    0.02ms  max=    0.09ms  (n=192)
report: results/readme-example/report.html
```

*The Quick start command (tokstress 0.5.2 from PyPI) against llama.cpp b12926 (`llama-server --parallel 4`) serving
Qwen2.5-0.5B-Instruct Q4_K_M on an Apple M2 with 16 GB.*

Plus, in `--output-dir` (default `results/`):

| file | contents |
|---|---|
| `summary.json` | the same numbers as the stdout table, as JSON; `schema_version` (currently 8) changes whenever the layout does. `successful_requests_per_s` counts successful requests, `attempted_requests_per_s` all measured ones, `timed_out` those that hit a time limit, `seed` the seed the run used (`seed_random` if it was drawn), `prompts_seen_before` whether the cache warning below was printed, `tokstress_version` and `platform` (`macOS arm64`, `Linux x86_64`, ...) the tokstress that ran it and where, `measured_s` the time the rates are over (the duration, or less if the run aborted), `connection_wait` and its two parts `pool_wait` and `connect_turn_wait` (see **connection_wait** below; `connection_waits` counts the requests that waited at all), `extra_body` the `--extra-body` object (`null` without), `redirect_location` where a redirect (3xx) sent the requests (`null` without; control characters replaced, at most 200 characters), `itl_bins` the ITL histogram as `[lo_ms, hi_ms, count]` bins (log-spaced, at most 200), `prepare_waits` the waits for requests that were not prepared in time (`count`, `total_ms` and `longest_ms` over all workers, and `worst_worker_blocked_share`, 0-1; see [request preparation](#how-to-read-the-metrics)) |
| `raw.jsonl` | one JSON object per request (including warm-up/truncated ones, flagged - not omitted), with `max_output_tokens`, `finish_reason`, `retries`, `prompt_hash` (16 hex digits, the same for the same messages, in any run), `t_ms` and `end_ms` (when the request was scheduled and when it completed, in ms from the start of the measurement window: negative during warm-up; `end_ms` also for failed requests, and missing for truncated ones) and, if reported, `cached_prompt_tokens` |
| `report.csv` | the same per-request data as `raw.jsonl`, for spreadsheets; new columns are added at the end, so the existing ones keep their positions |
| `config.toml` | the run's settings as a config file, with the seed it used and never the API key: `tokstress --config results/config.toml` repeats the run (see [Config files](#config-files)) |
| `report.html` | the results as one page to open in a browser (see [HTML report](#html-report)); `--no-html` skips it |

## HTML report

Every run also writes `report.html` to `--output-dir`: the results as one self-contained page, with
charts over time and distributions, that works offline and can be attached to a ticket or mailed.
This is the top of the page for a 60-second run against llama.cpp at concurrency 8:

![The top of a tokstress report: the run's settings, a note that 94.7% of requests missed the TTFT SLO, the headline numbers and the TTFT and end-to-end latency over time](https://raw.githubusercontent.com/nickKyr/tokstress/main/docs/examples/images/html_report.png)

From top to bottom, the page shows:

- **Header:** the server, model, backend, load, duration and warm-up, seed, and which tokstress
  ran it and on what platform.
- **Verdict:** the warnings and notes the terminal summary prints (client saturated and why, timed
  out requests, an aborted run, ...), or "No client or data-quality warnings."
- **Headline numbers:** successful req/s, output tok/s, TTFT p50 and p99, TPOT p50, goodput, error
  rate and cached prompt share.
- **Over time:** TTFT, E2E and TPOT percentiles, throughput, requests in flight and errors by kind,
  in time buckets the caption names (5 s above; longer runs get coarser ones). Latencies are bucketed
  by when the request was scheduled, throughput and errors by when it completed; warm-up and drain
  are shaded.
- **Distributions:** TTFT, TPOT, E2E and ITL histograms on log-spaced bins, with p50, p90 and p99
  marked.
- **Errors and outcomes:** counts by error kind and HTTP status, finish reasons, truncated and timed
  out requests.
- **Client health:** schedule delay, connection wait (and its parts, see
  [connection_wait](#how-to-read-the-metrics)), waits to connect and for request preparation, each
  with what it means and whether it is fine.
- **Settings:** the run's `config.toml`, with a copy button.

Every chart has hover tooltips and a **Show as table** button with the same numbers. The page
follows the system's light or dark mode, fits a phone and prints. Its numbers come from the same
files as the summary, so they match the terminal output and `summary.json`.

A sweep writes a page of its own to `--output-dir`, with the conclusion (the knee, or why there is
none), a table of the levels and charts of throughput, TTFT and goodput per level with the knee
marked, and links to each level's page, which links back. It is rewritten after every level, so an
interrupted sweep still has one.

The page needs no network and loads nothing: the data and code are inside it, and its Content
Security Policy forbids any request, so it is safe to open a page someone sent you. It holds
aggregates only (time buckets and histogram bins, not one row per request), so it stays small:
about 65 KB for the minute's run above, and under 1.5 MB for an hour at 1,000 req/s.

`--no-html` skips the page. Writing it never changes a run's outcome: if it cannot be written,
tokstress prints a warning, and the exit code and the other files are the same.

**Pages for results you already have.** `tokstress report <dir>` builds the pages again from the
files in a run's or a sweep's `--output-dir`:

```bash
tokstress report results/               # writes results/report.html
tokstress report sweep-results/         # the sweep's page and one per level
```

It reads `summary.json`, `raw.jsonl` and `config.toml`, so it also works on results from older
versions: without `t_ms` in `raw.jsonl` (before 0.5.0), the page has everything but the charts over
time; without `raw.jsonl`, only what `summary.json` holds. A page rebuilt from a current run's files
is the one the run wrote, apart from its generation time. The exit code is 0 when the pages are
written, 1 if the directory cannot be read (a `summary.json` from a newer tokstress is a clear
error, and then no page is written) and 2 for a usage error.

## CLI reference

```
tokstress --url <url> --model <name> [options]
tokstress report <results-dir>    build report.html again from a run's or a sweep's --output-dir
                                  (see "HTML report")

connection:
  --url URL                       endpoint base (default http://localhost:8000/v1); an IPv6
                                  address in brackets: http://[::1]:8000/v1
  --model NAME                    model name sent in each request (required)
  --backend KIND                  openai_chat (default) | openai_completions
  --extra-body JSON               JSON object whose fields are added to every request body (see
                                  "Extra request fields"); must not set model, messages, prompt,
                                  stream, stream_options or max_tokens
  --dump-stream DIR               write each response's raw bytes to DIR/<seq>.http (see "Diagnosing
                                  a server")
  --config FILE                   TOML file of settings, keys named as the flags; flags given on the
                                  command line win over it (see "Config files")
  --write-config FILE             write the settings (flags, --config file, defaults) to FILE as a
                                  config file, and exit without running

load:
  --mode MODE                     closed_loop (default) | poisson | constant_rate
  --concurrency N                 closed-loop: requests kept in flight (default 32)
  --rate R                        poisson/constant-rate: target requests/second
  --duration DUR                  measurement duration, e.g. 30s (default 30s)
  --warmup DUR                    warm-up duration, excluded from stats (default 0s)
  --precise-timers                open loop: poll for the last 2 ms before each send (more CPU;
                                  default off)
  --workers N                     worker threads (default: min(hardware_concurrency, 8))
  --max-connections N             open connections over all workers (0 = unlimited, the default);
                                  requests beyond it queue, still timed from their planned send.
                                  Split evenly: use a multiple of --workers
  --connect-concurrency N         connects running at once over all workers (default max(8,
                                  workers); at least 1 per worker)
  --max-idle DUR                  close connections idle for longer instead of reusing them (default
                                  3s, 0 = no limit)
  --pin-threads                   pin each worker to a CPU (Linux; warning and no effect elsewhere)
  --seed N                        PRNG seed (default: random per run, printed at startup); the same
                                  seed sends the same prompts

sweep (see "Sweep mode"):
  --sweep LEVELS                  one run per load level, low to high, stopping at the knee: the
                                  level is --concurrency in closed loop, --rate in open loop. A list
                                  (1,4,16) or a range: 1:1024:x2 doubles, 2:10:+2 adds, up to at
                                  most the end (1:1000:x2 stops at 512)
  --sweep-min-goodput X           with --slo-*: a level passes if goodput >= X (default 0.9)
  --sweep-plateau X               without: a level passes if it raises output tok/s by >= X over the
                                  previous one (default 0.05; 0 = off, every level runs, no knee)

workload:
  --workload KIND                 synthetic (default) | jsonl
  --dataset PATH                  JSONL file (ShareGPT-style or {"messages": [...]})
  --input-dist / --output-dist    fixed (default) | uniform | normal
  --input-mean / --output-mean    token length mean (default 128 / 128); input is approximate
  --input-spread / --output-spread
                                  uniform: half-width; normal: stddev
  --input-min / --input-max       bounds (also -output-, default 1 / 4096); a max not given is
                                  raised to fit the mean and spread
  --prefix-groups N               shared-prefix groups (0 = disabled)
  --prefix-tokens N               shared system-prompt length, approximate (default 512)

SLOs and reporting:
  --slo-ttft / --slo-tpot / --slo-e2e DUR
                                  goodput thresholds, e.g. --slo-ttft 500ms
  --tokens-from MODE              usage (default, falls back) | usage_strict
  --output-dir DIR                where summary.json/raw.jsonl/report.csv/config.toml/report.html go
  --no-html                       do not write report.html (see "HTML report")
  --no-progress                   disable the live progress line ([elapsed / warmup+duration], plus
                                  "drain t / timeout" only while draining)

timeouts and failure handling (for all of these durations, 0 = no limit; a run whose requests never
finish then never ends if --drain-timeout is 0, too):
  --abort-after DUR               abort if no token and no success arrived for this long and at
                                  least 3 requests failed since then (default 10s); partial results
                                  are kept, exit code 1 (see "Exit codes")
  --no-prewarm                    do not open connections up front; also skips the startup check
                                  that fails the run if no connection can be opened
  --connect-timeout DUR           DNS lookup at startup; each TCP connect and TLS handshake, with
                                  the wait for a turn (default 10s)
  --first-byte-timeout DUR        until the first response byte, i.e. the headers (default 30s)
  --ttft-timeout DUR              until the first content token; same definition and clock as the
                                  TTFT metric, so queueing and connecting count (default 30s)
  --request-timeout DUR           until the response is complete, from sending it (default 600s)
  --drain-timeout DUR             wait for in-flight requests after the planned end, in every mode;
                                  the rest is reported as truncated (default 30s)

  -h, --help                      --version
```

At startup tokstress warns if the longest output of the workload, at a conservative 10 tokens/s, would
exceed `--request-timeout`.

The API key is **never** a flag: set `$TOKSTRESS_API_KEY` (preferred) or `$OPENAI_API_KEY`; it is
redacted in every log line.

With an `https://` URL, the server's certificate must chain to a CA the system trusts and be for the
host in the URL (one of its DNS names, or its IP address for an IP URL); otherwise every connection
fails as `connect_failed`. Self-signed certificates are not accepted: use `http://` for a local
server.

### Config files

`--config FILE` reads settings from a [TOML](https://toml.io)-style file. Its keys are the long flag
names without the dashes (`concurrency = 64`, `slo-ttft = "500ms"`), so any setting in
`tokstress --help` can go in the file. The on/off flags are written as their setting: `--no-progress` on the
command line is `progress = false` in a file, `--no-prewarm` is `prewarm = false`. Each setting
comes from its flag if given, else from the file, else from the default, wherever `--config` is on
the command line:

```bash
tokstress --config tokstress.toml --rate 40     # the file, but 40 requests/second
```

A full file, with every setting:

```toml
# tokstress.toml: run with `tokstress --config tokstress.toml`. Every key is a long flag name
# without the dashes; a key left out keeps its default. Values below are the defaults, except
# url, model, extra-body, mode, rate, duration, warmup and the SLOs.

# Server
url = "http://localhost:8080/v1"
model = "qwen3-8b"
backend = "openai_chat"            # or "openai_completions"
extra-body = '{"chat_template_kwargs": {"enable_thinking": false}}'   # a JSON object, as a string
dump-stream = ""                   # a directory, to save raw responses; "" = off

# Load
mode = "poisson"                   # "closed_loop", "poisson" or "constant_rate"
concurrency = 32                   # closed_loop only
rate = 20                          # requests/second, poisson and constant_rate only
duration = "60s"                   # durations: "500ms", "30s", "2m", "1h"; a bare number is seconds
warmup = "10s"
precise-timers = false
workers = 0                        # 0 = min(hardware_concurrency, 8)
max-connections = 0                # 0 = unlimited
# connect-concurrency = 16         # default max(8, workers)
max-idle = "3s"
pin-threads = false
# seed = 42                        # default: random per run

# Sweep (see "Sweep mode"); "" = a single run
sweep = ""                         # e.g. "1:1024:x2" or "1,4,16,64"
sweep-min-goodput = 0.9
sweep-plateau = 0.05

# Workload
workload = "synthetic"             # or "jsonl"
dataset = ""                       # the JSONL file, for workload = "jsonl"
input-dist = "fixed"               # "fixed", "uniform" or "normal"
input-mean = 128
input-spread = 0
input-min = 1
# input-max = 4096                 # leave out: raised to fit input-mean/spread; set: a hard cap
output-dist = "fixed"
output-mean = 128
output-spread = 0
output-min = 1
# output-max = 4096                # the same for outputs (max_tokens)
prefix-groups = 0
prefix-tokens = 512

# SLOs and output
slo-ttft = "500ms"                 # leave out for no threshold
slo-tpot = "50ms"
# slo-e2e = "10s"
tokens-from = "usage"              # or "usage_strict"
output-dir = "results"
progress = true
html = true                        # false = no report.html, like --no-html

# Timeouts and failure handling (0 = no limit)
abort-after = "10s"
prewarm = true
connect-timeout = "10s"
first-byte-timeout = "30s"
ttft-timeout = "30s"
request-timeout = "600s"
drain-timeout = "30s"
```

Strings, durations and choices are quoted; numbers and `true`/`false` are not. `extra-body` is a JSON
object written as a string: single quotes (a TOML literal string) keep the JSON as typed. The file
is flat: tables such as `[slo]` are rejected, and so is an unknown key (`pin_threads` gets a hint
to use `pin-threads`). The API key is rejected too: it comes from the environment only.

The file is read by [CLI11](https://github.com/CLIUtils/CLI11)'s config reader, which understands the
TOML used here (`key = value`, comments, quoted strings, numbers, booleans) but is not a strict TOML
parser: it may accept a malformed value as a string instead of reporting it, for `--url` and the other
validated settings an invalid configuration, for the rest the setting's own error. Keep to the forms
in the example above.

`--write-config FILE` writes the settings this command line would run with, from the flags, the
`--config` file and the defaults, as a config file with every setting and its description, and exits
without running. A setting with no value (no SLO, a random seed) is written as `""`, and
`input-max`/`output-max` are written commented out unless you gave them, so that raising a mean in
the file raises its max too. It is a good way to start a file. Every run also writes its settings to
`config.toml` in `--output-dir`, with the seed it used and every value as the run used it, the
maxima included, so a run can be repeated from its results:

```bash
tokstress --url http://localhost:8080/v1 --model qwen3-8b --mode poisson --rate 20 \
    --write-config tokstress.toml
tokstress --config tokstress.toml       # the same run
```

### Exit codes

| code | meaning |
|---|---|
| 0 | the run finished (some requests may have failed: see the summary), or `--help`, `--version`, `--write-config`. A sweep that found the knee, stopped past it (even if the server then failed or stopped responding), or passed every level |
| 1 | the run failed: aborted by `--abort-after`, no connection could be opened at startup, the host could not be resolved, every request failed, or an output file other than `report.html` could not be written (that one only warns), including the file `--write-config` writes. A sweep fails if a level could not start, or if no level passed (the first one already missed the SLO, failed, was aborted or saturated the client) |
| 2 | nothing ran: a bad flag or value, a bad config file, or an invalid configuration (e.g. no `--model`) |

## How to read the metrics

| metric | definition |
|---|---|
| **TTFT** | time to first *content* token - non-empty `content`/`text` or reasoning (`reasoning_content`/`reasoning`, which `completion_tokens` also counts); role-only and empty deltas don't count - measured from the request's **scheduled** time (open loop) or send time (closed loop) - not from when the socket connected |
| **TPOT** | mean time per output token after the first: `(completion - first_token) / (output_tokens - 1)` |
| **ITL** | inter-token latency: every individual gap between consecutive content tokens, as defined for TTFT (more samples than TTFT/TPOT/E2E - one per token, not one per request) |
| **E2E** | total time from scheduled/sent to the final `[DONE]` |
| **connection_wait** | time a request queued for a free connection under `--max-connections`, or for its turn to connect; part of its TTFT and E2E, since both run from the planned send time. For each request it is the sum of two parts, both in `summary.json`: `pool_wait` (waiting for one of the `--max-connections`) and `connect_turn_wait` (waiting for a turn to connect, `--connect-concurrency`). Their percentiles do not add up: the p50 of a sum is not the sum of the p50s. Percentiles are over all measured requests, so they are 0 when most requests did not wait; the row appears only if any request waited. Because the TTFT limits run from the planned time too, an overloaded queue fails requests as `connection_wait_timeout`, or as `ttft_timeout` if a connection came free too late: check this row before blaming the server |
| **schedule_delay** | `sent - scheduled - connection_wait`; always ~0 in closed loop. In open loop, this is the client-health signal: if its p50 is above ~1ms, the client itself is saturated and the run's other numbers are no longer trustworthy - tokstress prints a *client saturated* warning (also if the p50 wait for a turn to connect is above 1 ms; waiting for one of the `--max-connections` you set is only a note); rerun with more `--workers`, a lower `--rate` or fewer other processes on the machine, or on macOS `--precise-timers` (see [Timer precision](#timer-precision)) |
| **request preparation** | `prepare_waits` in `summary.json`. Each worker has its requests prepared ahead of time; if the next one is not ready, the worker waits for it and cannot read the tokens of its other streams meanwhile. `count` is how many measured requests were waited for (warm-up excluded), `total_ms` and `longest_ms` how long, over all workers, and `worst_worker_blocked_share` the share of the measured time the most affected worker spent waiting. Above 0.01 (1%) tokstress prints a *client saturated* warning that names this cause: rerun with more `--workers` or shorter prompts. If other causes apply too, one warning names them all and lists each remedy once. Expect it only with very long prompts (around 100k tokens) on few workers |
| **req/s, tok/s** | **successful** requests and their tokens over the measurement window (warm-up excluded); `attempted` counts every measured request; `tok/s` is marked "(est.)" if any request fell back to counting SSE delta events because the server never sent `usage` |
| **tokens/request** | means over succeeded requests: prompt tokens (from `usage`; `n/a` if the server never sent it), output tokens, and the `max_tokens` cap requested. An output mean well below the cap means the model is stopping early, which changes how TPOT and tok/s should be read |
| **cached prompt tokens** | mean over succeeded requests, and share of their input, that the server answered from its prompt (prefix) cache: `usage.prompt_tokens_details.cached_tokens`, or llama.cpp's `timings.cache_n`. `n/a` if the server reports neither (vLLM needs `--enable-prompt-tokens-details`). Cached tokens cost almost no prefill, so a high share means a TTFT that uncached prompts would not get (how much faster depends on the server: see the [hosted-API example](https://github.com/nickKyr/tokstress/blob/main/docs/examples/hosted-api-2026-12-15.md); see also [Prompts and the prompt cache](#prompts-and-the-prompt-cache)) |
| **finish** | succeeded requests by why they ended: *hit length limit* (`finish_reason: length`) vs *stopped early* (`stop`: EOS or a stop sequence). When the server sends no `finish_reason`, it is inferred from `usage` counts (`output >= max_tokens` is length); `other`/`unknown` are shown only when non-zero |
| **goodput** | share of *measured* requests that both succeeded and met every configured `--slo-*` threshold; `n/a (no SLOs set)` without any `--slo-*` flag (`null` in `summary.json`) |
| **error rate** | share of measured requests that errored, broken down by kind: `connect_refused` and `connect_reset` (see [Connecting and reconnecting](#connecting-and-reconnecting)), `connect_failed` (other connect errors: DNS, unreachable, TLS), `connect_timeout`, `connection_wait_timeout` (never sent: a deadline passed while it was still queueing for a connection or connecting; the other timeouts are only for requests that were sent), `first_byte_timeout` (no response byte within `--first-byte-timeout`), `ttft_timeout` (no first content token within `--ttft-timeout`), `request_timeout` (tokstress gave up: response not complete within `--request-timeout`, measured over the whole request), `http_error` (with counts per status code; also a redirect, 3xx, which tokstress does not follow: a run that fails on them says where the server redirected to, and which `--url` to use when the target is the same endpoint), `no_response` (closed before any response byte), `mid_stream_disconnect` (the *server* closed after at least one byte), `empty_response` (a complete 200 response without a single content token: the server sent nothing, answered with one JSON object although asked to stream, or used a format tokstress does not recognize; see [Diagnosing a server](#diagnosing-a-server)), `incomplete_stream` (tokens, then a clean end without `[DONE]`, a `finish_reason` or usage), `unsupported_encoding` (a compressed response although tokstress asks for `Accept-Encoding: identity`), `malformed_response`, `missing_usage`, `cancelled`. Failed requests contribute no TTFT/TPOT/ITL/E2E samples; a latency row with no samples prints `n/a` (`null` in `summary.json`) |
| **timed out** | `N requests (X%) timed out and are excluded from the latencies above` appears when requests hit any time limit (all `*_timeout` kinds). TTFT, TPOT, ITL and E2E only cover requests that succeeded, and timeouts remove precisely the slowest ones (survivorship bias): the percentiles then look better than what users got, and cannot exceed the limit. Judge such a run by its timeout share and goodput, or raise the limits. Truncated requests (still running when the drain ended) are missing in the same way. `schedule_delay` and `connection_wait` do include failed requests |
| **retries** | requests resent because a reused keep-alive connection failed before any response byte arrived (usually closed by the server while idle). At most once per request; never after a response byte, a timeout, or on a fresh connection. TTFT and E2E run from the original planned send, not from the retry, so the delay is included. Shown only when non-zero |

All percentiles are mean/p50/p90/p99/max, backed by an HdrHistogram-style histogram (3
significant figures, 1ns-5min range), so reported
values are within ~0.1% of the true percentile. Exact per-request values are always available in
`raw.jsonl`.

**Token counting**: `stream_options.include_usage` is always requested. If the server honors it,
prompt/output token counts come from `usage` and are exact. If it doesn't, output tokens fall
back to counting content-delta events (flagged `tokens_estimated` per request and "(est.)" in
`tok/s`); `--tokens-from=usage_strict` turns a missing `usage` into a classified error
(`missing_usage`) instead of a silent estimate.

## Load modes

| mode | flag | behavior | when to use |
|---|---|---|---|
| **Closed loop** | `--mode closed_loop` (default) + `--concurrency N` | keeps N requests in flight; sends a replacement the instant one finishes | simple capacity testing; matches how most load tools default to working |
| **Poisson** | `--mode poisson` + `--rate R` | schedules arrivals as an open-loop Poisson process at rate R, sent regardless of how the server is doing | realistic multi-user traffic; like constant rate, it avoids coordinated omission - a stalled server shows up as latency, not as "fewer requests sent" |
| **Constant rate** | `--mode constant_rate` + `--rate R` | open-loop, request `i` at `start + i/R` across all workers, deterministic | reproducible load for regression tests |

Closed-loop testers (the common case for "benchmark" tools) hide queueing delay: if the server
falls behind, a closed-loop client simply slows down and never notices. The two open-loop modes
send on a fixed schedule no matter what the server does, so a degrading server shows up as rising
latency and dropping goodput - which is the whole point of the `schedule_delay` metric above.

### Timer precision

Open-loop latency is measured from the **planned** send time, so a late send counts toward TTFT and
E2E and shows up in `schedule_delay`. Operating-system timers are not exact: on macOS a sleeping
thread wakes about 1 ms late, which alone puts `schedule_delay` p50 at ~1 ms and adds as much to
TTFT, with no load at all. `--precise-timers` polls for the last 2 ms before each planned send
instead. It is useful on macOS, where plain timers wake ~1 ms late, and rarely helps on Linux, where
they are already punctual and the polling thread can even send a little later when it competes
for CPU with other processes; tokstress suggests it only on macOS. It is off by default because polling costs CPU: little at low rates, up to one core per
worker when a worker's sends are less than ~2 ms apart (on macOS, where an empty poll mostly waits
in the kernel, about 0.2 core per worker). Keep `--workers` below the number of free
cores when using it, and compare only runs that use the same setting (`precise_timers` in
`summary.json`). It does not affect closed-loop runs.

### When a run aborts

With the default `--abort-after 10s`, a run stops when no token and no successful request has arrived
for 10 s **and** at least 3 requests have failed since the last one (or since the start). The rule is
the same in all modes and is checked whenever a request fails:

- A dead server aborts the run after about 10 s, or at its third failure if that is later: at
  0.1 req/s, after 20-30 s (a constant-rate run sends its first request at 0 s).
- An outage shorter than that never aborts, however many requests it hits.
- Received tokens count as signs of life, so long generations never abort, even if every other
  request fails. The reverse also holds: a server that streams tokens but never completes a request
  is not aborted.
- If the server needs longer than 10 s to produce *any* token, 3 quick failures are enough to abort at
  the next one; raise `--abort-after` above the expected prefill time.
- Poisson and constant-rate runs keep their schedule until then, without backing off; closed-loop
  slots back off after every failure (below). Warm-up requests count; failures while
  draining, after the planned end, do not.

### Backoff after failures

In closed loop, a slot whose request failed **for any reason** (timeout, HTTP error, failed connect,
broken stream) pauses before its next one: 50 ms, doubling to 500 ms, back to 50 ms after a success.
Otherwise a server that rejects requests instantly would be hit thousands of times per second. A
`Retry-After` on a 429 or 503 (seconds or HTTP date) makes that slot wait at least that long, at most
to the end of the run. While slots pause, fewer than `--concurrency` requests are in flight, so
compare throughput only between runs without errors. The open-loop modes never back off and ignore
`Retry-After`: that would change the arrival schedule.

### Prompts and the prompt cache

Synthetic prompts are random words from the first word on, so no request can be answered from another
one's cached prompt; with `--prefix-groups`, each group's shared system prompt is followed by
such a unique part. Two exceptions, both visible as *cached prompt tokens*:

- The same `--seed` sends the same prompts again, and the server may still have them cached: llama.cpp
  keeps old prompts well beyond its slots. That is why the seed is random per run unless you give
  `--seed`; the startup line and `summary.json` show the seed a run used, so you can repeat it.
  Random seeds are below 2^53, so `config.toml` stays valid TOML and JSON readers that use doubles
  (JavaScript, jq) keep them exact; `--seed` accepts any 64-bit number, with a warning from 2^53 on.
- `--workload jsonl` repeats its rows when the run needs more requests than there are.

A few cached tokens remain normal: the chat template's beginning is the same for every request
(about 40 % of a 57-token prompt, less for longer ones). Without `--prefix-groups`, a run in which the
server had 80 % or more of the prompt tokens cached ends with a warning: the server had most likely
seen the prompts before, and TTFT is optimistic. With very short prompts (under ~30 tokens) the chat
template alone can trigger it.

**A/B comparisons** (two builds, two server settings): use the same `--seed` for both runs, so both
send the same prompts, and restart the server (or clear its prompt cache) before each run. Otherwise
the second run is served from the cache the first one filled. `prompt_hash` in `raw.jsonl` shows
which prompts two runs had in common.

`--input-mean`, `--input-spread`, `--input-min`/`--input-max` and `--prefix-tokens` are approximate. There is no tokenizer, prompts are sized at 4
characters per token, and the server adds its chat template; `input mean` in the summary is the real size.
With `--prefix-groups`, a prompt is the `--prefix-tokens` shared prefix plus the input length, and
`--input-max` limits only the input part.
Prompts and request bodies are built ahead of time, off the timed path, so their length does not
add to `schedule_delay`, unless very long prompts are sent faster than they can be built: tokstress
then says so (*request preparation* under [the metrics](#how-to-read-the-metrics)).

Lengths are capped at 16,777,216 tokens (2^24): a mean, its upper end (mean + spread, or mean +
3 x spread for `normal`), a min or max, or `--prefix-tokens` above it is a usage error (exit code
2). Before connecting, tokstress also estimates the memory its prompts need: the prompts kept
ready, the one being built, and those in flight. Above half of the machine's memory (or a
container's memory limit) it stops with a usage error that names the flags to lower; above a tenth
it warns. In open loop, the requests in flight are only an estimate (`--rate` x the request
timeout, counted as at most 60 s), so they can make it warn but not stop. During the run, the
prompts of the requests in flight are counted: if a server falls behind `--rate` and they pass
the same line (half of memory, less what the run holds anyway), the run is aborted like
`--abort-after`. Its partial results are kept, and it exits with 1. With `--dataset`, a file
larger than half of memory is refused before it is loaded, and the estimate uses its longest
prompt. The check counts prompts only. Per-request records and response buffers are not counted,
and the other half of memory is the margin that covers them.

### Connecting and reconnecting

At most `--connect-concurrency` connects (default 8 or the number of workers, whichever is larger; always at least one
per worker) run at once, before and
during the run;
others wait their turn. The wait is part of TTFT and E2E, shows up as `connection_wait`, and counts
toward `--connect-timeout`. Connections are reused, so this only matters when many are opened:

- A server that closes the connection after every response can be sent at most about 8 requests per
  round trip (fewer with TLS): roughly 160/s at 50 ms. `connection_wait` and the *client saturated*
  warning show it; raise `--connect-concurrency`.
- When a server drops many connections at once, part of the reconnecting requests may still be rejected: a connect completes before the server accepts it, so its accept queue can fill up
  (128 entries on macOS) however few connects run at once. Pre-warm retries rejected connects, a run
  reports them.

The host name is resolved once at startup, and all connections use that result, so DNS is never part
of a measured request. After 3 connect failures in a row tokstress looks it up again in the
background, at most once per second. A host that cannot be resolved fails the run at startup.

Connections idle for more than `--max-idle` (default 3 s) are closed instead of reused. Many servers
close idle ones themselves (llama.cpp and vLLM: 5 s), which a client notices only when it
next uses one, and has to resend the request (**retries**). The request opens a new connection
instead; the connect, and the TLS handshake, are part of its TTFT. If your server keeps idle
connections longer, raise `--max-idle` (0 = no limit). A connection's idle time counts from its last
response, for pre-warmed ones from the start of the run.

What a rejected connect means depends on the error:

| Error | Meaning |
|---|---|
| `connect_refused` | nothing listens on the port: the server is down, restarting, or the URL is wrong. Some firewalls also answer this way |
| `connect_reset` | the server's accept queue is full (observed on macOS): connections arrive faster than it accepts them. Raise its listen backlog or lower `--connect-concurrency` |
| `connect_timeout` | no answer within `--connect-timeout`. **Untested:** on Linux a full accept queue should look like this, or like slow connects, because the kernel by default drops new connections instead of rejecting them |

### Extra request fields

`--extra-body` adds server-specific fields to every request body, for example to turn off a model's
thinking mode on llama.cpp or vLLM:

```bash
tokstress --url http://localhost:8080/v1 --model any \
    --extra-body '{"chat_template_kwargs":{"enable_thinking":false}}'
```

The value must be a JSON object; it is checked at startup, before anything is sent, and an invalid
one (not JSON, not an object, or setting a field tokstress sets itself) stops tokstress with exit
code 2, like any other invalid setting. Its top-level fields are added to the body tokstress builds.
The fields tokstress sets itself (`model`, `messages` or `prompt`, `stream`, `stream_options`,
`max_tokens`) are rejected rather than overridden, because changing them would break streaming, the
workload's lengths or token counting: use `--model`, the workload options and `--tokens-from`
instead. The startup line prints the fields that are sent, and `summary.json` repeats them as
`extra_body` (`null` without). In a config file, `extra-body` is the same JSON object as a string:

```toml
extra-body = '{"chat_template_kwargs": {"enable_thinking": false}}'
```

The fields are added when requests are prepared, off the timed path, so they cost no latency.

### Diagnosing a server

A response counts as a success only if it contains at least one content token and says it is
complete: `[DONE]`, a `finish_reason` or usage, any one of them. If requests fail as
`empty_response` or `incomplete_stream` although the server looks healthy, look at what it sent:

```bash
tokstress --url https://router.example/v1 --model m --concurrency 1 --duration 30s \
    --dump-stream dumps/
```

Each request's response is written as received, status line, headers and body with any chunk framing,
to `dumps/<seq>.http` (`000042.http`), where `seq` is the one in `raw.jsonl`. The files are written on
a separate thread, so the measurement is not slowed down, but they take disk space: use it for short
runs. Requests still in flight when the drain ends are not written.

## Sweep mode: finding the knee

How much load can the server take? `--sweep` answers it in one command: it runs one complete,
ordinary run per load level, from low to high, and stops at the **knee**, the highest level the
server still handles well:

```bash
tokstress --url http://localhost:8000/v1 --model m --sweep 1:1024:x2 \
    --slo-ttft 500ms --slo-tpot 50ms --duration 60s --warmup 10s
```

The level is `--concurrency` in closed loop and `--rate` in open loop (`--mode poisson` or
`constant_rate`). Give the levels as a list (`--sweep 1,4,16,64`) or as a range: `1:1024:x2` doubles
from 1 to 1024, `2:20:+2` adds 2 from 2 to 20. A range never goes above its end, and the end is a
level only if the steps reach it exactly: `1:1000:x2` stops at 512, without adding 1000. In closed
loop, range values are rounded to whole numbers (`1:10:x1.5` is 1, 2, 3, 5, 8). At most 100 levels.

**Use a wide doubling range.** The sweep stops at the first level that misses the criterion, so
levels above the knee never run: `1:1024:x2` costs no more than `1:64:x2` against a server whose knee
is at 32, and does not stop short against a faster one.

A level **passes**:

- with `--slo-*` set: if its goodput is at least `--sweep-min-goodput` (default 0.9, i.e. 90% of
  requests met every SLO). The knee is the last level that passed;
- without SLOs: if it raised output tok/s by at least `--sweep-plateau` (default 5%) over the
  previous level. The **throughput knee** is the last level that still added throughput: past it,
  more load only adds queueing. Set SLOs to judge the knee by what users wait for instead;
  `--sweep-plateau 0` runs every level and reports no knee. In closed loop, throughput can keep
  rising slightly past the server's slot count, because queued requests keep the slots busy while
  tokstress sends the next request, so on very short requests `--sweep-plateau` may need raising.

The sweep also stops when a level fails outright: every request failed, the run was aborted
(`--abort-after`: the server stopped responding), the client was saturated (tokstress fell behind,
so higher levels would measure tokstress; the conclusion names the cause and what to do: for late sends
add `--workers` or sweep lower levels, or on macOS try `--precise-timers` in open loop, see
[Timer precision](#timer-precision); for request preparation add `--workers` or use shorter prompts), or the level could not start. A server that fails under
overload after a level passed is past its knee: that level is reported as the knee.

Against the mock server with `--max-parallel 4` (4 requests generate at once, the rest queue, so
TTFT jumps once the load exceeds 4) and `--slo-ttft 80ms`:

```
sweep [1/11] concurrency 1: 5.00 req/s, 80.0 tok/s, TTFT p99 51.9ms, TPOT p50 10.4ms, goodput 100.0% -> passed
sweep [2/11] concurrency 2: 10.00 req/s, 160.0 tok/s, TTFT p99 51.9ms, TPOT p50 10.5ms, goodput 100.0% -> passed
sweep [3/11] concurrency 4: 20.00 req/s, 320.0 tok/s, TTFT p99 52.0ms, TPOT p50 10.5ms, goodput 100.0% -> passed
sweep [4/11] concurrency 8: 20.00 req/s, 320.0 tok/s, TTFT p99 257.7ms, TPOT p50 10.3ms, goodput 0.0% -> goodput < 90%

=== tokstress sweep: concurrency ===
criterion: goodput >= 90% against the SLOs
  concurrency    req/s     tok/s  TTFT p50  TTFT p99  TPOT p50   ITL p99   E2E p50  errors  goodput  result
            1     5.00      80.0    51.2ms    51.9ms    10.4ms    10.6ms   207.5ms    0.0%   100.0%  passed
            2    10.00     160.0    51.2ms    51.9ms    10.5ms    10.7ms   208.1ms    0.0%   100.0%  passed
            4    20.00     320.0    51.2ms    52.0ms    10.5ms    11.0ms   208.3ms    0.0%   100.0%  passed  <- knee  <- peak tok/s
            8    20.00     320.0   256.2ms   257.7ms    10.3ms    10.9ms   411.0ms    0.0%     0.0%  goodput < 90%
  not run: 16, 32, 64, 128, 256, 512, 1024
stopped: below_goodput
knee: concurrency 4 (goodput 100.0% >= 90%)
the limit is between 4 and 8: a sweep measures only the listed levels; sweep that range with a finer list to narrow it down
peak throughput: concurrency 4 (320.0 tok/s)
```

Against a real server, llama.cpp on a Mac
finds the knee at concurrency 4, the server's 4 slots, with and without SLOs, and narrows it down
with a second, finer sweep. `tools/plot_sweep.py` charts any sweep from its `sweep.json`.

**The knee is always one of the levels you listed.** The real limit lies somewhere between the knee
and the next level, which missed the criterion; to narrow it down, sweep that range with a finer
list (`--sweep 4,5,6,7,8`). If every level passes, there is no knee to report: the output says *no
knee found: every level met the SLO (highest tested: N); rerun with higher levels*.

Every level is a complete run with its own pre-warm, `--warmup` and drain; everything except the
level stays fixed (workers, workload, timeouts). Each level uses its own seed (the `--seed`, or the
random one, plus the level's index), so no level resends another's prompts, which the server would
answer from its prompt cache (see [Prompts and the prompt cache](#prompts-and-the-prompt-cache)).
At startup tokstress prints the levels and the longest possible duration, and warns if the highest
level needs more connections than the open-file limit allows (`ulimit -n`).

Outputs, in `--output-dir`:

| file | contents |
|---|---|
| `step-01-c1/`, `step-02-c2/`, ... (`-r<rate>` in open loop) | each level's usual files: `summary.json`, `raw.jsonl`, `report.csv`, `report.html`, and `config.toml`, which repeats that one level |
| `sweep.json` | `level_name` (`concurrency` or `rate`), `levels` (planned), `knee_basis` (`slo`, `throughput` or `null`), `min_goodput` / `plateau` (whichever applies, else `null`), `stop_reason` (`completed`, `below_goodput`, `plateau`, `client_saturated`, `all_failed`, `aborted`, `startup_failed`) and `stop_detail`, `knee` and `peak_throughput` (`{"step", "level"}` or `null`), `next_level` (the level after the knee), `all_passed`, and `steps`: per level its `step`, `level`, `output_dir`, `passed` and its full `summary` (the same object as its `summary.json`) |
| `sweep.csv` | one row per level: req/s, tok/s, TTFT p50/p99, TPOT p50, ITL p99, E2E p50, error rate, goodput, client_saturated, passed: the table to plot |
| `config.toml` | the sweep's settings: `--config` on it repeats the whole sweep |
| `report.html` | the sweep's page, linking to each level's own `report.html` (see [HTML report](#html-report)) |

## Benchmarks

```bash
cmake --preset bench && cmake --build --preset bench
./build/bench/benchmark/tokstress_bench --benchmark_format=json --benchmark_out=benchmark/results/raw.json
python benchmark/analyze.py benchmark/results/raw.json --out benchmark/results
```

This writes `overhead.md`: end-to-end TTFT/TPOT overhead next to the mock's own send delay, req/s and
errors, plus micro-benchmark times.
Every benchmark takes two arguments: `range(0)` is the size *n* (items per thread, or concurrent
streams for the end-to-end ones) and `range(1)` the number of threads (worker threads for the
end-to-end ones). Both are reported as the counters `n` and `threads`, and times are wall-clock
(`UseRealTime()`). Every thread processes the full *n* on its own, so equal times across thread counts
mean perfect scaling. Five benchmark families:

- `BM_SseParser` - SSE parser throughput, one independent parser per thread (shared-nothing).
- `BM_ChunkDecodeSimdjson` / `BM_ChunkDecodeNlohmann` - simdjson On Demand vs. an nlohmann
  baseline on a real OpenAI delta chunk.
- `BM_HistogramRecord` - per-token histogram record cost.
- `BM_E2eOverhead` / `BM_E2eOverheadPaced` - the number the accuracy criteria depend on: client-added TTFT vs. the
  in-process mock's configured TTFT, at increasing concurrency, next to the mock's own send delay
  (if that exceeds 0.2 ms p50, the run says nothing about the client). Slow (runs a real `Engine::run()`
  per data point); see [benchmark/results/overhead.md](https://github.com/nickKyr/tokstress/blob/main/benchmark/results/overhead.md) for the
  latest numbers.
- `BM_ReportDataOneMinute` / `BM_ReportDataOneHour` - building the HTML report (its data and the
  whole page) after a run: 60,000 requests over a minute, and 1 million over an hour (target: under
  2 s). Single-threaded; the counters `json_kb` and `page_kb` give the data's and the page's size.

CI runs the same steps (see [CI pipeline](#ci-pipeline)) and keeps the results as job artifacts. The
`accuracy` job checks the accuracy criterion in a Release build.

## Manual check against a real server

CI has no GPU, so a check against a real vLLM or llama.cpp server is done by hand, with a Release
build:

```bash
./build/release/tokstress --url http://<your-server>:8000/v1 --model <model> \
    --concurrency 16 --duration 30s
```

tokstress speaks plain OpenAI Chat Completions streaming (SSE, `stream_options.include_usage`,
`data: [DONE]`) with no server-specific code path, so this should work unmodified against any
compliant server. [docs/load_llamacpp_server.md](https://github.com/nickKyr/tokstress/blob/main/docs/load_llamacpp_server.md) shows how to start a
small local llama.cpp server, and [docs/real_llamacpp_tests.md](https://github.com/nickKyr/tokstress/blob/main/docs/real_llamacpp_tests.md) is the
manual test plan with expected results. Results of a GPU benchmark run are in
[vLLM on a Kaggle T4](https://github.com/nickKyr/tokstress/blob/main/docs/examples/vllm-kaggle-t4-2026-12-05.md).

## Docker

```bash
docker build -t tokstress .
docker run --rm tokstress --help
```

## Project layout

```
include/tokstress/  public headers (the library's interfaces)
src/                library sources + CLI (main.cpp)
src/report/html/    the HTML report's page, CSS and JavaScript, embedded at build time
tools/mock_server/  OpenAI-compatible SSE mock (library + standalone CLI), used by tests
tools/*.py          plotting scripts, and check_report_pages.py (the browser check)
tests/unit/         GoogleTest unit tests (no network)
tests/integration/  GoogleTest integration tests, against the embedded mock server
tests/fixtures/     golden files and small results directories the tests read
benchmark/          Google Benchmark micro-benchmarks + end-to-end self-overhead
docs/               guides, example results, PlantUML diagrams
packaging/          Python wheels: macOS build script, vcpkg triplet, publishing
scripts/            bootstrap and helper scripts
.github/            GitHub Actions workflows
```

## CI pipeline

GitHub Actions, in [.github/workflows/](https://github.com/nickKyr/tokstress/tree/main/.github/workflows/). Pushes to `main`, pull requests and
`v*` tags start them; GitHub's runners are free for public repositories.

| Workflow | Job | What it does | When |
|---|---|---|---|
| `Lint` | `pre-commit` | formatting and lint checks, as in the commit hook | every push and pull request |
| `Lint` | `hadolint` | checks the Dockerfile (exceptions in `.hadolint.yaml`) | every push and pull request |
| `Lint` | `gitleaks` | scans the whole git history for secrets (exceptions in `.gitleaksignore` and `.gitleaks.toml`) | every push and pull request |
| `CI` | `build` | Release build with GCC | if the code or build changed (the `paths` list in `ci.yml`); tags |
| `CI` | `test` | Debug build with coverage, all tests including the slow ones; JUnit and coverage reports, coverage in the run's summary | same |
| `CI` | `sanitizers` | the tests under AddressSanitizer with UndefinedBehaviorSanitizer (and LeakSanitizer), and under ThreadSanitizer, two Debug builds; all but the slow, timing and accuracy tests, which the instrumentation slows down too much | same |
| `CI` | `clang-tidy` | clang-tidy over `src/` and the mock server with the checks in `.clang-tidy`; findings by check in the run's summary and as an artifact. A gate: any finding fails the job and is shown on its line; a deliberate exception gets a `NOLINT(check)` with the reason | same |
| `CI` | `benchmark` | benchmarks; `overhead.md` in the run's summary and as an artifact | same, except pull requests |
| `Release toolchain` | `wheel-linux` | builds the Linux wheel exactly as `Release` does (both call `build-linux-wheel.yml`), extracts the standalone binary and runs it against the mock server; uploads nothing | if what goes into the wheel or its workflows changed (the `paths` list in `release-toolchain.yml`), except tags; by hand |
| `Docs` | `diagrams` | renders the PlantUML diagrams to SVG | if a diagram changed |
| `Report in browsers` | `browsers` | builds HTML reports (from the committed results in `tests/fixtures/report_dirs/`, and of a run whose requests all fail) and opens each in headless Chromium, Firefox and WebKit with Playwright (`tools/check_report_pages.py`), light and dark, desktop and phone width: fails on any console error or warning, exception, network request or chart that does not draw; screenshots as an artifact. Browsers cached | if the report changed (the `paths` list in `report-browser.yml`); by hand |
| `Accuracy` | `accuracy` | the 1 ms accuracy criterion at 100 and 2,000 streams | by hand (Actions > Accuracy > Run workflow) |
| `Release` | `wheel-linux`, `wheel-test-linux` | the wheel `py3-none-manylinux_2_28_x86_64` (manylinux image, auditwheel), then installed in a clean venv and run against the mock server | `v*` tags; by hand as a rehearsal |
| `Release` | `wheel-macos` | the wheel `py3-none-macosx_11_0_arm64` on GitHub's arm64 macOS runner, tested the same way | same |
| `Release` | `binary-test-macos` | the standalone macOS binary, extracted from the macOS wheel in `wheel-macos` (checked: no bundled libraries, only libSystem and libc++ linked), run on a fresh macOS runner against the mock server | same |
| `Release` | `binary-test-linux` | the standalone Linux binary, extracted from the Linux wheel in `wheel-linux` (checked: no bundled libraries, glibc the only shared dependency), run on AlmaLinux 8 (glibc 2.28) against the mock server | same |
| `Release` | `publish-testpypi` | uploads the wheels to TestPyPI (trusted publishing) | same |
| `Release` | `publish-pypi` | uploads the wheels to PyPI (trusted publishing), after approval | `v*` tags |
| `Release` | `verify-pypi` | installs the new version from PyPI on fresh Ubuntu and macOS runners (retrying while the index catches up), checks `--version` and runs it against the mock server | `v*` tags |
| `Release` | `github-release` | the GitHub Release: changelog section, wheels, and the Linux and macOS binaries with their SHA-256 | `v*` tags |
| `Release` | `mirror-gitlab` | pushes `main` and the tag to the [GitLab mirror](https://gitlab.com/NikolausK/tokstress) and creates the release there, linking to the GitHub files; skipped without the secret `GITLAB_TOKEN` | `v*` tags; by hand for an existing tag |

A push that changes only documentation, figures or `tools/` scripts runs just `Lint` (and `Report in
browsers` for its own script). Setup:

- The C++ jobs build vcpkg's dependencies once per toolchain and keep them in the Actions cache.
- `accuracy` needs about 8 free cores; on GitHub's 4-core standard runners it reports the run as
  invalid. Run it on a larger runner for a meaningful result.
- Publishing needs a one-time setup on PyPI, TestPyPI and GitHub; see
  [packaging/README.md](https://github.com/nickKyr/tokstress/blob/main/packaging/README.md#one-time-setup).

## How this was built

tokstress was developed with the assistance of [Claude Code](https://claude.com/claude-code).

## Contributing

- **Bugs:** [open an issue](https://github.com/nickKyr/tokstress/issues/new/choose) with the bug report form.
- **Questions:** ask in [GitHub Discussions](https://github.com/nickKyr/tokstress/discussions).
- **Security issues:** report them privately, never in a public issue; see [SECURITY.md](https://github.com/nickKyr/tokstress/blob/main/SECURITY.md).
- **Code:** see [CONTRIBUTING.md](https://github.com/nickKyr/tokstress/blob/main/CONTRIBUTING.md)
  for building, tests, the git hooks and pull requests.

Raising the open-file limit (`ulimit -n 10240`) is recommended before running at high
concurrency (1,000+ streams), on both the client and (if colocated) the server side.
