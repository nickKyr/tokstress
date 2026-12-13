# Design: tokstress

> Written by Claude from [problem_statement.md](problem_statement.md) and reviewed by a human
> before implementation starts. Keep it current when the architecture changes.

## 1. Overview

tokstress is a single static binary that drives streaming load against an OpenAI-compatible
endpoint and reports token-level latency, throughput and goodput. The core is a C++20 library
(`tokstress::`); `src/main.cpp` is a thin CLI over it.

Three properties drive every decision below:

1. **Measurement correctness beats features.** Open-loop arrivals are scheduled from an absolute
   timeline and never from completions, so queueing delay lands in the numbers instead of
   disappearing (coordinated omission, Gil Tene). Latency is measured from the *scheduled* time.
2. **The client must not be the bottleneck.** N worker threads, one `asio::io_context` each,
   shared-nothing. No locks on the per-token path, and allocations and syscalls kept to what
   section 5 lists.
3. **Extension points are interfaces.** `WorkloadSource`, `ArrivalProcess`, `BackendAdapter` and
   `Reporter` are abstract; the engine depends only on them (DIP). Adding Poisson bursts, a TGI
   adapter or an HTML report is a new class, not a change to the engine.

Scope of this design: task items 1-6 of the problem statement (config, workloads, closed-loop and
Poisson arrivals, SSE streaming and timestamping, aggregation, reporting) plus the mock server,
tests and benchmarks. Of the phase-2 items, sweep mode is designed in 2.11; the others (HTML
report, burst/trace arrivals, TGI) are *designed for* as implementations of the existing interfaces
but not built; section 8 says where each hooks in.

### Vocabulary

| Term | Definition used throughout |
|---|---|
| TTFT | time to first *content* token (reasoning included, see 2.4) = `first_content_token - t_start` |
| TPOT | per request, `(completion - first_content_token) / (output_tokens - 1)` |
| ITL | inter-token latency: every individual gap between consecutive content tokens |
| E2E | `completion - t_start` |
| `t_start` | the **scheduled** arrival time in open loop, the send time in closed loop |
| schedule delay | `actual_send - t_scheduled - connection_wait`; a client-health signal, never hidden in latency |
| connection wait | time queued for a free connection under `--max-connections`; part of TTFT and E2E |
| goodput | share of requests that succeed **and** meet every configured SLO; **n/a** when no SLO is set (a vacuous 100% would be misleading) |
| finish reason | why a successful stream ended: `stop` (model stopped on its own, before `max_tokens`), `length` (hit `max_tokens`), `other`, or `unknown` |

## 2. Components

Diagram: [diagrams/architecture.puml](diagrams/architecture.puml),
classes: [diagrams/classes.puml](diagrams/classes.puml),
threading: [diagrams/threads.puml](diagrams/threads.puml)

### 2.1 `config` - `include/tokstress/config.hpp`

`RunConfig` is a plain aggregate: endpoint, model, backend kind, load mode, concurrency/rate,
duration, warm-up, SLOs, output dir, connection and timeout knobs. `src/cli.cpp`
(`parse_command_line`, `include/tokstress/cli.hpp`) defines every flag once with CLI11, bound to
the `RunConfig` fields; CLI11 also reads the `--config` TOML file, whose keys are the flag names, so
the settings are listed in exactly two places (`RunConfig` and the flag definitions). Layering is
**defaults < config file < CLI flags**, so `--config run.toml --concurrency 64` works as expected.
`--write-config FILE` writes every setting back as a config file that reproduces the run.
The API key is never a flag: it is read from `$TOKSTRESS_API_KEY`, falling back to
`$OPENAI_API_KEY`, and is redacted in every output.

```cpp
struct Slo { std::optional<Duration> ttft, tpot, e2e; };
struct RunConfig { /* ... */ };
[[nodiscard]] std::vector<std::string> validate(const RunConfig&);   // empty == valid
[[nodiscard]] std::optional<Duration> parse_duration(std::string_view);  // "30s", "500ms", "2m"
```

`validate` returns *all* problems at once rather than throwing on the first, so the CLI can print
a complete list. Config parsing is pure (string in, struct out) and therefore unit-testable
without a server.

`RunConfig::seed` is `std::optional<std::uint64_t>`: unset unless `--seed` (or `seed` in the config file) is given.
`random_seed()` draws one from `std::random_device`; the CLI resolves an unset seed before it prints
the startup line (`seed=N (random)`), and `Engine` resolves it again if a caller left it unset, so
the engine always runs with a definite seed and reports it as `RunSummary::seed` (`seed` in
`summary.json`, with `seed_random`). Repeating a run means passing that seed.

**Extra body fields.** `RunConfig::extra_body` is JSON text (empty == none) from `--extra-body` or
`extra-body` in the config file (a JSON string), for server-specific
request fields such as `{"chat_template_kwargs":{"enable_thinking":false}}`. `validate()` reports
it unless it is a JSON object whose top-level keys are all new: `model`, `messages`, `prompt`,
`stream`, `stream_options` and `max_tokens` are set by tokstress, and overriding them would silently
break streaming, the workload's lengths or token counting, so they are rejected with a hint instead
of being merged. With no key in common, merging is adding the object's members to the body.
`RequestPreparer` serializes them once (`extra_body_members()`, compact) and appends them to every
body after the adapter built it, on its helper thread: one string append per request, no second
parse, and the adapters stay unaware of it. `summary.json` repeats the object as `extra_body`
(`null` without one), and the startup line prints it, so a run's results say what was sent.

### 2.2 `WorkloadSource` - what to send

```cpp
struct GeneratedRequest {
    std::vector<ChatMessage> messages;   // role + content
    std::uint32_t max_output_tokens;
    std::uint32_t prefix_group = 0;      // 0 = none; equal ids share a system prompt
};

class WorkloadSource {
  public:
    virtual ~WorkloadSource() = default;
    [[nodiscard]] virtual GeneratedRequest next(std::uint64_t seq) = 0;
    [[nodiscard]] virtual bool is_deterministic() const = 0;
};
```

- `SyntheticWorkload` - input/output lengths from a `LengthDistribution`
  (`Fixed | Uniform | Normal`, truncated to `[1, max]`). Prompt text is random short words
  (`make_random_text()`, 8 random bits per word) of the requested length at ~4 characters/token; no
  tokenizer (out of scope), so *input* sizes are approximate. The text is random from the first word
  on: prompts that share a beginning are answered from the server's prompt cache, which makes TTFT
  look far better than it is (an earlier fixed filler did exactly that). The same seed generates
  the same prompts, so a repeated run would hit the cache the previous run filled - llama.cpp keeps
  old prompts well beyond its slots. Measured with Poisson 2/s and ~57-token prompts: 42 % cached
  (the chat template) and TTFT p50 47-52 ms on a first run, 97 % and 23 ms when rerun with the same
  seed. Hence **the seed is random per run unless `--seed` is given** (2.1, decision 6), and the run
  warns when the server had most prompts cached (2.7).
- `JsonlReplayWorkload` - ShareGPT-style JSONL loaded once into memory at startup, then served
  round-robin by `seq`. Rows that fail to parse are counted and skipped, never fatal.
- `SharedPrefixWorkload` - decorates another source: `--prefix-groups G --prefix-tokens T` builds
  G random system prompts of T tokens once (seeded by `--seed` and the group only, so all workers agree) and assigns request `seq` to group `seq % G + 1` (0 = no group), so the prefix is
  byte-identical within a group. This is a decorator, not a third copy of the generator logic.

Sources are called from their worker's preparer thread only, so each worker owns its own
instance and its own PRNG (`std::mt19937_64` seeded `mix_seed(seed, worker_id)`; a plain sum would give
seed 43 the prompts that seed 42 uses on the next worker) - reproducible and
contention-free. The JSONL rows are loaded once and held by `shared_ptr<const T>`; the word list is a
compile-time constant; each worker builds its own (identical) prefixes.

**`RequestPreparer`** (2.9) calls the source and the adapter ahead of time, on a helper thread.

### 2.3 `ArrivalProcess` - when to send

```cpp
class ArrivalProcess {
  public:
    virtual ~ArrivalProcess() = default;
    // Absolute next arrival, derived from `previous_scheduled` (t0 on the first call) - never now().
    [[nodiscard]] virtual TimePoint next(TimePoint previous_scheduled) = 0;
    [[nodiscard]] virtual bool is_closed_loop() const = 0;
};
```

- `ClosedLoopArrival` - `is_closed_loop() == true`; the worker refills on completion and the
  timeline is irrelevant.
- `PoissonArrival` - `previous_scheduled + Exp(rate_per_worker)` via
  `std::exponential_distribution`.
- `ConstantRateArrival` - one global schedule, slot `i` at `t0 + i / rate`; worker `w` of `W` takes
  the slots with `i % W == w`. Computed from the slot index, so rounding never accumulates.

