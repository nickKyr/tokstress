# Design: tokstress

> Written by Claude from the project's problem statement and reviewed by a human.
> Keep it current when the architecture changes.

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
`--write-config FILE` writes every setting back as a config file that reproduces the run (a length
max not given is written commented out, see *Length bounds*).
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

**Length bounds** (from the next patch release; before it, a mean outside the bounds was clamped
silently).
`sample_length()` clamps every sampled length to `[min_tokens, max_tokens]`, and `max_tokens`
defaults to 4096 for input and output alike, so `--input-mean 16384` sent ~4096-token prompts
without a word. The rule, applied per distribution (input and output):

- *The upper end* is the longest length the distribution asks for: the mean for `fixed`,
  mean + spread for `uniform`, mean + 3 x spread for `normal` (a cap at mean + 1 sd would cut 16 %
  of the samples; at 3 sd, 0.1 %), rounded up.
- *Max not given* (neither the flag nor the config-file key): if the upper end is above the
  default max, the max is raised to the upper end, and the startup line says so:
  `tokstress: --input-max raised from 4096 to 16384 to fit --input-mean/--input-spread`.
- *Max given*, by the flag or by the config file, and below the **mean**: `validate()` reports
  `--input-mean (16384) is above --input-max (4096): raise --input-max or lower --input-mean`, exit
  code 2. A given max between the mean and the upper end stays as given: cutting the tail is a
  choice the user made.
- The raised max is part of `RunConfig`, so a run's `<output-dir>/config.toml` records it: the
  file is the record of the run, with the values it ran with. `--write-config` writes a starting
  file instead (`config_template()`): a max the user did not give is written commented out,
  `# input-max=4096 (leave out: raised to fit input-mean/spread; set: a hard cap)`, so editing
  `input-mean` in the file raises the max again rather than hitting the error. Read back
  unedited, the template gives the same settings, because the max is fitted to the same mean.
  A run's `config.toml`, or a file written by an earlier version, has every key, `input-max =
  4096` included, so raising `input-mean` in one of those is the error case; the message names
  both keys.
- For the synthetic workload, the startup line also says how prompts are sized:
  `tokstress: prompts are sized at ~4 characters per token; the summary's "input mean" is the
  server's count`. Not with `--workload jsonl`, whose prompts are the dataset's.
- The min side mirrors it: a min above the **mean** is reported by `validate()` the same way,
  `--input-mean (8) is below --input-min (64): lower --input-min or raise --input-mean`, exit code
  2. The default min is 1, so without `--input-min` this only rejects a mean below 1 token. A min
  is never changed for the user.
- Out of scope: `--prefix-tokens`, which `--input-max` does not bound: a prompt is the shared
  prefix plus the input length.

