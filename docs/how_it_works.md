# How tokstress works (plain-English guide)

This is a no-jargon walkthrough of what tokstress actually does and how its pieces talk to each
other. If you already know async networking, read [design.md](design.md) instead - this document
trades precision for "does this make sense to someone who doesn't."

## The one-sentence version

tokstress pretends to be a bunch of impatient users typing questions into a chatbot at the same
time, and carefully times how long each word takes to come back.

## What vLLM (or any LLM server) actually does

You send it a question. It doesn't write the whole answer and then hand it to you - it writes the
answer one word (really, one **token**, which is sometimes a whole word and sometimes a word
fragment) at a time, and sends you each one the instant it's ready. That's why ChatGPT-style
interfaces show text appearing gradually instead of popping up all at once: the server really is
generating it gradually, and it streams each piece to you as it goes rather than making you wait
for the end.

"vLLM", "llama.cpp server", "TGI" etc. are all just different programs that do this same basic
thing - take a prompt, stream back tokens - using (mostly) the same wire format, the one OpenAI
made popular. tokstress doesn't care which one is on the other end; it just speaks that common
format.

## What "streaming" over SSE means, concretely

**SSE** stands for Server-Sent Events. Forget the acronym - here's what it is: it's one phone
call that stays open, where the server keeps talking in short bursts instead of hanging up after
each sentence. Compare that to the normal way web requests work (ask a question, get one
complete answer, hang up) - that would mean waiting for the entire response before seeing
anything, which is exactly what streaming avoids.

On the wire, it looks like this - the server sends lines like:

```
data: {"choices":[{"delta":{"content":"Hel"}}]}

data: {"choices":[{"delta":{"content":"lo"}}]}

data: [DONE]
```

Each `data: ...` line is one token (or a signal that it's done). The blank line after each one
marks "that's the end of this piece, here comes the next." tokstress reads these lines off the
network connection and, for each one, stamps the exact moment it arrived - that's the raw material
every metric tokstress reports is built from.

One annoying real-world detail: the network doesn't deliver these lines to tokstress in neat,
same-sized chunks. It might deliver half a line, then the rest of it plus the start of the next
one, in whatever size pieces happen to arrive. It's like getting a jigsaw puzzle shipped to you in
randomly-sized boxes - you can't assume a box boundary lines up with a puzzle-piece boundary. The
part of tokstress called the **SSE parser** exists purely to solve that: it remembers whatever
partial line it was given last time, glues it to the new bytes, and only ever hands a complete
line onward. It's been tested by literally cutting the same stream at every single possible byte
offset and checking it still reassembles identically every time.

## The cast of characters

Here's who does what, in the order they'd introduce themselves if tokstress were a team:

- **CLI** (`tokstress --url ... --concurrency 32 ...`) - reads what you typed, figures out the
  full set of settings (merging in a YAML file if you gave one), and hands that to the Engine.
- **Engine** - the foreman. Works out how many worker threads tokstress itself should use
  (`--workers`, default: one per CPU core, capped at 8), splits the requested load among them,
  builds everything each worker needs, starts them, watches the progress, and once they're all
  done, collects everyone's results into one final report.

  Two numbers are easy to confuse here:
  - **`--concurrency`** is what the *server* feels: how many questions are in flight at once,
    i.e. how many simulated users vLLM is serving (closed-loop mode only; open-loop uses
    `--rate`).
  - **`--workers`** is purely about *tokstress's own* horsepower: how many CPU threads send the
    requests, read the streamed bytes and timestamp every token. vLLM never sees this number.

  The engine divides the concurrency across the workers: `--concurrency 32` with 8 workers means
  each worker keeps 4 questions in flight. One worker can juggle many conversations at once (it
  waits on all of them asynchronously), so you don't need a thread per user. You only need more
  workers if tokstress itself can't keep up and starts stamping tokens late (watch
  `schedule_delay`).
- **Worker** - one of several identical, independent "lanes" of CPU work, each handling its share
  of the in-flight questions. Each worker has its own network connections and keeps its own
  tally; nothing is shared between workers while a test is running, specifically so they're never
  blocking each other or fighting over a shared lock.
- **Workload source** - decides *what* to ask. "Synthetic" makes up filler text of a size you
  configured; "jsonl" replays real questions from a file you provide.
- **Arrival process** - decides *when* to send the next question. More on this below - it's the
  single most important design decision in the whole project.
- **Backend adapter** - the translator. Knows how to phrase a request the way vLLM/OpenAI expects,
  and how to read its replies - "this chunk is a new word," "this chunk means we're done," "this
  chunk tells us how many tokens were used."
- **HTTP client / connection pool** - the thing that actually dials the phone (opens a TCP/TLS
  connection), says the request out loud, and listens for the reply. The "pool" part means it
  reuses an already-open line for the next question instead of hanging up and redialing every
  time, which would otherwise add delay that has nothing to do with the server being tested.