The `previous_scheduled` parameter is the whole trick: the signature makes it impossible to write
an implementation that drifts with server latency, and the timeline depends only on `t0` and the
process's own state, so tests can assert the generated timeline exactly without any I/O.

### 2.4 `BackendAdapter` - how to speak to the server

```cpp
class BackendAdapter {
  public:
    virtual ~BackendAdapter() = default;
    virtual void build_request(const GeneratedRequest&, const std::string& model,
                               std::string_view api_key, bool request_usage,
                               HttpRequest& out) const = 0;
    [[nodiscard]] virtual StreamEvent parse_event(std::string_view data) const = 0;
};

struct StreamEvent {
    enum class Kind { Content, Empty, Usage, Done, Malformed } kind;
    std::string content;
    std::optional<TokenUsage> usage;
    std::optional<FinishReason> finish_reason;  // set whenever the payload had a non-null one
};
```

Both adapters read `choices[].finish_reason` on every payload, independent of `kind`: servers put
it on an empty-delta chunk (OpenAI), on the last content chunk, or next to `usage` (llama.cpp).
A **content token** is an event with non-empty `content` (`text` for completions) or non-empty
`reasoning_content` / `reasoning` (the same field under its newer name). Reasoning counts because
`usage.completion_tokens` includes it: skipping it would make TPOT divide the answer's duration by
reasoning *plus* answer tokens. This one definition drives TTFT, ITL, the fallback token count and
`--ttft-timeout`. Content in an event that also carries `usage` counts too (`Kind::Content` with
`usage` set). An empty `content`/`text` string is not a token (`Kind::Empty`), so a role-only or final
`"text": ""` chunk never shifts TTFT or inflates the fallback token count.

`usage` is read from any payload, whatever its `choices` (`[]`, a `delta: {}`, or a finish_reason),
but counts only if it carries `prompt_tokens` or `completion_tokens`: a `null` usage, or one with only
other fields, is "no usage here" and never overwrites an earlier one with zeros. The worker keeps
the first non-null `finish_reason` of a request (a router may send a second, null-finish usage chunk
from another backend after the real one) and the last usage that counted.

`OpenAiChatAdapter` targets `POST {base}/chat/completions` with `stream: true` and
`stream_options.include_usage: true`; `OpenAiCompletionsAdapter` targets the legacy
`/completions`. `build_request` fills an `HttpRequest` ahead of time, outside any measured interval (2.9).
Cached prompt tokens come from `usage.prompt_tokens_details.cached_tokens`, else from llama.cpp's
`timings.cache_n` (which, with `prompt_n`, also gives the prompt size if there is no `usage`). A TGI adapter
(phase 2) is a third implementation and needs no engine change.

### 2.5 `net` - HTTP/1.1 + TLS streaming client

Asio has no HTTP, and the subset we need is small and performance-critical, so tokstress has its
own minimal client rather than pulling in Beast (and with it Boost).

```cpp
struct SendDeadlines { TimePoint first_byte, first_token, request; };
using BodySink = std::function<bool(std::string_view)>;   // true: stop waiting for the first token

class HttpClient {
  public:
    virtual ~HttpClient() = default;
    virtual asio::awaitable<std::optional<ErrorKind>> ensure_connected(Duration timeout) = 0;
    virtual asio::awaitable<HttpOutcome> send(const HttpRequest&, const BodySink&,
                                              const SendDeadlines&) = 0;
    virtual bool is_open() const = 0;
    virtual void close() = 0;
};
```

`Http1Client` is the only implementation today (see decision 3 in section 7): it owns an `IStream`
(`TcpStream` or `TlsStream`) and a 64 KiB read buffer, and hands decoded body bytes to the caller;
SSE and JSON parsing live above it in `Worker`. One in-flight request per connection: HTTP/1.1 cannot
multiplex streams. A future `Http2Client` (multiplexed streams per connection) is a second
implementation; `ConnectionPool` hands out `HttpClient`s and only its construction of them changes.

- `ConnectionPool` - per worker, for the one endpoint, keeps `HttpClient`s alive across requests.
  Pre-warming (on unless `--no-prewarm`; `concurrency/workers` connections per worker) opens and TLS-handshakes
  connections before `t0` so handshake cost never lands inside a measured TTFT. A refused connect is retried with
  a backoff (5 ms doubling to 100 ms). A worker stops once failures and backoff have used up one
  connect timeout, or after 3 attempts if no worker has connected at all. Anything short of the
  target is a warning.
- `ConnectLimiter` - part of each pool. **Every** connect takes a turn: pre-warm, first use, reconnect
  and the resend after a stale keep-alive. `--connect-concurrency` turns (default max(8, workers)) over all workers, split evenly and at least 1 each (a
  warning says so if the user set fewer than workers); per worker, because a shared limiter would need locks and let a
  stopped worker block the others. FIFO. `--connect-timeout` covers the wait, the connect and the TLS
  handshake, so an unreachable server is `connect_timeout` also for requests still waiting, and a hung
  handshake cannot hold a turn for longer. The wait is added to `connection_wait` (except for the
  resend, which happens after `sent`), so it is not mistaken for schedule delay. Price: at most 8 new
  connections per round trip by default. Limits: a connect completes before the server accepts it, so the
  limiter slows the accept queue's growth but cannot bound it. Refused connects are retried during
  pre-warm only; in a run they are results.
- Connect errors (`classify_connect_error()`): ECONNREFUSED is `connect_refused` (nothing listens),
  ECONNRESET is `connect_reset`, anything else `connect_failed`. A full accept queue is ECONNRESET on
  macOS (measured: every one of 2,356 failures after dropping 500 and 2,000 connections); Linux by
  default drops the SYN instead, so there it shows as slow connects or `connect_timeout` (not tested).
- `AddressBook` - the resolved addresses, one per run, shared by all workers. Resolved once before the
  run, within `--connect-timeout`; connections used to resolve individually, so DNS time counted into
  TTFT and had no limit. After 3 connect failures in a row it looks the host up again on a background
  thread, at most once per second; connects never wait for it, and a failed lookup keeps the old
  addresses. A mutex is enough: it is touched once per connect, never per request on an open
  connection. System lookups cannot be cancelled, so an overdue one is abandoned (detached thread).
- For every timeout, and `--abort-after`, 0 means no limit (`deadline_after()`). With
  `--connect-timeout 0` pre-warm still stops retrying refused connects after 10 s.
- `--max-connections N` (0 = unlimited, the default) caps open connections over all workers: each
  gets `N/W` (the remainder spread), with fewer workers than `--workers` if N is smaller. A request
  that finds no free connection in its worker's pool waits in FIFO order; a released connection goes
  straight to the oldest waiter. The limit is per worker, so a request can wait while another
  worker has a free connection. Waiting time is `connection_wait` (2.7). A request whose
  first-byte, TTFT or request deadline passes before its first write (still queueing, or connecting)
  fails as `connection_wait_timeout` whichever deadline it was: it was never sent, so the server is
  not blamed, and an open connection goes back to the pool. `ttft_timeout`, `first_byte_timeout` and
  `request_timeout` are only for requests that were sent. At startup tokstress warns if N is smaller
  than the number of workers or not divisible by it.
- **Stale keep-alive connections.** Servers close idle connections (llama.cpp: 5 s), which a client
  only notices when it next uses one. If a request on a *reused* connection (pre-warmed or already
  used) fails before any response byte, `Worker` reconnects and resends it, at most once. Timeouts,
  failures after the first byte (even a partial status line), and failures on a fresh connection are
  never retried. tokstress cannot tell an idle close from a server that read the request and then hung
  up, so such a server may see the request twice. Retries are counted (`RequestRecord::retries`).
  Everything is measured from the original planned send: TTFT and E2E run from `scheduled`, `sent`
  stays the first attempt, and the first-byte and TTFT limits are not restarted. Only
  `--request-timeout` and `--connect-timeout` start anew, as they run from sending and connecting.
- **Idle connections** (`--max-idle`, default 3 s, 0 = no limit). `acquire()` first closes connections
  that have been idle longer than this, so most idle closes are never noticed the hard way; the
  request opens a new connection instead. Below the 5 s of llama.cpp and uvicorn (vLLM). The price
  is a connect (and TLS handshake) within the TTFT of requests that follow a long pause, even if the
  server would have kept the connection. The clock of pre-warmed connections starts with the run, so
  a long pre-warm is not wasted. The retry stays, for servers that close sooner.