`fit_length_bounds(RunConfig&, LengthBoundsGiven)` in `config.hpp` applies the rule and returns
the startup notes; `parse_command_line` calls it after parsing, with whether each max was given
(CLI11's option count, which a config-file value also sets), and returns the notes in
`CommandLine::notes` and the given maxima in `CommandLine::given`, which `--write-config` passes to
`config_template()`. The mean-outside-bounds checks are in `validate()`, so they hold for any
`RunConfig`. Tests: `fit_length_bounds` for each kind, input and output, given or not, a default
already large enough; `validate` for a given max below the mean and a given min above it;
`parse_command_line` with the flags and with a config file (a key counts as given); a run's
`config.toml` with the actual max; the template with the max commented out unless given, read back
unedited and with a raised `input-mean`; the startup lines and `--write-config` in the CLI
subprocess test.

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
unit-tested. `HtmlReporter` (`report.html`) is one more implementation: see
[section 10](#10-html-report-reporthtml).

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
| per-step files | `JsonSummaryReporter`, `JsonlRawReporter`, `CsvReporter`, `ProgressReporter`, unchanged; they already write to `config.output_dir` from `on_run_start`. `HtmlReporter` too, with a `SweepStepLink` back to the sweep's page (10.10) |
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
| `bench_e2e_overhead` | concurrent streams | measured minus configured TTFT and TPOT, exactly (median over the requests, counters `*_overhead_ms_exact`) and from the histogram p50 (`*_overhead_ms_p50`), and the mock's own send delay, so client and mock can be told apart; `BM_E2eOverheadPaced` is the 2,000-stream criterion load, `BM_E2eOverhead` at 2,000 a capacity trend |

**Exact overhead.** The histogram that reports TTFT keeps 3 significant figures, so its p50 moves in
steps of 2^(floor(log2 v) - 10) ns: 0.033 ms at the 50 ms TTFT of the 100-stream load, 0.262 ms at
the 500 ms of the paced 2,000-stream one. That is fine for users, but too coarse to state the
client's overhead at 2,000 streams. The accuracy checks therefore also compute it exactly from the
per-request records: `tests/support/exact_overhead.hpp` (header-only, used by the benchmark and the
accuracy tests) keeps the records `Reporter::on_finish` receives and returns the median of
`ttft() - configured TTFT` and `tpot() - configured ITL` over the measured requests that have the
value (warm-up, failed and truncated requests excluded, as in the summary). With an even count the
median is the mean of the two middle values. The criterion is judged on the exact value; the
histogram p50 stays next to it, so results stay comparable with earlier runs. Both loads measure
only unjittered TTFTs: the paced load's jitter ends during warm-up.

`benchmark/analyze.py` writes `benchmark/results/overhead.md`: TTFT/TPOT overhead (exact and
histogram), mock send delay, req/s and errors per end-to-end load, judged against the criterion on
the exact values (the histogram ones for older raw files without them), plus micro-benchmark times. No
speedup columns: the end-to-end runs have a fixed duration, and the micro-benchmarks give every
thread the full n (weak scaling), so T(1)/T(p) means nothing for either.

**Targets**: TTFT (median, exact) within 1 ms of the mock's configured TTFT at 100 streams and at 2,000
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

- **`exact_overhead`** (`test_exact_overhead.cpp`) - median of an odd and an even count, negative
  overheads (faster than configured), warm-up, failed, truncated and token-less records excluded,
  TPOT only with 2 or more output tokens, no samples gives no value, and the recording reporter
  keeps every record it is given.

Tests that take about 1.4 s or more carry the ctest label `slow`: the pre-push hook skips them
(`-LE slow`), CI runs everything.

Integration tests against the in-process mock (`tests/integration/`):

- closed loop, 32 streams, 5 s: prints/returns all percentiles, req/s, tok/s, error rate.
- `--rate 20 --mode poisson` against a *slow* mock: observed send rate 20 ± 1 req/s, and the
  schedule holds even though the mock cannot keep up.
- accuracy: mock TTFT 50 ms / ITL 10 ms at **100** streams -> exact median overhead (see 5,
  "Exact overhead") within 1 ms; the test prints the exact and the histogram value. The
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
   and restart the server (or clear its cache) between the runs. *Revised 2026-12-13:* random
   seeds are drawn below 2^53 - 100 (`kRandomSeedLimit`), so that every seed a run or sweep uses is
   below 2^53: TOML integers are signed 64-bit (half of all 64-bit seeds made `config.toml`
   invalid TOML for strict parsers), and JSON readers that use doubles (JavaScript, jq) rounded
   99.95% of them. `--seed` still takes any 64-bit value, with a warning (`seed_warning()`).

## 8. Phase-2 hooks

| Phase-2 item | Where it plugs in |
|---|---|
| Burst arrivals, trace replay | new `ArrivalProcess` implementations |
| TGI native adapter | new `BackendAdapter` |
| `--record-tokens` (planned, phase 2): per-token timestamps in `raw.jsonl` | `WorkerRecorder`, filled where `Worker` records ITL gaps |
| HTML report with charts | built in 0.5.0, see [section 10](#10-html-report-reporthtml): an `HtmlReporter` plus `tokstress report <dir>` |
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

## 10. HTML report (`report.html`)

Status: **implemented for 0.5.0** (design approved 2026-12-13, built in six reviewed steps). Spec:
[html-report.md](html-report.md). The decisions taken in review are listed in 10.14; where they
changed the spec, or the build differs from the first design, this section says so.

### 10.1 Where it runs, and how 3.1-3.4 of the spec hold

```
Engine::run()                                  (unchanged up to here)
  workers joined -> records merged -> Aggregator -> RunSummary
  reporter.on_finish(summary, records)         MultiReporter, in this order:
      StdoutTableReporter, JsonSummaryReporter, JsonlRawReporter, CsvReporter,
      HtmlReporter                             <- new, always last
main: run_sweep, after each level (OnStep)     the level's run has fully ended; the next not started:
      write_sweep_page(so_far, cfg, false)     <- new: the sweep page, rewritten
main: run_sweep, at the end                    after the sweep table and sweep.json/.csv:
      write_sweep_page(result, cfg, true)      <- the final sweep page
```

- **After the run (3.1).** `HtmlReporter` is a `Reporter` whose only work is in `on_finish()`, which
  `Engine::run()` calls after the workers are joined, the records merged, `RunSummary` computed and,
  because `make_run_reporter()` adds it last, after `summary.json`, `raw.jsonl` and `report.csv` are
  written. It reads `RunSummary` and the records through `const` references and changes neither, so
  nothing it does can reach a written value, a duration or a rate. In a sweep, a level's page is
  written by that level's `HtmlReporter` when its `Engine::run()` has fully ended, and the sweep page
  is rewritten in the `OnStep` callback, before `SweepRunner` starts the next level: the gap between
  two levels is part of no measurement, so neither page can affect one. The final sweep page is
  written once more after `write_sweep_files()`.
- **No hot-path change (3.2).** Nothing in `Worker`, `net`, `sse`, the adapters or `RequestRecord`
  changes. Three things outside the hot path do: (1) `Engine` stores two values it already computes
  in `RunSummary`, `window_start` (t0 + warm-up, a `TimePoint`) and `window` (the measured duration,
  shortened on abort), as members that `summary.json` does not write; (2) `RecordField`'s value
  function takes a small context with `window_start`, so `t_ms` can be computed (10.2); (3) the ITL
  histogram's bins are kept in `RunSummary` (10.6). The overhead benchmark and the accuracy tests are
  rerun as in the 0.4.0 pre-release check before the feature is done.
- **A failed report never fails the run (3.4).** `HtmlReporter::on_finish()` catches every
  exception (including `std::bad_alloc`), prints one line, `tokstress: warning: <path> not
  written: <reason>`, and returns. It writes `report.html.tmp` and renames it, so a failure never
  leaves half a page; the temporary file is removed on failure. It runs last, so nothing after it
  depends on it. The sweep page uses the same function and the same rule. The exit code is decided
  from `RunSummary` / `SweepResult` exactly as today, never from the report.
- **Memory (3.7).** The report reads the records in place (`std::span`); it never copies them. Its own
  memory is the time buckets and histogram bins (10.4, 10.5): at most ~11 MB for 1,000 buckets,
  whatever the number of requests.

### 10.2 The `t_ms` field and the records the report reads

`t_ms` = `scheduled - window_start` in ms, full precision, negative for warm-up requests; appended
to `kRecordFields`, with `end_ms` after it, so they are the last CSV columns and new keys in
`raw.jsonl`. `RecordField`'s value function takes a `RecordContext` with `window_start`; when that
is unknown (the epoch: a `RunSummary` that did not come from `Engine::run()`) both fields are left
out rather than written relative to the clock's epoch.

The report does **not** read `RequestRecord` directly. Both paths, the end of a run and
`tokstress report <dir>`, first turn each request into the same `ReportRecord` of millisecond
offsets, built from the same `kRecordFields` values that `raw.jsonl` writes. The page built from
memory and the page rebuilt from the files are then computed from identical numbers, so they are
byte-identical (a test checks it). Because `raw.jsonl` writes doubles in their shortest exact form,
nothing is lost on the way through the file.

| `ReportRecord` | From |
|---|---|
| scheduled | `t_ms` |
| sent | `t_ms + schedule_delay_ms + connection_wait_ms` (exact: that is how `schedule_delay` is defined) |
| completed | `end_ms` (below) |
| ttft, tpot, e2e | `ttft_ms`, `tpot_ms`, `e2e_ms` (successful requests only, as today) |
| error, http_status, finish_reason, output_tokens, warmup, truncated | as named |

**`end_ms`, a second new field (D2; the spec allowed one).** The timelines need every request's
completion time, and before this only successful requests had one in the files (`e2e_ms` is empty
for failures, which is right for a latency). Without it, a page rebuilt from files could not place
errors by completion time, nor count failed requests in flight (a timed-out request is in flight for
the whole timeout), and would differ from the page written at the end of the run. So `end_ms` =
`completed - window_start` in ms, for every request that completed, successful or not (empty for
truncated ones). The CSV's last two columns are `t_ms`, `end_ms`; nothing before them moves. Like
`t_ms`, the value is already in memory.

### 10.3 Embedded data (`report_schema_version` 1)

One JSON object in `<script type="application/json" id="tokstress-data">`. Columnar arrays keep it
small. Every optional part is `null` when it does not apply, and the page shows "no data" with the
reason for it.

```jsonc
{
  "report_schema_version": 1,
  "kind": "run",                         // or "sweep" (below)
  "generated_at": "2026-12-13T10:15:00Z", // the only value that differs between two builds
  "generator": "tokstress 0.5.0",         // the tokstress that built the page
  "run": {
    "tokstress_version": "0.5.0",         // the tokstress that ran it (config.toml's header)
    "platform": "macOS arm64",            // from summary.json; null for older results (D3)
    "url": "...", "model": "...", "backend": "openai_chat",
    "mode": "closed_loop", "concurrency": 8, "rate_per_s": null,
    "duration_s": 30, "warmup_s": 5, "workers": 8,
    "seed": "123", "seed_random": true,  // a string: JavaScript numbers lose 64-bit seeds
    "slo": {"ttft_ms": 500, "tpot_ms": null, "e2e_ms": null},
    "sweep_step": {"step": 3, "level": 4, "sweep_page": "../report.html"}   // or null
  },
  "verdict": [ {"level": "warning", "text": "..."}, {"level": "note", "text": "..."} ],
  "headline": {
    "successful_rps": 5.27, "output_tps": 287.4, "output_tps_estimated": false,
    "ttft_p50_ms": 60.1, "ttft_p99_ms": 87.6, "tpot_p50_ms": 13.0,
    "goodput": null, "error_rate": 0.0, "cached_prompt_share": 0.427
  },
  "timeline": {                          // only {"reason": ...} when there is none: "no_times"
                                         // (results without t_ms), "no_records" (no raw.jsonl),
                                         // "no_requests"
    "bucket_s": 1, "start_s": -5, "warmup_end_s": 0, "measure_end_s": 30,
    "abort_s": null, "end_s": 31,
    "t_s":         [-5, -4, ...],          // bucket starts
    "requests":    [...],                  // scheduled in the bucket (all, warm-up included)
    "latency_samples": [...],              // successful requests among them: decides p50/p90/p99
    "ttft_p50_ms": [...], "ttft_p90_ms": [...], "ttft_p99_ms": [...],  // by scheduled time;
    "e2e_p50_ms":  [...], "e2e_p90_ms":  [...], "e2e_p99_ms":  [...],  // null = too few samples (D7)
    "tpot_p50_ms": [...],
    "successful_rps": [...], "output_tps": [...],  // by completion time
    "in_flight":   [...],                  // time-weighted mean, sent -> completed
    "errors":      {"ttft_timeout": [...], "connect_refused": [...]}  // kinds present only
  },
  "distributions": {                     // measured requests only, as the summary
    "ttft": {"bins": [[lo_ms, hi_ms, count], ...], "p50_ms": .., "p90_ms": .., "p99_ms": ..},
    "tpot": {...}, "e2e": {...},
    "itl":  {...}                          // from summary.json's itl_bins; percentiles only for
                                           // older results (D4)
  },
  "outcomes": {
    "total": 158, "succeeded": 158, "truncated": 0, "timed_out": 0, "retries": 0,
    "errors_by_kind": {}, "http_errors_by_status": {},
    "finish_reasons": {"stop": 50, "length": 108, "other": 0, "unknown": 0}
  },
  "client_health": {                     // "status": "ok", "note" or "saturated"
    "schedule_delay":  {"p50_ms": .., "p99_ms": .., "status": "ok"},
    "connection_wait": {"p50_ms": .., "p99_ms": .., "pool_p50_ms": .., "waits": 0, "status": "ok"},
    "connect_turn_wait": {"p50_ms": .., "p99_ms": .., "status": "ok"},
    "prepare_waits":   {"count": 0, "total_ms": 0, "longest_ms": 0,
                        "worst_worker_blocked_share": 0, "status": "ok"}
  },
  "config_toml": "..."                    // the run's config.toml, verbatim
}
```

A sweep page has `"kind": "sweep"`, the same `generated_at`, `generator`, `run` (the sweep's base
settings) and `config_toml`, and instead of the run parts:

```jsonc
"sweep": {
  "level_name": "concurrency", "levels": [1, 2, 4, 8, 16, 32], "log_x": true,
  "knee_basis": "slo", "min_goodput": 0.9, "plateau": null,
  "stop_reason": "below_goodput", "conclusion": ["knee: concurrency 4 ...", "..."],
  "knee": 2, "peak_throughput": 3,         // indexes into steps, or null
  "complete": true,                        // false on the pages written while the sweep runs (D10)
  "steps": [ {"level": 1, "successful_rps": .., "output_tps": .., "ttft_p50_ms": ..,
              "ttft_p99_ms": .., "tpot_p50_ms": .., "error_rate": .., "goodput": ..,
              "passed": true, "client_saturated": false, "verdict": "passed",
              "page": "step-01-c1/report.html"} ]
}
```

- **Texts are computed in C++, never in the page.** The verdict lines, the sweep conclusion and the
  step verdicts come from the same functions as the terminal (`format_summary()`'s notes and
  warnings, `format_sweep_table()`'s conclusion, `not_found_hint()`), refactored so that the
  terminal output stays byte-identical (its tests do not change). The page and the terminal can
  then never say different things. Remedies use the platform the page is built on.
- **Numbers.** Headline, distribution markers and the sweep table carry the `RunSummary` values at
  full precision, and the page rounds them like the stdout table (ms to 2 decimals, req/s to 2,
  tok/s to 1, shares to 1 decimal of a percent; `toFixed` and fmt both round the exact binary value,
  so they agree). Timeline and histogram values are rounded to 1 us (3 decimals of a ms) to keep
  the file small.
- **`log_x`** is true when every level is twice the one before (sweeps written as `1:64:x2`).
- **Links.** Level pages are linked by their directory name relative to the sweep directory
  (`step-01-c1/report.html`), not by `output_dir` as stored in `sweep.json` (which is relative to
  where the sweep was started), so the folder can be moved or zipped.

### 10.4 Timelines: buckets

- **Span:** from the first scheduled request (the start of warm-up) to the last
  completion, which includes the drain. Warm-up is shaded and labelled, the drain is marked from
  `measure_end_s`, an abort with a vertical line at `abort_s`. Warm-up requests appear in the
  timelines (they are real traffic) but never in the headline numbers or the distributions,
  exactly as in the summary.
- **Bucket size** (revised after review of step 4): from the span and the number of requests.
  Sizes are 0.1, 0.2, 0.5, 1, 2, 5, 10, 20, 30, 60, 120, 300, 600, ... s; at most 1,000 buckets, and
  sub-second sizes only for spans shorter than 20 s (D6). Of those, the smallest that averages at
  least 20 requests per bucket, so that p50 and p90 have samples to come from; but if that leaves
  fewer than 10 buckets, the largest that still has 10 (a slow run would otherwise be two or three
  points). A minute of llama.cpp at ~5.5 req/s gets 5 s buckets (1 s gave ~5 requests each, so p90
  never showed); an hour at 1,000 req/s gets 5 s (the 1,000-point limit); a 10 s run with 100
  requests keeps 10 points of 1 s. The chart captions state the size ("each point is 5 s").
- **Which time a request belongs to** (confirms the spec): latencies (TTFT, E2E, TPOT) by
  **scheduled** time, "what a request sent at t experienced"; successful req/s, output tok/s and
  errors by **completion** time, "what came back during t". The captions say so.
- **Per-bucket percentiles** come from a fixed log-spaced histogram per bucket and measure: 32 bins
  per factor of 2 from 10 us to 1.2 h (920 bins), so a percentile is within 1.1% of the exact value
  (the page says "approximate"). Three measures x 1,000 buckets x 920 bins x 4 bytes = 11 MB at most;
  a bucket's bins are allocated only when it has a sample.
- **Which percentiles are plotted (D7):** per bucket, p50 when it has at least 1 successful
  request, p90 with at least 10, p99 only with at least 100. Below that the value is `null` and the
  line has a gap there, not a point; each chart's caption says so ("p90 needs 10 requests in a
  bucket, p99 100: gaps mean fewer"). A percentile with no point at all in a chart is left out of it, legend
  included, and the caption says why ("p99 is not shown: it needs 100 requests in a point, and no
  point had that many"). TTFT and E2E get all three lines, TPOT p50 only, as the spec
  asks. The headline tiles keep the whole run's p99 from `RunSummary`.
- **The verdict strip** (10.3) also says when goodput is below `--sweep-min-goodput` (default 90%):
  "92.5% of requests missed an SLO (TTFT 500 ms): goodput 7.50% is below 90%". With no warning or
  note at all it says "No client or data-quality warnings", not that nothing needs reading with care.
- **In flight:** each request that was sent adds `overlap(sent, completed) / bucket` to every bucket
  it overlaps: the time-weighted mean number of requests on the wire, exact, in O(buckets) memory and
  O(requests x buckets spanned) time. A truncated request (never completed) counts until the end of
  the timeline. Requests that never got a connection are not in flight; they show as errors.
- **Two passes over the records:** the first finds the span (so the bucket size), the second fills
  the buckets. From files that means reading `raw.jsonl` twice, streaming, one line at a time.

### 10.5 Distributions: bins

TTFT, TPOT and E2E over the measured successful requests, as in the summary. Log-spaced bins over
the smallest to the largest value: 8 per factor of 2, or fewer (4, 2, 1) when the range would need
more than 200 bins, so there are **at most 200 bins** whatever the range; empty bins at both ends are
dropped. The bin edges are powers of 2^(1/8) ms, so the same value always lands in the same bin.
Bin indexes and edges are computed without `log2`/`exp2` (`frexp` and a table of the 32 constants
2^(j/32), `stats/log_bins.hpp`), so they have the same bits on every platform and the golden files
of the tests hold on macOS and Linux alike. p50, p90 and p99 are marked with the **summary's** values, not values
re-estimated from bins, so the markers match the headline and the terminal. ITL comes from the
merged HdrHistogram, iterated into the same kind of bins (10.6).

### 10.6 The ITL histogram (spec section 5)

The reporters see only ITL percentiles today: the merged HdrHistogram exists inside `Engine::run()`
but is not passed on. Either way it has to reach the report through `RunSummary`.

**Decided (D4, option a):** `Aggregator` also turns the merged ITL HdrHistogram into bins by the
rule of 10.5 (at most 200, however fine the HdrHistogram's own resolution) into
`RunSummary::itl_bins`, and `summary.json` writes them as `"itl_bins": [[lo_ms, hi_ms, count], ...]`
(a few KB). A page rebuilt from files is then identical to the original. Older results (schema <= 6)
get the ITL percentiles only, with a note.

**`summary.json` schema 7 (D3)** adds four keys and changes no others: `itl_bins`,
`tokstress_version` (the version that ran), `platform` (`macOS arm64`, `Linux x86_64`, ...; recorded
nowhere before) and `measured_s` (the time the rates are over: the duration, or less after an abort;
added in review of step 3a so that a page rebuilt from files marks the abort like the original). The rebuilt page's header reads them; for older results the version comes from
`config.toml`'s first line and the platform is shown as unknown. `sweep.json` embeds each step's
`summary.json` object, so it gains them too; its own schema stays 1, as its own fields do not change.

### 10.7 Chart code: hand-written SVG (D5)

| | Hand-written SVG | uPlot 1.6 (MIT) | Chart.js 4 (MIT) |
|---|---|---|---|
| Size | 45 KB of our own JS, unminified (built: `charts.js` 20 KB, `report.js` 25 KB; first estimated at 25-35 KB) | ~50 KB minified | ~200 KB minified: over the 60 KB limit |
| Output | SVG: vector, sharp when printed, styled by CSS variables (dark mode, print) | canvas: printed as a bitmap, colours set from JS | canvas |
| Charts needed | line, step histogram, stacked bars, log x, reference lines, shaded ranges, tooltips | all, tooltips via a plugin | all |
| Vendoring | none | pinned copy + licence in the repo | same |
| Text | real `<text>` elements: selectable, read by screen readers | drawn pixels | drawn pixels |

The page needs a few chart types with at most ~1,000 points each, so a library's generality buys
little, and SVG serves printing, dark mode and accessibility better than canvas. **Three chart
types only (D5):** line (timelines, sweep charts), bar (errors over time, stacked by kind; counts by
kind and status) and histogram (distributions; bars on a log x axis). They share one axis module
(linear and log scales, nice ticks, units in the titles), one tooltip and one "show as table"
implementation. Anything else the spec lists is drawn with these: reference lines (SLO, min
goodput) and shaded ranges (warm-up, drain) are axis features, the knee a marked point. Cost: 908
lines of JavaScript of our own (estimated at 800), tested through the browser test (10.12). Colours: an 8-colour palette that colour-vision-deficient readers
can tell apart (Okabe-Ito), a light and a dark variant, plus line styles (solid, dashed, dotted) where
lines can be confused; p50 solid, p99 dashed throughout.

### 10.8 Files and build-time embedding

```
src/report/html/template.html   the page, with markers <!--tokstress:style-->,
                                <!--tokstress:script-->, <!--tokstress:data-->, <!--tokstress:csp-->
src/report/html/report.css
src/report/html/charts.js       the shared SVG chart module: axes, tooltip, "show as table"
src/report/html/report.js       page logic; reads the data, never fetches
cmake/embed_files.cmake         cmake -P script: files -> generated header
```

The page's one `<script>` is `charts.js` and `report.js`, joined with a newline; the CSP hash covers
exactly that text. A CMake `add_custom_command` runs `cmake -P cmake/embed_files.cmake`, which reads each file with
`file(READ ... HEX)` and writes `${CMAKE_BINARY_DIR}/generated/tokstress/html_assets.hpp` with
`inline constexpr unsigned char[]` arrays and their sizes. No new tool (no `xxd`, no Python at build
time), no raw-string delimiter or length limits, and the header is regenerated when a file changes
(`DEPENDS`). Without a JS minifier the files are embedded as written; the binary grows by about their
size, 53 KB (template, CSS and both scripts). A page is that plus its data: 64 KB for a minute at
~5 req/s, 125 KB for 1 million requests over an hour, built in 185 ms (`BM_ReportDataOneHour`;
spec 3.7: 1.5 MB and 2 s).

### 10.9 Escaping and Content-Security-Policy (spec 3.6)

The spec's escape list reads "(`<` etc.)", its text was lost; meant is: in the serialized JSON,
`<`, `>`, `&`, U+2028 and U+2029 are written as `\u003c`, `\u003e`, `\u0026`, `\u2028`, `\u2029`.
These characters can occur only inside JSON strings, so replacing them in the output of
`nlohmann::json::dump()` is exact, and `JSON.parse` restores the original strings. No `</script`
can then appear in the data block. The page writes text only with `textContent` or created elements,
never `innerHTML`, `document.write`, `eval` or string event handlers. The `config.toml` text is data
like the rest. The API key is never in `RunConfig`'s file form (`config_file()`), and a test checks
that a key set in the environment appears nowhere in the page.

The exact policy, in a `<meta http-equiv="Content-Security-Policy">` tag:

```
default-src 'none'; script-src 'sha256-<page script>'; style-src 'sha256-<style>';
img-src data:; base-uri 'none'; form-action 'none'
```

- The hashes cover the page's script (`charts.js` and `report.js`, joined) and `report.css` exactly.
  They are computed when a page is rendered, with OpenSSL's `EVP_Digest` and `EVP_EncodeBlock`
  (already linked), because CMake has SHA-256 but no base64. The
  JSON block is not executed, so `script-src` does not apply to it.
- No `'unsafe-inline'`: the page uses no `style="..."` attributes, only classes and SVG presentation
  attributes (`stroke`, `fill`), which CSP does not treat as styles.
- `img-src data:` is for `<link rel="icon" href="data:,">`, which stops browsers asking for a
  favicon (that request would break "no network requests").
- `connect-src` and every other source fall back to `'none'`: the page cannot load or send anything.
  The copy button uses `navigator.clipboard`, with selecting the text as the fallback where a
  `file://` page is not allowed the clipboard.

### 10.10 CLI, files and the `--no-html` rule

- **Default rule:** `report.html` is written wherever `summary.json` is, which today is every run and
  every sweep step: `--output-dir` defaults to `results`, so results are always written. A sweep
  also writes its own page in the sweep's `--output-dir`.
- **`--no-html`:** CLI11 switch `--html,!--no-html` like `--progress,!--no-progress` and
  `--prewarm,!--no-prewarm`, so the config-file key is `html = false`, consistent with the other
  switches, whose keys are the positive names.
- **stdout:** after a single run's table, `report: <dir>/report.html`. A sweep prints one line after
  its table: `report: <dir>/report.html (and one per level)`. Level pages and the sweep page's
  rewrites after each level print nothing, so the step lines stay as they are. On failure: the
  warning from 10.1 instead, once per page that failed.
- **Sweep pages while the sweep runs (D10).** After each level, its page exists and the sweep page
  is rewritten from the levels so far, with `"complete": false`: it shows the per-level table and
  charts and, in place of the conclusion, "sweep incomplete: N of M levels run" (the knee is decided
  only at the end, by `conclude()`). An interrupted sweep therefore still has a sweep page and every
  finished level's page, linked both ways. The final page replaces it at the end.
- **`tokstress report <results-dir>`:** handled before the run options are parsed: if the first
  argument is `report`, a separate small CLI11 app parses `report <dir>` (and `--help`), so the run
  command line is untouched and `report` cannot be mixed with run options. Exit codes: 0 written,
  1 cannot read or write, 2 usage. It prints `report: <path>` for each page written.

### 10.11 `tokstress report <dir>` (spec section 5)

| Directory | Result |
|---|---|
| has `sweep.json` | every level's page (its directories found by name next to `sweep.json`), then the sweep page |
| has `summary.json`, `raw.jsonl` with `t_ms` and `end_ms` | the full page, identical to the one written at the end of the run |
| `raw.jsonl` without `t_ms` (older results) | everything but the timelines; in their place "timelines need results from tokstress 0.5.0 or later" |
| no `raw.jsonl` | summary-only page: header, verdict, headline, outcomes, client health, settings |
| no `config.toml` | settings section says it is missing; the header uses what `summary.json` has |
| `schema_version` newer than this build knows, or unreadable `summary.json` | `error: ...` naming the file and version, exit 1, nothing written |

`RunSummary` is read back from `summary.json` by `summary_from_json()`, the inverse of
`summary_json()`, tested by a round trip (every time reads back to the same nanosecond). `RunConfig`
comes from `config.toml` through the CLI's own parser, which here skips keys it does not know (older
or newer files); without a `config.toml` the header says the server and model were not recorded,
rather than showing the defaults. Older results without `tokstress_version` take the version from
`config.toml`'s first line. An error kind this version does not know counts as `malformed_response`.
Every file is read and every page built before any is written, so an unreadable or too-new file
anywhere (one level of a sweep included) leaves no page at all.

A rebuilt page is identical to the one the run wrote but for its creation time; a test compares them
on a run whose requests queue for a connection, client health included. For that, schema 7 also has
`pool_wait` and `connect_turn_wait` (added after step 5), the two parts of `connection_wait`; with
them, no wait is reported as HdrHistogram's 1 ns floor any more: 0 when no request waited, and
the means summed exactly.

### 10.12 Browser test

A workflow of its own, `.github/workflows/report-browser.yml` (D8), runs on pushes to `main` and on
pull requests **only when the report code changes**: a path filter on `src/report/html/**`, the
report data model and renderer sources, `cmake/embed_files.cmake`, the report fixtures and the
workflow itself (plus `workflow_dispatch`). It builds tokstress, generates reports from the committed
fixtures with `tokstress report` (a run, an older run without `t_ms`, a summary-only run, a sweep
with its levels) plus the page of a run whose requests all fail (against a closed port, with
`--no-prewarm`), and opens each in headless Chromium, Firefox and WebKit with **Playwright for
Python** (pinned in a CI-only `requirements-ci.txt`; the browsers cached with `actions/cache`, keyed
by that file, so they are downloaded only when the version changes; vcpkg cached as in the other
jobs). The check is `tools/check_report_pages.py`, which also runs by hand. Each page is opened in
light mode at desktop width and in dark mode at phone width. It fails on any console message of level
error or warning, any request (with CSP `default-src 'none'` a request also shows as a CSP
violation), any uncaught exception, a missing `data-rendered="ok"` marker that the page script sets
when every section has rendered, a chart whose "Show as table" is empty, or a relative link to a
missing file. It uploads a full-length screenshot of each page and browser as an artifact.
What happens while the screenshot is taken does not count: Playwright injects a stylesheet for it,
which the page's CSP blocks, and WebKit reports that as a console error. The README's screenshot is
of a real run (llama.cpp, 60 s), rebuilt with `tokstress report`.

Playwright is a new CI dependency (about 300 MB of browsers when the cache is cold), chosen over the
runner's preinstalled Chrome because it covers all three engines of the acceptance criterion.
WebKit is not Safari: Safari itself is checked by hand on a Mac before each release (a line in the
release checklist in `packaging/README.md`).

### 10.13 Tests (spec section 10), and the step they belong to

| Step | Tests |
|---|---|
| 1 `t_ms` (and `end_ms`) | field values for warm-up, measured, truncated and never-sent requests; CSV columns unchanged before them; JSONL keys |
| 2 data model | golden JSON for: a short run (1 s buckets), a long synthetic run (bucket-size choice), warm-up and drain, an aborted run, an error-only run, no SLOs, no cache reporting; in-flight counts against a hand-computed case; bins and markers; memory path == file path |
| 3 page | escaping (mutation-checked: removing it must fail), CSP hashes match the embedded script and style, determinism (two builds differ only in `generated_at`), 1-million-record time and size against 3.7 (the benchmark, data and page) |
| 4 writing | `--no-html`, `html = false`, an unwritable directory (warning, exit code and `summary.json` unchanged), sweep links both ways |
| 5 `tokstress report` | the four fixture kinds, newer `schema_version` (of a run, a sweep and one sweep level), summary-only, no `config.toml`, a rebuilt page equal to the run's own, `summary.json` read back to the nanosecond |
| 6 browser | 10.12; determinism end to end (two `tokstress report` processes on the same files give byte-identical pages but for the timestamp, for a run, an older run and a sweep); the overhead benchmark and accuracy tests as in the 0.4.0 pre-release check |

The golden files of step 2 are in `tests/fixtures/report/`; the results directories of step 5, a
small run and sweep recorded against the mock server and variants derived from them, are in
`tests/fixtures/report_dirs/` (196 KB).

### 10.14 Decisions (review of 2026-12-13)

| | Decision |
|---|---|
| D1 | This is the 0.5.0 feature; 0.4.0 is released first from `main`. The baseline for 3.2 (overhead and accuracy) is 0.4.0. |
| D2 | `end_ms` is added after `t_ms`; they are the CSV's last two columns (10.2). |
| D3 | `summary.json` schema 7: `itl_bins` (at most ~200 log-spaced bins, whatever the HdrHistogram's resolution), `tokstress_version`, `platform` (10.6); `measured_s` added after step 3a. |
| D4 | ITL bins in `summary.json` (option a), so rebuilt pages match (10.6). |
| D5 | Hand-written SVG, limited to line, bar and histogram charts with shared axis, tooltip and table code (10.7). |
| D6 | Sub-second buckets (0.5, 0.2, 0.1 s) only for spans shorter than 20 s; since the review of step 4, the size also aims at 20 requests per bucket, keeping at least 10 points (10.4). |
| D7 | Changed from the proposal: per bucket, p50 from 1 request, p90 from 10, p99 from 100; otherwise a gap, explained in the caption. Headline tiles keep the run's p99 (10.4). |
| D8 | Playwright with Chromium, Firefox and WebKit in a workflow of its own, triggered only by report changes, browsers cached; Safari by hand before releases (10.12). |
| D9 | No JS/CSS linter hook for now. |
| D10 | Each level's page is written after that level's run has fully ended and before the next starts; the sweep page is rewritten after each level, so an interrupted sweep still has one (10.1, 10.10). |