- **SSE parser** - as described above: turns a stream of raw, arbitrarily-chopped bytes into clean
  "here's one event" notifications.
- **Stats recorder** - the stopwatch-and-notebook. Every time something notable happens (first
  word arrived, whole answer finished), it writes down the timestamp.
- **Aggregator / reporters** - after the run, this takes every worker's notebook, does the math
  (percentiles, averages, success rates), and writes it out as a table on your screen plus three
  files (`summary.json`, `raw.jsonl`, `report.csv`).
- **Mock server** - a fake, fully-controllable stand-in for a real LLM server, used for testing.
  More on this below too.

## Walking through a single question, start to finish

1. The **arrival process** decides it's time to send question #47.
2. The **workload source** produces the actual text of question #47 (either made-up filler, or a
   real line from your dataset).
3. The **backend adapter** wraps that text into the JSON shape vLLM expects, something like
   `{"model": "...", "messages": [...], "stream": true}`.
4. The **connection pool** either reuses an already-open connection or opens a new one, and sends
   that request.
5. The stopwatch starts: the exact moment the request was *supposed* to be sent is recorded (not
   when it actually finished sending - more on why below).
6. The server starts streaming back `data: ...` lines. The **SSE parser** turns raw bytes into
   clean "here's one event" notifications as they arrive.
7. For each event, the **backend adapter** reads it and says "this one's a new word" or "this
   one's the usage summary" or "this one's [DONE]."