- A connection that closes with no response byte is `no_response`; `mid_stream_disconnect` means at
  least one byte arrived. A response that ends cleanly at the HTTP level is judged by what the
  adapter recognized in it (2026-12-05, after a router returned three 200 responses of ~10 s that
  tokstress counted as successes with no token):
  - no content token at all: `empty_response`, whatever else arrived (`[DONE]`, a `finish_reason`,
    usage, or nothing). Without a first token there is no TTFT, TPOT or ITL, so such a request
    cannot count as a success. This includes a server that ignores `stream: true` and returns one
    JSON object, and any stream whose format the adapter does not recognize: `--dump-stream` shows
    the bytes.
  - tokens, but none of `[DONE]`, a `finish_reason` or usage: `incomplete_stream`. Any one of the
    three is enough; some servers send usage as the last chunk and no `[DONE]`.
- Response handling is a small state machine: status line -> headers -> body
  (`identity` or `chunked`) -> SSE. Only headers we act on are parsed (`content-length`,
  `transfer-encoding`, `connection`, `retry-after`, `content-encoding`). Requests say
  `Accept-Encoding: identity`; a response with any other `Content-Encoding` is
  `unsupported_encoding` rather than undecodable bytes that look like an empty stream. Lines in the
  status line, headers and chunk framing may end in CRLF or a bare LF (RFC 9112 2.2 allows
  accepting the latter); the SSE parser accepts CRLF, LF and CR.
- `--dump-stream DIR` is for diagnosing servers: `send()` takes an optional `std::string*` and
  appends every byte read from the socket to it (status line, headers and the body still with its
  chunk framing), so the dump is what the server sent, not what tokstress made of it. Without the
  option the pointer is null and the only cost is that check per read. The worker hands each
  request's bytes to a `StreamDumper`, which writes `DIR/<seq>.http` on its own thread: file I/O on a
  worker's event loop would delay the token timestamps of its other streams. A retried request's
  file holds both attempts' bytes (the first attempt has none, by definition of the retry).
- Timeouts are absolute deadlines (`SendDeadlines`), never re-armed per read, so a server dripping
  bytes cannot outlive them:

  | limit | bounds | clock starts at | error |
  |---|---|---|---|
  | `--first-byte-timeout` / `--ttft-timeout` (the earlier) | queueing and connecting, until the first write | `scheduled` | `connection_wait_timeout` |
  | `--connect-timeout` | each TCP connect | the connect | `connect_timeout` |
  | `--first-byte-timeout` | first response byte | `scheduled` | `first_byte_timeout` |
  | `--ttft-timeout` | first content token | `scheduled` | `ttft_timeout` |
  | `--request-timeout` | complete response | sending the request | `request_timeout` |

  The earliest limit still applicable names the error; on a tie the one listed first wins (with the
  30 s defaults a silent server is therefore `first_byte_timeout`). `--ttft-timeout` shares the TTFT
  metric's definition *and* timestamp, so no successful request reports a TTFT above it. The HTTP
  layer knows bytes, not tokens: `BodySink` returns whether the wait for the first token is over
  (a token arrived, or the stream ended without any). The connect phase is bounded by its own limit,
  but its time counts toward the two `scheduled` limits. A retry gets a fresh request deadline only.
  Tokstress giving up is never reported as a disconnect, and a timeout on a body without framing is
  an error rather than end of body.

### 2.6 `SseParser` - `include/tokstress/sse/sse_parser.hpp`

Incremental, resumable at any byte offset, zero-copy for events that arrive whole:

```cpp
class SseParser {
  public:
    // Calls `on_event(field_name, value)` per complete field and `on_dispatch()` per blank line.
    template <class OnField, class OnDispatch>
    void feed(std::string_view bytes, OnField&&, OnDispatch&&);
    void reset();
};
```

It handles `\n`, `\r\n` and lone `\r` line endings, comment/keep-alive lines starting with `:`,
`field: value` with one optional leading space, multi-line `data:` joined with `\n`, the
`data: [DONE]` sentinel, and unknown fields (ignored, per the SSE spec). A partial trailing line is
the *only* thing carried over between `feed` calls. Complete lines are handed out as `string_view`s
into the caller's buffer. `SseEventAssembler` on top of it joins `data:` lines into events, copying
each payload once.

### 2.7 `stats` - recording and aggregation

```cpp
struct RequestRecord {               // trivially copyable, no heap members
    std::uint64_t seq;
    std::uint16_t worker;
    bool warmup, truncated;
    ErrorKind error;
    std::uint16_t http_status;
    TimePoint scheduled, sent, first_byte, first_token, completed;
    Duration connection_wait;          // queued for a connection, or to connect
    std::uint8_t retries;
    std::uint32_t prompt_tokens, output_tokens, content_events;
    std::optional<std::uint32_t> cached_prompt_tokens;  // if the server reported it
    std::uint32_t prefix_group;
    std::uint64_t prompt_hash;         // workload::prompt_hash() of the messages sent
    std::uint32_t max_output_tokens;   // the max_tokens cap sent
    FinishReason finish_reason;        // as reported by the server
    FinishReason effective_finish_reason() const;  // reported, else inferred (below)
};
```

`effective_finish_reason()` returns the server's `finish_reason` if it sent one; otherwise, only
when token counts come from `usage` (never from counted deltas, where one event can carry several
tokens), it infers `length` if `output_tokens >= max_output_tokens` and `stop` otherwise; anything
else is `unknown`. Failed requests have no finish reason.

- `WorkerRecorder` - one per worker, holds a `std::deque<RequestRecord>` (stable addresses) and the ITL and schedule-delay histograms. Nothing is shared, so
  recording is lock-free by construction rather than by atomics. ITL gaps are buffered per request
  and committed only if it succeeds, so failed streams never reach the latency stats; per-token timestamps are not kept
  (`--record-tokens`: planned, phase 2).
- `LiveCounters` - one cache-line-padded struct per worker with relaxed atomics (requests started,
  completed, errors, output tokens) that the progress thread reads. Relaxed loads of stale values
  are fine for a progress bar and cost nothing on the hot path.
- `Aggregator` - merges worker recorders after the run: `hdr_add` for the ITL and schedule-delay histograms,
  concatenation for the records (TTFT, TPOT, E2E and `connection_wait` come from those), then derives `RunSummary` (percentiles, req/s, tok/s, error counts by kind,
  HTTP errors by status, timed-out requests, cached prompt tokens, retries, goodput, schedule-delay health, mean prompt/output/`max_tokens` per succeeded request, and
  succeeded requests by finish reason). Goodput is `std::optional<double>`: nullopt when no SLO is
  configured. `requests_per_s` (`successful_requests_per_s` in
  `summary.json`) counts successful requests only; `attempted_per_s` counts all measured
  ones. The prompt mean is nullopt when no request reported `usage` (the client only
  knows the prompt size from the server). Pure function of its inputs -> unit-testable with synthetic
  records, which is how the goodput acceptance criterion is checked.

**Prompt hash.** `workload::prompt_hash(const GeneratedRequest&)` is 64-bit FNV-1a over every
message's role and content, each followed by a 0 byte so that boundaries count. It is stable across
platforms and runs (same seed, same hashes), unlike `std::hash`. `RequestPreparer` computes it on its
helper thread, off the timed path (~5 us for a 5,000-character prompt), and it reaches `raw.jsonl` as
`"prompt_hash"`, 16 hex digits: a JSON number would lose bits above 2^53. Equal hashes within a run
mean a prompt was sent twice; equal hashes across runs mean a rerun with the same seed.

**Prompts the server had seen.** `RunSummary::seed`, `seed_random` and `shared_prefix` are set by the
engine from the config, like `precise_timers`. `prompts_seen_before()` is true when there is no
`--prefix-groups` and `cached_prompt_share >= 0.8` over the measured (post-warm-up) requests: unique
prompts leave only the chat template cached (~42 % for ~57-token prompts, less for longer ones), so
80 % means the server had seen the prompts before, almost always from a rerun with the same seed.
The stdout summary then prints a warning (TTFT optimistic; use a new seed or restart the server),
and `summary.json` carries `prompts_seen_before`. It is checked once the run is over, not while it
runs: the share needs enough requests to mean anything, and it changes no measurement.
Limitation: with very short prompts (under ~30 tokens) the chat template alone can pass 80 %; the
warning says "likely" and the README says so. With `--prefix-groups` a high share is the point, so
there is no warning; `--workload jsonl` gets it too, since repeated rows are the same effect.

### 2.8 `report` - `Reporter`

```cpp
class Reporter {
  public:
    virtual ~Reporter() = default;
    virtual void on_run_start(const RunConfig&) {}
    virtual void on_progress(const ProgressSnapshot&) {}
    virtual void on_finish(const RunSummary&, std::span<const RequestRecord>) {}
};
```

`StdoutTableReporter` (summary table via fmt), `ProgressReporter` (live single-line terminal
update, suppressed when stdout is not a TTY), `JsonSummaryReporter` (`summary.json`; its `schema_version` is bumped whenever the layout changes),
`JsonlRawReporter` (`raw.jsonl`, one object per request including warm-up rows flagged
`"warmup": true`), `CsvReporter` (`report.csv`). `MultiReporter` is a composite so the engine holds
exactly one `Reporter`. All file writers are off the hot path - they run after the drain phase,
except the progress reporter, which the main thread ticks at 10 Hz while the workers run. Its line is
`[elapsed / warm-up+duration]`; the drain timeout is not part of the denominator, because most
runs drain in well under it. While draining (past warm-up+duration with requests in flight) the
line caps elapsed at the planned length and appends `drain <t> / <drain-timeout>`.
`format_summary()` and `format_progress_line()` are pure string functions so both outputs are
unit-tested. An `HtmlReporter`
(phase 2) is one more implementation.

### 2.9 `engine` - orchestration

`Engine` owns the config, the reporters, W `Worker`s and the run timeline. `Worker` owns one
`io_context`, one `ConnectionPool`, one `WorkloadSource`, one `ArrivalProcess`, one `WorkerRecorder`
and its PRNG. `Engine::run()` pre-warms every worker, sets `t0`, starts the workers, waits for the
deadline, triggers drain and returns the `RunSummary`.

Dead or failing servers:

- If pre-warm is on and opens no connection on any worker, `run()` throws `StartupError` before the
  run starts; the CLI prints it and exits 1.
- A closed-loop slot backs off after **any** failure (`FailureBackoff`): 50 ms, doubling to 500 ms, reset
  by the next success; otherwise fast failures (an instant 503, a tiny timeout) become a hot loop. A
  `Retry-After` (seconds or HTTP date) on 429 or 503 extends the pause beyond the cap; it applies to
  the slot that received it, ends with the run, and is read up to one day. Price: in a run
  with sporadic failures, slightly fewer than `--concurrency` requests are in flight. Open loop never
  backs off: that would alter the arrival schedule.
- `RunControl` (shared, atomic) aborts a run whose server is down, in every mode: when no sign of life
  (a received token or a successful request) has arrived for `--abort-after` (default 10 s, 0
  disables) and at least 3 requests have failed since the last one, or since the run start (warm-up
  included). It is checked whenever a request fails, until the planned end: failures while draining
  cannot abort a run that is already complete. Counting since the last sign of life, not per window,
  makes it work at any rate (0.1 req/s: 20-30 s); a purely count-based limit cannot, as at 1000 req/s a
  0.1 s hiccup is 100 failures. Checking on failures only means that a few early failures cannot abort
  a run that is just waiting for slow first tokens; a dead server keeps failing anyway. Tokens are
  recorded with relaxed atomics: per token two loads, and at most one write per ms. The clock is
  therefore exact to 1 ms; the failure count is reset exactly. A server that streams tokens but never
  completes a request is not aborted.
- `RequestPreparer` - one helper thread per worker that generates requests and serializes their bodies
  ahead of time into a bounded queue (as many as the worker has slots, 2-256; 64 in open loop; at most
  16 MiB, but always one). Done on the event loop instead, a long prompt would count as schedule delay
  or delay the token timestamps of other streams. The queue is filled before `t0`. If it ever runs
  empty, `pop()` blocks the event loop until the next request is ready: that request is sent late, which
  shows up as schedule delay, and the tokens of the worker's other streams are read late, which shows up
  nowhere else. Each wait is therefore timed (the clock is read only if the queue is empty) and, except
  for warm-up requests, added to the worker's `PrepareWaits` (count, total, longest). The summary has
  their sum over all workers and `worst_worker_blocked_share`, the longest total of any one worker over
  the measured time, since each worker blocks only its own streams. Above 1%
  (`RunSummary::kMaxBlockedShare`; more can reach the p99s) it counts as `client_saturated()`. An
  asynchronous hand-off would spare the other streams but not send the late request any sooner, so it
  would need the same report; waits are rare enough (very long prompts on few workers) not to
  need it. `seq` is
  assigned when a request is prepared, so the last few numbers may never be sent.
- On abort, workers stop issuing, in-flight requests are marked truncated, results so far are
  reported with `RunSummary::abort_reason`, rates use the time actually measured, and the CLI exits 1.

### 2.10 `tools/mock_server` - OpenAI-compatible SSE mock

Built on the same Asio core, shipped as a library (`tokstress_mock`) plus a `tokstress_mock_server`
executable, so integration tests embed it **in-process** (no port races, no child processes, exact
knowledge of its configured delays). Configurable globally by flag and per request by a `"mock"`
object in the request body:

`ttft`, `itl` (per-token delay), `output_tokens`, jitter on both delays, `status` + probability for
HTTP error injection, `disconnect_after_tokens` for mid-stream disconnects, `stall` for timeout
tests, `include_usage`, and (server-wide only) `idle_timeout` (close idle keep-alive connections),
`retry_after` (header on injected errors), `record_prompts`, `cached_tokens` / `timings_cache_n` (report cached prompt tokens), `end_stream_after_tokens` (clean end without `[DONE]`), `close_delimited` (body ends at EOF) and
`close_before_response`. It records every received request (model, message hashes, system-prompt
hash, group) and exposes them on `GET /__stats` - that is how the shared-prefix criterion is
verified: identical system-prompt hashes within a group.

**Precision.** Kernel timers are too coarse for a 1 ms criterion: on macOS an Asio timer fires about
1 ms late (p50) for a 50 ms wait, because the kernel coalesces wake-ups. The mock's event loop
therefore sleeps only until `spin` (default 2 ms, 0 disables) before its nearest token deadline and
polls from there. Connections keep being served while it polls; the price is up to one busy core
while tokens are due. For every response the mock records its **send delay** - how late it started
sending the first token, relative to receiving the request plus the configured TTFT - exposed as
`MockServer::send_delay()` and `GET /__send_delay`. That separates mock lateness from client
overhead. `jitter_duration` limits jitter to the first part of a run, which staggers streams that
would otherwise start, and stay, in lockstep.

### 2.11 `SweepRunner` - stepping the load to find the knee (phase 2)

`--sweep 1:1024:x2` (or an explicit list, `--sweep 1,4,16,32,64`) runs one ordinary run per load
level, from low to high, and reports where the server stops keeping up: the **knee**. The level is
`--concurrency` in closed loop and `--rate` in open loop (`poisson`, `constant_rate`), so one flag
covers both modes. It replaces the shell loops in
[examples/vllm-kaggle-t4-2026-12-05.md](examples/vllm-kaggle-t4-2026-12-05.md) and the manual
procedure in how_it_works.md ("Finding the right concurrency").

**Nothing in the run path changes.** A step is a complete `Engine::run()` with its own pre-warm,
warm-up, drain and outputs: `SweepRunner` only derives each step's `RunConfig`, decides whether to
continue, and picks the knee. That keeps every per-run guarantee (open-loop schedule, warm-up
exclusion, abort, `client_saturated()`) valid per step without re-proving it.