8. The **stats recorder** timestamps the first word (that's **TTFT** - time to first token), every
   word after that (that gives the typing rhythm, **ITL** - inter-token latency), and the final
   word (that's **E2E** - end to end).
9. Once `[DONE]` arrives, the connection goes back into the pool for reuse, and the worker is free
   to send the next question.
10. After every worker has done this hundreds or thousands of times, the **Aggregator** combines
    all the stopwatch readings into percentiles (p50, p90, p99) and the final report is printed
    and written to disk.

## "Closed loop" vs. "open loop": the most important idea here

Imagine a coffee shop. **Closed loop** means: as soon as one customer gets served, let the next
one in - so there's always exactly, say, 10 customers in the shop. If the barista suddenly gets
really slow, the line outside doesn't grow - fewer new customers come in per minute, automatically,
because nobody new gets let in until someone leaves. Measured from *outside*, it can look like
"things are fine, roughly the same number of people are being served" - even though every
individual customer is now waiting much longer. That hidden effect has a name: **coordinated
omission** - the measurement quietly omits exactly the slowdowns it should be catching, because
the test's own behavior adapts to hide them.

**Open loop** means: customers arrive on their own schedule - say, one every 6 seconds, like a
bus timetable - no matter what's happening inside. If the barista slows down, the line outside
visibly grows, and that's exactly what should happen: the test is telling the truth about how the
server is coping with real, independent demand. tokstress's `--mode poisson` and
`--mode constant_rate` are this kind of schedule-based, tell-the-truth testing; `--mode closed_loop`
is the simpler coffee-shop-with-a-fixed-headcount version, useful for basic capacity checks but
blind to this specific failure mode.

This is why tokstress times every question from when it was supposed to be sent, not from when it
actually got sent - if the test itself is running behind schedule (which it reports separately as
`schedule_delay`), that delay shows up in the results instead of vanishing.

## Why there's a fake server (the "mock")

Testing a load-testing tool against a real LLM server is awkward: you'd need an expensive GPU
machine, the server's exact timing would be unknown (so you couldn't check tokstress's numbers are
*correct*, only that it produced *some* numbers), and tests would be slow and flaky.

So tokstress ships with its own pretend server - one you can tell "wait exactly 50ms, then send 10
fake words 10ms apart, then hang up." Because tokstress knows exactly what the mock will do, it can
check its own measurements against ground truth: "I told the mock to take 50ms, did tokstress
*measure* 50ms?" That's how the whole test suite runs without a GPU, and how the "is this client
accurate" claims in the design doc are actually verified rather than just hoped for.

## What happens when something goes wrong

Real networks fail in several distinct ways, and tokstress tells them apart rather than lumping
every problem into one generic "error":

- **Nobody picks up** (connection refused) - the server isn't running or the address is wrong.
- **Busy signal / never connects** (connect timeout) - something's there but not responding to the
  initial handshake.
- **They pick up but never say anything** (first-byte timeout) - connected fine, but no reply ever
  starts arriving.
- **"Please hold"... forever** (TTFT timeout) - they acknowledged the question, but the first word of
  the answer (or of thinking out loud) never came in time.
- **"Sorry, wrong extension"** (HTTP 4xx/5xx) - the server actively responded with an error status.
- **The line was already dead** (no response) - the connection closed before a single byte of reply.
  If it was a reused connection the server had quietly hung up on, tokstress redials and asks once
  more, and counts that as a retry rather than an error.
- **Line drops mid-sentence** (mid-stream disconnect) - it was answering, then the connection just
  stopped.
- **They talk forever** (request timeout) - the answer was still going when tokstress ran out of
  patience and hung up. That was our decision, so it is never blamed on the server as a dropped line.
- **They hang up politely but too early** (incomplete stream) - the reply ended without the closing
  `[DONE]` or a finish reason, so it cannot be trusted as a full answer.

Every one of these gets counted and labeled by kind rather than crashing tokstress or silently
getting ignored - a run full of nothing but errors still finishes cleanly and tells you exactly
what kind of trouble every failed question ran into.

## Choosing concurrency and workers

There is no "ideal ratio" between the two, because they answer different questions:

- **`--concurrency` is your experiment.** It's the knob you turn to learn something about the
  *server*. The right value depends entirely on the model, the GPU, vLLM's own settings and your
  prompt/answer lengths.
- **`--workers` is your measuring equipment.** It only has to be *good enough* that tokstress is
  never the slowest thing in the room. Past that point, more workers change nothing.

So you decide them separately: first make sure the client keeps up, then sweep concurrency.

### Do I have enough workers?

What actually loads tokstress isn't the number of users, it's the **total rate of incoming
tokens**: concurrency × tokens per second per answer. Every token arrives as its own little SSE
event that has to be read, parsed and timestamped. This gets heavy when the model is small and
fast, concurrency is high, the endpoint is `https` (decryption costs CPU), or the machine running
tokstress is weak or shared with the server.

If tokstress can't keep up, the damage is quiet: tokens sit unread for a moment and get stamped
*late*, so TTFT and inter-token latency look worse than the server really is, and in closed-loop
mode the server also gets less load than you asked for. Three ways to check:

1. **The A/B test (the definitive one).** Run the same test twice, once with your usual workers
   and once with double (e.g. `--workers 4` vs. `--workers 8`), same concurrency, same seed.
   If TTFT, ITL and throughput come out the same (within run-to-run noise), you had enough
   workers. If the doubled run looks noticeably *faster*, the client was the bottleneck - keep the
   higher number and repeat the test until doubling stops helping.
2. **Watch `schedule_delay`.** It's in the stdout table and `summary.json`: how late each question
   was actually sent compared to when it should have been. Near zero means healthy; a p99 that
   grows during the run means tokstress is falling behind. It's the sharpest signal in open-loop
   mode (`--rate`), where every question has a planned send time. In closed-loop mode a question
   is "planned" the instant a slot frees up, so it mostly catches waiting for a connection - a
   low value there is necessary but not sufficient, which is why the A/B test is the real proof.
3. **Watch the CPU.** While a run is going, open `top`/Activity Monitor: if tokstress threads sit
   near 100% of a core each, the workers are saturated - add more.

Rules of thumb:

- The default (one worker per CPU core, capped at 8) is plenty for almost any single-GPU vLLM
  setup. A single worker juggles many streams at once; it does not need a thread per user.
- Keep `--concurrency` at least as large as `--workers`, otherwise some workers have nothing to do.
- For very large loads (thousands of streams, or very fast small models), raise `--workers` above
  8 and run tokstress on a different machine than vLLM so they don't fight over the same CPU.
- Once you've settled on a worker count, **keep it fixed** for a whole series of runs so the only
  thing changing between runs is the server load.

### Finding the right concurrency

Sweep it: run, for example, 1, 2, 4, 8, 16, 32, 64, 128 and plot the results. You'll typically
see:

- **Throughput** (output tokens/second) climbs, then flattens - the server's batch is full.
- **TTFT and ITL** stay roughly flat, then shoot up - questions are now queuing inside the server.

The sweet spot is usually the **knee**: the highest concurrency where throughput is still
growing *and* your p99 latencies still meet your targets. Setting `--slo-*` thresholds and
reading **goodput** turns this into a single number per run - pick the concurrency with the best
goodput. This is genuinely case-dependent: a small model on a big GPU with short prompts might
knee at 128+, while a large model with long prompts might knee at 8.

## A glossary, in plain English

| Term | What it really means |
|---|---|
| **Token** | Roughly a word, sometimes a word-fragment - the unit the server generates one at a time |
| **TTFT** | How long you wait before the *first* word shows up |
| **ITL** | How long you wait between each word *after* the first - the "typing speed" |
| **TPOT** | The average of all those inter-word gaps for one answer, as a single number |
| **E2E** | Total time from asking the question to the very last word |
| **schedule_delay** | How far behind its own plan the *test itself* is running - if this creeps up, tokstress is the bottleneck, not the server |
| **Goodput** | The share of questions that both succeeded *and* came back fast enough to count as "good" by your own standards (your `--slo-*` thresholds) |
| **Concurrency** | How many questions are in flight at once, i.e. how many simulated users the server sees (`--concurrency`) |
| **Workers** | How many CPU threads tokstress uses to drive that load; invisible to the server, split evenly across the concurrency (`--workers`) |
| **Warm-up** | The first few seconds of a run, deliberately excluded from the final numbers, because a server (and the test client) often need a moment to "get going" |