```cpp
namespace tokstress {  // config.hpp

struct SweepSettings {
    /// `--sweep` as given: "1,4,16", "1:1024:x2" or "2:10:+2"; empty == a single run.
    std::string levels;
    double min_goodput = 0.9;  ///< with an SLO: the knee and stop threshold, 0-1
    double plateau = 0.05;     ///< without one: the smallest throughput gain that continues; 0 == off
    [[nodiscard]] bool enabled() const noexcept { return !levels.empty(); }
    bool operator==(const SweepSettings&) const = default;
};

/// The levels of `spec` for `mode`, or why it cannot be used (`validate()` reports that).
[[nodiscard]] std::variant<std::vector<double>, std::string> parse_sweep_levels(
    std::string_view spec, LoadMode mode);

}  // namespace tokstress

namespace tokstress::engine {  // engine/sweep_runner.hpp

struct StepInfo {
    std::size_t index = 0;  ///< 0-based
    std::size_t count = 0;  ///< levels planned
    double level = 0.0;     ///< concurrency or rate
};

enum class SweepStop {
    Completed,        ///< every level ran
    BelowGoodput,     ///< with an SLO: goodput fell below --sweep-min-goodput
    Plateau,          ///< without one: output tok/s grew less than --sweep-plateau
    ClientSaturated,  ///< tokstress itself fell behind: higher levels would measure the client
    AllFailed,        ///< no request of the step succeeded
    Aborted,          ///< the step was aborted (--abort-after): the server stopped responding
    StartupFailed,    ///< the step could not start (StartupError); it is not recorded
};

/// What the knee is judged by: goodput against the SLOs, the throughput gain, or nothing.
enum class KneeBasis { Slo, Throughput, None };

struct SweepStep {
    double level = 0.0;
    std::string output_dir;  ///< where the step's summary.json, raw.jsonl, ... are
    stats::RunSummary summary;
    bool passed = false;     ///< met the criterion (`step_passes`)
};

struct SweepResult {
    std::vector<double> levels;    ///< every planned level
    std::vector<SweepStep> steps;  ///< the steps that ran, in order
    SweepStop stop = SweepStop::Completed;
    std::optional<std::string> stop_detail;  ///< the StartupError or abort message
    KneeBasis basis = KneeBasis::None;
    std::optional<std::size_t> knee;  ///< index into `steps`
    bool all_passed = false;          ///< every level met the criterion: the knee is above them
    std::optional<std::size_t> peak_throughput;  ///< the valid step with the most output tok/s
    /// Exit code 1: a step could not start, or no step met the criterion.
    [[nodiscard]] bool failed() const;
};

[[nodiscard]] std::vector<double> sweep_levels(const RunConfig& base);  // throws if invalid
[[nodiscard]] KneeBasis knee_basis(const RunConfig& base);
/// The configuration of step `index`: the level as --concurrency or --rate, the seed
/// `base.seed + index`, output in `<output_dir>/step-<NN>-<c|r><level>`, and no sweep.
[[nodiscard]] RunConfig step_config(const RunConfig& base, std::span<const double> levels,
                                    std::size_t index);
/// Whether step `steps[i]` meets the criterion (see below). Pure.
[[nodiscard]] bool step_passes(std::span<const SweepStep> steps, std::size_t i,
                               const RunConfig& base);
/// Whether the sweep stops after the last of `steps`, and why; nullopt == run the next level.
[[nodiscard]] std::optional<SweepStop> stop_after(std::span<const SweepStep> steps,
                                                  const RunConfig& base);
/// Fills `knee`, `all_passed` and `peak_throughput` of a finished sweep from its steps' `passed`,
/// `stop` and `basis`. Pure.
void conclude(SweepResult& result);
/// A warning if the highest level needs more connections than the open-file limit `limit`.
[[nodiscard]] std::optional<std::string> open_file_warning(const RunConfig& base,
                                                           double highest_level,
                                                           std::uint64_t limit);
[[nodiscard]] std::optional<std::uint64_t> open_file_limit();  ///< getrlimit(RLIMIT_NOFILE)

class SweepRunner {
public:
    /// Runs one step to completion and returns its summary; may throw StartupError. The CLI passes
    /// a function that writes config.toml and runs an `Engine` with the per-run reporters; tests
    /// pass one that returns canned summaries, so the sweep logic is tested without a server.
    using RunStep = std::function<stats::RunSummary(const RunConfig&, const StepInfo&)>;
    /// Called after each recorded step with the result so far (`stop` set if it is the last).
    using OnStep = std::function<void(const SweepResult&, const StepInfo&)>;

    SweepRunner(RunConfig base, RunStep run_step, OnStep on_step = {});  ///< validated `base`
    [[nodiscard]] const std::vector<double>& levels() const noexcept;
    [[nodiscard]] SweepResult run();
};

}  // namespace tokstress::engine
```

**Levels** (`parse_sweep_levels`). Either an explicit list, `1,4,16,32`, which must be strictly
increasing and > 0 (whole numbers in closed loop), or generated, `start:end:xF` (multiply by F > 1)
or `start:end:+S` (add S > 0), every value from `start` up to at most `end`: `1:1024:x2` is 1, 2, 4,
..., 1024 and `2:10:+2` is 2, 4, 6, 8, 10. In closed loop, generated values are rounded to whole
numbers and duplicates dropped (`1:10:x1.5` is 1, 2, 3, 5, 8); for rates they are rounded to 9
decimals so that `+0.1` does not produce 0.30000000000000004. At most 100 levels. A wide doubling
range is the recommended form: levels above the knee never run, so a generous upper end costs nothing
once the knee is found.

**Step configuration** (`step_config`): everything is the base run's except:

- the level: `concurrency = level` (closed loop) or `rate_per_s = level`;
- the seed: `base + index`. With `--seed S` the sweep is reproducible (S, S+1, ...); without it
  the base is random as for any run (`resolve_seed()`, decision 6). Never the same seed twice,
  because step 2 would resend step 1's prompts and the server would answer them from its prompt
  cache, making TTFT too good at exactly the higher loads the sweep is about;
- `output_dir = <output_dir>/step-<NN>-c<level>` or `-r<level>` (`NN` zero-padded so the directories
  sort in run order);
- `sweep.levels` cleared, so the step's `config.toml` repeats that one step with `--config`.

Workers, `--max-connections`, the workload and all timeouts stay fixed, as how_it_works.md asks for
a series of comparable runs. Each step has its own `--warmup`, which a closed-loop step needs anyway
to ramp up to its concurrency.

**The criterion** (`knee_basis`, `step_passes`). A step is *valid* if it was not aborted, at least one
request succeeded and the client was not saturated. A valid step passes:

- with an SLO (`--slo-*`): if its goodput is at least `--sweep-min-goodput` (default 0.9);
- without one: if its output tok/s is at least `1 + --sweep-plateau` times the previous step's
  (default 5 % more; the first step passes if it is valid). This is the **throughput knee**: the last
  level that still added throughput. `--sweep-plateau 0` turns it off: every level runs and there is
  no knee, only the peak.

**Stop rules** (`stop_after`), checked after each step, first match wins:

| Condition on the step | Stop |
|---|---|
| `abort_reason` set | `Aborted` |
| `StartupError` thrown | `StartupFailed` (the step is not recorded) |
| no request succeeded | `AllFailed` |
| `client_saturated()` | `ClientSaturated` |
| an SLO is set and `goodput < --sweep-min-goodput` | `BelowGoodput` |
| no SLO, `--sweep-plateau` > 0, not the first step, tok/s gain < plateau | `Plateau` |
| (after the last level) | `Completed` |

Stopping early is the point: past the first level that misses the criterion, every higher one only
queues more and takes as long.

**The knee** (`conclude`): the step before the one that stopped the sweep, if that step passed,
when the stop is `BelowGoodput`, `Plateau`, `AllFailed` or `Aborted`. A server that is overloaded
until it fails or stops responding (`--abort-after`) is past its knee, so an abort after a passing
step reports that step as the knee. There is no knee when:

- every level passed (`Completed`): `all_passed` is set and the table and `sweep.json` say *no knee
  found: every level met the SLO (highest tested: N); rerun with higher levels* (or *throughput still
  grew at every level*). Calling the highest level the knee would claim a limit that was never seen;
- the client saturated: the server's limit was not reached; the step line and table say which level
  tokstress could not drive, and suggest `--precise-timers` when late open-loop sends without it
  caused it on macOS (a sleeping thread wakes about 1 ms late there); on Linux, where timers are
  already punctual, they suggest more `--workers`, fewer other processes or another machine. Both name
  the cause (late sends, waiting to connect, request preparation) with its remedy: for preparation, more
  `--workers` or shorter prompts. Several causes share one message that names each and lists every
  remedy once, more `--workers` first (`src/report/saturation.hpp`, also used by the run's summary
  warning); `--precise-timers` stays in the list only when preparation does not explain the late sends;
- a step could not start, or the criterion is off (no SLO and `--sweep-plateau 0`).

**The knee is always one of the levels that ran**, never interpolated: the real limit lies somewhere
between the knee and the next level, which failed. The table says so (*the limit is between 16 and
32*); a finer list over that range narrows it.

`peak_throughput` is reported in every case: the valid step with the highest output tok/s.

**Exit code** (`SweepResult::failed()`): 1 if a step could not start, or no step passed (the first
level already missed the SLO, failed, aborted or saturated the client). Otherwise 0, whether the sweep
found the knee, stopped at it on overload, or passed every level: an overloaded server is a result.

**Open files.** Each in-flight stream holds one socket. Before the first step the CLI compares the
connections the highest level needs (closed loop: the level, capped by `--max-connections`; open
loop: `--max-connections`, else not known in advance) plus 64 for files and stdio with the soft
`RLIMIT_NOFILE`, and if it is lower warns: *the highest level (concurrency 1024) needs about 1088
open files, but the limit is 256; raise it with `ulimit -n 2048` first, or connections will fail*.
A warning, not an error: the sweep may stop long before that level.

**Outputs.** Per step, the usual files in its directory: `config.toml`, `summary.json`, `raw.jsonl`,
`report.csv`. In `--output-dir`, the sweep's own `config.toml` (repeats the whole sweep) and:

- `sweep.json`: `schema_version`, `mode`, `level_name` (`concurrency` | `rate`), `levels` (planned),
  `knee_basis` (`slo` | `throughput` | null), `min_goodput` and `plateau` (null when not the basis),
  `stop_reason`, `stop_detail`, `knee` and `peak_throughput` (`{step, level}` or null), `all_passed`,
  `next_level` (the level after the knee, or null), and `steps: [{step, level, output_dir, passed,
  summary}]` where `summary` is the step's `summary.json` object, written by the same function;
- `sweep.csv`: one row per step: level, req/s, output tok/s, TTFT p50/p99, TPOT p50, ITL p99, E2E
  p50, error rate, goodput, client_saturated, passed, output_dir - the table to plot;
- stdout: after each step one line (level, req/s, tok/s, TTFT p99, TPOT p50, goodput or tok/s gain),
  and at the end the table of all steps with the knee and peak marked and the conclusion. The full
  per-step summary table is not printed (it is in each `summary.json`); its warnings
  (`client_saturated`, `prompts_seen_before`, `tokens_estimated`) appear as a note under the step's
  line.

`SweepRunner` itself does no I/O. The CLI's `OnStep` prints the step line after each step, and
`main` writes the sweep outputs from the `SweepResult` with three functions in
`report/sweep_report.hpp`: `format_sweep_step()` and `format_sweep_table()` (pure strings, as
`format_summary()` is) and `write_sweep_files()`.

**Reuse, not new code paths:**

| Needed for a sweep | Comes from |
|---|---|
| running a step, all its measurement guarantees | `Engine::run()`, unchanged |
| per-step files | `JsonSummaryReporter`, `JsonlRawReporter`, `CsvReporter`, `ProgressReporter`, unchanged; they already write to `config.output_dir` from `on_run_start` |
| the per-run reporter set | `make_run_reporter(bool summary_table)` (new, `report/`), now also used by `main` for a single run, so the list exists once |
| `summary` objects in `sweep.json` | `summary_json()`, extracted from `JsonSummaryReporter::on_finish` into a private header (`src/report/summary_json.hpp`); `summary.json` stays byte-identical |
| per-step `config.toml` | `config_file()` from `cli.hpp`, via `main`'s existing `write_config_file` |
| validity of a step, goodput, error counts | `RunSummary::client_saturated()`, `goodput`, `succeeded`, `abort_reason` |
| seeds | `resolve_seed()` once for the base, then `+ index` |
| flag parsing, config files, `--write-config` | `add_settings()`; `--sweep` is a string kept as given (`sweep = "1:1024:x2"` in a file), so the written file shows the user's spec |

**Configuration and CLI.** `RunConfig` gains `SweepSettings sweep`, so `--config`, `--write-config`
and `validate()` cover it with no second settings list; the `Engine` ignores it. Flags, in a new
group "Sweep": `--sweep LEVELS`, `--sweep-min-goodput X`, `--sweep-plateau X`. `validate()` adds: the
levels parse (`parse_sweep_levels`); `min_goodput` in (0, 1]; `plateau` >= 0. With `--sweep`,
`--concurrency` / `--rate` are ignored; the start line says so if they differ from their defaults.
At start the CLI prints the levels, the criterion and the planned time (levels x (warm-up +
duration), plus up to the drain timeout each), and warns when the open-file limit is too low.

**Mock server.** To test a real knee without a GPU, `MockConfig` gains `max_parallel` (0 ==
unlimited): like llama.cpp's `--parallel`, at most that many requests are generating; the rest wait
in FIFO order after their headers, so their TTFT grows with the load. One counter and a queue of
waiting streams on the mock's `io_context`; its send delay is measured from when a request gets its
slot. With 0 the mock behaves exactly as today, so no existing test changes.

**Not planned** (for review):

1. A pause between steps (`--sweep-pause`), for servers that keep working on aborted requests after
   the drain timeout. The drain already waits for in-flight requests, and `--warmup` absorbs a slow
   start.
2. One noisy step below the threshold stops the sweep. A "confirm with the next level" rule would
   cost another full step on an already overloaded server.
3. Refining between the knee and the next level (bisection), to locate the limit more precisely than
   the listed levels. A second sweep over that range with a finer list does the same, explicitly.

## 3. Data flow

Diagram: [diagrams/sequence.puml](diagrams/sequence.puml)

```
CLI flags + TOML ──> RunConfig ──> Engine
                                     │  per worker thread:
   RequestPreparer: WorkloadSource ───┤  (own thread, ahead of time)
   ArrivalProcess ──> t_scheduled ────┼──> BackendAdapter.build_request ──> Connection (TCP/TLS)
                                      │                                        │ bytes
                                      │        SseParser ──> data payload ◀────┘
                                      │           │  simdjson on-demand
                                      │   BackendAdapter.parse_event ──> StreamEvent
                                      │           │  timestamps per token
                                      │   WorkerRecorder (histograms + records) + LiveCounters
                                      ▼
                        Aggregator ──> RunSummary ──> MultiReporter
                                                        ├─ stdout table
                                                        ├─ summary.json
                                                        ├─ raw.jsonl
                                                        └─ report.csv
```

### 3.1 Run timeline

`t0` (start) -> warm-up `[t0, t0+W)` -> measurement `[t0+W, t0+W+D)` -> drain (at most
`--drain-timeout`, default 30 s). A record is included in the statistics iff
`t_start >= t0+W`, `t_start < t0+W+D`, and it completed before the drain deadline. Requests still
streaming when the drain deadline (planned end + `--drain-timeout`, in every mode) passes are marked `truncated`, excluded from latency statistics and reported
as a separate count, so they can never silently improve the percentiles. Timed-out requests are the same
problem (the slowest requests leave the sample): `RunSummary::timed_out()` counts all `*_timeout` kinds
and the summary says how many are missing from the latencies.

### 3.2 How open-loop timing avoids coordinated omission

The failure mode: a closed-loop client with N in-flight requests can only issue a new request when
an old one finishes, so when the server stalls the client stops asking and the stall is never
measured. The fix has three parts, and all three are needed:

1. **An absolute schedule.** Each worker computes `t_{k+1} = ArrivalProcess::next(t_k)` from the
   previous *scheduled* time, not from `now()` and not from a completion. Late arrivals therefore
   do not push the schedule back; the interface makes the correct version the easy one.
2. **Sending is never gated on completions.** At `t_k` the worker launches request `k` whatever is
   in flight. With `--max-connections 0` (default) it opens another connection; with a limit, the
   request enters a FIFO queue - and because latency is measured from `t_scheduled`, the wait shows
   up in the reported latency instead of being hidden, and separately as `connection_wait`.
3. **Latency measured from the scheduled time.** `t_start = t_scheduled` in open loop, so TTFT and
   E2E include any client-side queueing. `schedule_delay = sent - scheduled - connection_wait` is
   reported separately (p50/p99/max): if its p50 exceeds 1 ms, tokstress prints a *client saturated*
   warning (likewise for the p50 wait to connect, unless no request succeeded: queueing for an
   unreachable server is not the client's doing; waiting under `--max-connections` is only a note; and if waiting for requests to be prepared blocked a
   worker for more than 1% of the measured time, see 2.9), because at that point it is measuring itself and the run should be rejected or spread
   over more workers. Honest self-measurement is the point. A late OS timer looks the same: macOS
   wakes sleeping threads about 1 ms late. `--precise-timers` (off by default) polls for the last
   2 ms before each scheduled send (`run_precise()` in `event_loop.hpp`, shared with the mock),
   trading CPU - up to one core per worker at high rates - for punctual sends. Closed loop sends on
   completions, not on timers, so the flag has no effect there.
4. Rate `λ` is split across W workers as W independent Poisson processes of rate `λ/W`. Their
   superposition is exactly Poisson(λ), so the global arrival process is correct with zero
   cross-thread coordination. Each starts with an exponential gap after
   `t0`, so starting the workers together causes no burst. Constant rate is different: W independent
   clocks would all fire at once, hence the one global schedule of 2.3.

In closed loop `t_scheduled` is the moment a slot is free, so `schedule_delay` is only the cost of
building the request (~0), while `--max-connections` below `--concurrency` shows up as
`connection_wait` - the metric
is what distinguishes the two modes rather than a special case in the recorder.

## 4. Key decisions and trade-offs

| Decision | Alternatives considered | Why |
|---|---|---|
| Standalone Asio, one `io_context` per worker thread, shared-nothing | One shared `io_context` with a thread pool; raw epoll/kqueue; libuv | A shared context means cross-thread wakeups and handler migration at exactly the concurrency we care about. Per-thread contexts give linear scaling and make every per-request structure thread-local, which is what makes lock-free recording trivial. Raw epoll costs portability (macOS is a stated best-effort target). |
| Own minimal HTTP/1.1 client | Boost.Beast; libcurl multi; cpp-httplib | Beast brings Boost, which the problem statement wants justified; libcurl's streaming callbacks make precise per-token timestamping awkward and it allocates per transfer; cpp-httplib is blocking-per-connection. We need request + chunked-response + keep-alive and nothing else, and we need control of exactly where the timestamps are taken. |
| simdjson On Demand on the token path, nlohmann-json for config and output | nlohmann everywhere; hand-rolled scan for `"content":"` | On Demand is lazy, so reading `choices[0].delta.content` touches almost nothing; nlohmann allocates a DOM per chunk. nlohmann stays where ergonomics matter and throughput does not. A hand-rolled scan would be fastest and wrong on escapes. |
| vcpkg `hdr-histogram` (0.12.1, CC0-1.0) wrapped in RAII | Own log-bucketed histogram; t-digest; keep all samples | The port exists, so the fallback the problem statement allows is unnecessary. 3 significant figures over 1 ns - 300 s bounds the percentile error at 0.1 % (documented in the README) in a few hundred KiB per histogram. Exact values stay in `raw.jsonl`, so nothing is lost for offline analysis. |
| Latency measured from `t_scheduled`, with `schedule_delay` reported separately | Measure from actual send time | Measuring from the send time is precisely coordinated omission. Splitting the two keeps the number honest *and* makes client saturation visible instead of silently inflating latency. |
| Interfaces for the four extension points; concrete `steady_clock` on the hot path | Also abstract the clock behind an interface; template the engine on policies | A virtual call per request (not per token) is free; a virtual call per `now()` is not. Testability is kept by making the timing-dependent logic (`ArrivalProcess`, `Aggregator`) take timestamps as *parameters*, so tests inject synthetic timelines without a clock interface. Templates would compile-bloat and remove the runtime `--mode` choice. |
| Mock server as an in-process library plus a CLI | Separate process started by the test; Python mock | In-process gives tests the mock's exact configured delays, no port allocation races and no fixture teardown flakiness - which is what the sub-millisecond accuracy criteria need. The CLI exists for manual runs and the README quickstart. |
| One connection per in-flight stream, pooled, pre-warmed | New connection per request; HTTP/2 multiplexing | HTTP/1.1 cannot interleave two streaming responses on one connection. Pooling plus pre-warming keeps handshake cost out of measured TTFT; a fresh connection per request would add a round trip to every TTFT. HTTP/2 is a phase-2 option, listed as an open question. |
| Sweep as a loop of complete `Engine::run()`s, one per level | Change the level inside one run (a ramp); a separate tool or script | A ramp mixes levels within one measurement window, so no percentile belongs to one load, and closed-loop slots would have to be added mid-run. Separate runs reuse every per-run guarantee and output unchanged and cost only the per-step pre-warm and warm-up. Inside tokstress (not a script), the knee rule, stop rules and per-step seeds are tested once instead of re-implemented by every user. |
| A different seed per sweep step (`base + index`) | The same seed for every step, for identical prompts | The same prompts again are served from the server's prompt cache (decision 6), which would flatter TTFT exactly at the higher levels. Prompts with the same length distribution keep the steps comparable. |
| Pre-warming on by default (`--no-prewarm` disables) | Off by default | Without it the first request on each connection carries TCP (and TLS) handshake latency, which would break the 1 ms TTFT accuracy criterion for reasons that have nothing to do with the server. |

## 5. Performance plan

**Hot path** (per token, per stream): socket read -> `SseParser::feed` -> simdjson field access ->
timestamp -> ITL gap appended to the request's buffer. Budget: no lock, no syscall beyond the read
and its timeout timer, and one
`memcpy` of the event payload into the worker's padded simdjson scratch buffer (On Demand requires
`SIMDJSON_PADDING` slack after the document; parsing in place from the ring buffer would be fragile
at buffer boundaries, so one small copy buys correctness cheaply).

Not allocation-free: parsing an event copies its payload and content into strings (usually small or
reused), and each read creates its timeout timer and coroutine frames. Read buffers, the simdjson
scratch buffer and the per-request ITL buffer are reused or reserved up front.

**Parallelisation**: W = `--workers` (default `min(hardware_concurrency, 8)`), shared-nothing,
with `--pin-threads` for affinity on Linux (worker `i` on the `i`-th allowed CPU, wrapping). Scaling is expected to be near-linear until the NIC or
the kernel's socket path saturates.

**Benchmarks** (`benchmark/`, convention `range(0)` = n, `range(1)` = threads, counters `n` and
`threads`, `UseRealTime()`):

| Benchmark | n | What it shows |
|---|---|---|
| `bench_sse_parser` | stream bytes | ns/event and MB/s; per-thread parsers to prove shared-nothing scaling |
| `bench_chunk_decode` | chunks | simdjson On Demand vs an nlohmann baseline on real delta chunks |
| `bench_histogram` | samples | record cost (~ns) and linear scaling with per-worker histograms |
| `bench_e2e_overhead` | concurrent streams | measured minus configured TTFT (p50) and the mock's own send delay, so client and mock can be told apart; `BM_E2eOverheadPaced` is the 2,000-stream criterion load, `BM_E2eOverhead` at 2,000 a capacity trend |

`benchmark/analyze.py` writes `benchmark/results/overhead.md`: TTFT/TPOT overhead, mock send delay,
req/s and errors per end-to-end load, judged against the criterion, plus micro-benchmark times. No
speedup columns: the end-to-end runs have a fixed duration, and the micro-benchmarks give every
thread the full n (weak scaling), so T(1)/T(p) means nothing for either.

**Targets**: TTFT p50 within 1 ms of the mock's configured TTFT at 100 streams and at 2,000
staggered streams up to 3,000 req/s, with the mock's send delay <= 0.2 ms (p50); 10,000 concurrent streams on 8 cores (needs `ulimit -n` raised - documented in the README).

## 6. Test plan

Unit tests (`tests/`, GoogleTest, `gtest_discover_tests`), target >= 80 % line coverage via the
`coverage` preset:

- **`SseParser`** - the acceptance criterion drives the main test: a fixed multi-event stream is
  fed split at *every* byte offset (and in 1-byte chunks) and must yield identical events every
  time. Plus multi-line `data:`, comments/keep-alives, `\r\n` vs `\n` vs `\r`, unknown fields,
  `[DONE]`, empty data, and malformed JSON surfacing as `Kind::Malformed` rather than an exception.
- **`parse_duration` / config** - valid units, bad input, `validate()`; `test_cli.cpp`: file < CLI precedence, every key, errors, the written config read back
  listing every problem, API key from env, key redaction in output.
- **`ArrivalProcess`** - `PoissonArrival` with a fixed seed produces a known timeline; mean gap
  converges to 1/λ over 200k samples; a deliberately late `previous_scheduled` does *not* shift the
  schedule (the regression test for coordinated omission); `ConstantRateArrival` slots over
  all workers are exactly 1/λ apart; Poisson shows no burst at `t0`.
- **Workloads** - length distributions respect bounds; `SharedPrefixWorkload` emits byte-identical
  system prompts within a group and different ones across groups; JSONL replay skips bad rows and
  counts them.
- **`Aggregator`** - synthetic records with known values give known percentiles, req/s, tok/s and
  **goodput** (the SLO criterion is checked here exactly, then again end-to-end); warm-up rows are
  excluded; truncated rows are excluded from latency but counted; errors count as SLO misses.
- **`HdrHistogram` wrapper** - merge correctness and the documented error bound.
- **Reporters** - `summary.json` schema, `raw.jsonl` round-trip, CSV header and quoting.
- **Sweep** (`test_sweep_runner.cpp`, with a fake `RunStep` returning canned summaries, no server):
  `parse_sweep_levels` (lists, `xF` and `+S` ranges, rounding and duplicates in closed loop, every
  error, the 100-level cap); `step_config` sets concurrency or rate, seed `base + index`, the
  directory name and no sweep; levels run in order; each stop rule, including a `StartupError`
  thrown by the step (earlier steps kept); the knee is the step before the stopping one, also after
  an abort or all-failed step; no knee and `all_passed` when every level passes; no knee below the
  threshold at the first level, when the client saturates, or with the criterion off (then every
  level runs); the plateau rule; `failed()` for each exit-code case; `peak_throughput`;
  `open_file_warning` thresholds. `test_sweep_report.cpp`: the step line, the table with knee and
  peak marks and each conclusion, `sweep.json` schema (each `summary` equal to the step's
  `summary.json`), `sweep.csv` header and null goodput. `test_cli.cpp`: the sweep flags, each
  `validate()` rule, config-file round trip.

Tests that take about 1.4 s or more carry the ctest label `slow`: the pre-push hook skips them
(`-LE slow`), CI runs everything.

Integration tests against the in-process mock (`tests/integration/`):

- closed loop, 32 streams, 5 s: prints/returns all percentiles, req/s, tok/s, error rate.
- `--rate 20 --mode poisson` against a *slow* mock: observed send rate 20 ± 1 req/s, and the
  schedule holds even though the mock cannot keep up.
- accuracy: mock TTFT 50 ms / ITL 10 ms at **100** streams -> measured p50 within 1 ms. The
  **2,000**-stream case (TTFT 500 ms / ITL 50 ms, staggered) is gated behind
  `TOKSTRESS_HEAVY_TESTS=1`. A run whose mock send delay exceeds 0.2 ms (p50) is skipped as invalid,
  or fails with `TOKSTRESS_REQUIRE_VALID=1` (the manual/nightly `accuracy` CI job sets it); the
  2,000-stream case needs an optimized build, because the Debug mock cannot keep up.
- timer precision: `--precise-timers` fires within 0.5 ms of the deadline (p50 of 21 timers):
  `AccuracyIntegration.PreciseTimersFireWithinHalfAMillisecond`, run only with
  `TOKSTRESS_REQUIRE_VALID=1`, i.e. in the Release accuracy job. The unit test
  `RunPrecise.TimersFireInOrderNeverEarlyAndRoughlyOnTime` checks behaviour only (in deadline order,
  never early, p50 under 5 ms), so it cannot fail on a busy shared runner: under Docker Desktop's
  Linux VM the p50 was 0.6-0.9 ms in Debug and coverage builds alike. `ctest -L accuracy` lists the
  `AccuracyIntegration` tests.
- errors: connection refused (closed port), HTTP 429/500 injection, mid-stream disconnect, stall
  past `--first-byte-timeout`, headers but no token past `--ttft-timeout` -> each classified, counted, and the run completes with a non-zero error
  rate instead of crashing.
- connection faults (`test_connection_faults.cpp`): idle-close is retried transparently, a server
  that never answers is retried once and only on reused connections, streams without a terminator
  are `incomplete_stream` (and slow or stalled ones `request_timeout`) and leave no latency samples, a refused port fails at startup, backs off
  without pre-warm.
- backoff (`test_closed_loop.cpp`): fast failures of every sort are bounded in closed loop, `Retry-After`
  is honoured on 429/503 only, a success resets, open loop keeps its schedule.
- prompts (`test_prompts.cpp`): consecutive prompts as received by the mock share at most a few tokens,
  also behind a shared prefix; schedule delay does not depend on the prompt length; cached tokens.
- idle connections: replaced after `--max-idle`, without retries.
- abort (`test_abort.cpp`): a dead server aborts at 0.1/s, 2/s and 1000/s; a 0.5 s outage, long generations,
  streams that never complete and dropped connections do not. Draining stuck requests in every mode,
  the connect limiter.
- open-loop spacing (`test_arrival_spacing.cpp`): constant-rate gaps are 1/rate across workers, never
  two sends close together; Poisson has no start burst.
- `--max-connections` (`test_max_connections.cpp`): the cap holds, waits count from the planned send
  time and appear as `connection_wait`, FIFO order, `connection_wait_timeout`.
- goodput against a mock with a known latency distribution.
- warm-up exclusion: mock configured to be slow only during warm-up; statistics must be unaffected.
- shared prefix: after the run, `GET /__stats` shows one distinct system-prompt hash per group.
- outputs: all three files exist, parse, and agree with the returned `RunSummary`.
- sweep (`test_sweep.cpp`): a mock with `max_parallel = 4` and TTFT 50 ms, closed-loop levels
  `1:16:x2` and `--slo-ttft 80ms`: levels up to 4 meet the SLO, 8 queues and misses it, the sweep
  stops there with the knee at 4 and never runs 16; every step directory holds its files. The same
  mock without an SLO stops on the throughput plateau after 8, with the throughput knee at 4. A
  `max_parallel` mock test checks the queueing itself (with 4 slots, the fifth concurrent request
  starts only when the first one ends, so its TTFT is the first one's E2E plus its own TTFT). The CLI subprocess test runs a two-step sweep and checks `sweep.json`, `sweep.csv` and the exit
  code.

Not covered by automated tests: the real-server check (vLLM / llama.cpp) stays a documented manual
step in the README, per the acceptance criteria.

## 7. Decisions (resolved after review)

1. **Token counting.** `stream_options.include_usage: true` is always requested. When the final
   chunk carries `usage`, both `prompt_tokens` and `output_tokens` come from it (not chars/4 - that
   approximation is for *sizing synthetic prompts only*, never for reported metrics). When a server
   omits `usage`, tokstress falls back to counting content-delta events as output tokens, flags
   every affected `RequestRecord` and the run's `RunSummary` as `"tokens_estimated": true`, and labels
   `tok/s` and the output mean `(est.)` in the stdout table. `--tokens-from=usage_strict` is strict
   mode: a missing `usage` field is then a classified error
   (`ErrorKind::MissingUsage`) for that request rather than a silent estimate. Default is the
   graceful fallback, so the common case (vLLM, llama.cpp server with `include_usage`) is unaffected
   and only misbehaving backends get flagged.
2. **The 2,000-stream accuracy test in CI.** Default suite verifies 100 streams; the 2,000-stream
   case is gated behind `TOKSTRESS_HEAVY_TESTS=1`. *Revised 2026-12-03 after an A/B with per-request
   mock timestamps (Apple M2):* both cases use the real 1 ms tolerance, the 2,000 streams are
   staggered and paced below 3,000 req/s, and runs with a slow mock are invalid. At 50/10 ms, 2,000
   streams are about 21,000 req/s; with client and mock on one 8-core machine the p50 ranged
   0.5-4.9 ms, so that load stays a trend.
3. **HTTP/2.** Deferred to phase 2. To keep that option open without a rewrite, `net` exposes an
   `HttpClient` interface (`ensure_connected`, `send` - see 2.5) implemented by
   `Http1Client` today; a future `Http2Client` plugs in behind the same interface and the only
   caller that needs to change is `ConnectionPool`'s factory, not `Worker` or the engine.
4. **Duplicate problem statement.** The root-level copy is deleted; `docs/problem_statement.md` is
   the single source of truth.
5. **`--pin-threads`** is Linux-only (`sched_setaffinity`); on macOS it is a no-op with a one-line
   warning, consistent with macOS being best-effort.
6. **Random seed by default** (2026-12-04). A fixed default seed (42) made every rerun replay the
   previous run's prompts, which llama.cpp then served from its prompt cache: TTFT p50 about 2x too
   good in Poisson 2/s (2.2). The seed is now random per run, printed at startup and stored in
   `summary.json`; `--seed N` keeps runs reproducible. For an A/B comparison use the same `--seed`
   and restart the server (or clear its cache) between the runs.

## 8. Phase-2 hooks

| Phase-2 item | Where it plugs in |
|---|---|
| Burst arrivals, trace replay | new `ArrivalProcess` implementations |
| TGI native adapter | new `BackendAdapter` |
| `--record-tokens` (planned, phase 2): per-token timestamps in `raw.jsonl` | `WorkerRecorder`, filled where `Worker` records ITL gaps |
| HTML report with charts | new `Reporter` |
| Sweep mode (step load, find the knee) | designed in 2.11: a `SweepRunner` that calls `Engine::run()` per step and compares goodput against a threshold; no change to the engine |

## 9. Dependencies

All via vcpkg manifest mode - nothing vendored, no system packages. Core deps go in
`"dependencies"`; test/benchmark-only deps stay behind the existing features so the `release`
preset (and the Docker image) does not build them.

| Port | Version at baseline | License | Used for | CMake |
|---|---|---|---|---|
| `asio` | 1.38.2 | BSL-1.0 | event loops, sockets, timers, `ssl::stream` | `find_package(asio CONFIG REQUIRED)` -> `asio::asio` |
| `openssl` | 3.6.5 | Apache-2.0 | TLS for `https://` endpoints | `find_package(OpenSSL REQUIRED)` -> `OpenSSL::SSL`, `OpenSSL::Crypto` |
| `simdjson` | 5.3.0 | Apache-2.0 | hot-path delta/usage parsing | `find_package(simdjson CONFIG REQUIRED)` -> `simdjson::simdjson` |
| `nlohmann-json` | 3.12.0 | MIT | `summary.json`, `raw.jsonl`, request bodies | `find_package(nlohmann_json CONFIG REQUIRED)` -> `nlohmann_json::nlohmann_json` |
| `cli11` | 2.7.2 | BSD-3-Clause | CLI flags | `find_package(CLI11 CONFIG REQUIRED)` -> `CLI11::CLI11` |
| `fmt` | 12.2.1 | MIT | summary table, progress line | `find_package(fmt CONFIG REQUIRED)` -> `fmt::fmt` |
| `hdr-histogram` | 0.12.1 | CC0-1.0 | latency histograms | `find_package(hdr_histogram CONFIG REQUIRED)` -> `hdr_histogram::hdr_histogram` |
| `gtest` (feature `tests`) | 1.18.0 | BSD-3-Clause | unit + integration tests | already wired |
| `benchmark` (feature `benchmarks`) | 1.10.0 | Apache-2.0 | micro + E2E benchmarks | already wired |

No Boost, no GPL. `asio` is the standalone, header-only port (`ASIO_STANDALONE`).

New CMake targets: `tokstress` (library), `tokstress_cli` (the binary, output name `tokstress`),
`tokstress_mock` + `tokstress_mock_server` (under `tools/`), `tokstress_tests`, `tokstress_bench`.
`LICENSE` (Apache-2.0) is added at the repo root as the constraints require.
