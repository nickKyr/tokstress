# Spec: HTML report (`report.html`)

Status: **implemented in 0.5.0** (design approved 2026-12-13). The as-built summary is
[section 10 of design.md](design.md#10-html-report-reporthtml); this spec keeps the reasoning.

---

## 1. Goal

After a run finishes, tokstress writes one self-contained `report.html` next to `summary.json`:
a page a person can open in any browser, offline, to see how the server behaved over the run,
share it (email, ticket, chat) and screenshot it. A sweep gets a report of its own that compares
the levels and marks the knee.

Similar in purpose to Locust's downloadable HTML report, but with LLM serving metrics
(TTFT, TPOT, ITL, goodput) and tokstress's client-health and error information.

## 2. Non-goals

- **No live web UI.** Nothing is served, nothing updates during the run, no browser is opened.
- **No change to how or what tokstress measures.** The report only presents data tokstress
  already has at the end of a run.
- **No per-token recording.** No new data is collected on the hot path (see 3.2).
- No comparison of two separate runs on one page (possible later; keep the data model open to it).
- No PDF or image export from tokstress (browsers can print the page to PDF).

## 3. Hard constraints

### 3.1 Strictly after the run

The report is generated **after** the engine has stopped: worker threads joined, records
merged, `RunSummary` computed and the existing reports written. Generating it must not:
- start before the measurement window, drain and abort handling have finished,
- change any value in `summary.json`, `raw.jsonl`, `report.csv` or the stdout table,
- be counted in any duration, rate or latency.

### 3.2 No hot-path changes

No changes to the event loops, the HTTP client, the SSE parser, the adapters, timestamping or
the per-request record beyond what 3.3 allows. The **client-overhead benchmark**
(`benchmark/results/overhead.md`, paced 2,000 streams) and the accuracy tests must give the
same results as 0.4.0 within noise (rerun them as in the 0.4.0 pre-release check).

### 3.3 Data tokstress already has

The report uses only:
- the merged `RequestRecord`s (their timestamps, durations, tokens, errors, statuses),
- the merged histograms (ITL, schedule delay),
- `RunSummary`, `RunConfig`, and for sweeps the sweep result.

Timelines are computed afterwards from the request timestamps. A per-second **ITL** timeline is
out of scope, because it would need every token's time: use the per-request TPOT over time and
the ITL histogram instead.

**One permitted output addition:** today `raw.jsonl` and `report.csv` have no time-of-request
field, so `tokstress report <dir>` (section 5) could not rebuild timelines from files. Add one
field to the shared record field list: `t_ms` = the request's scheduled time relative to the
start of the measurement window (negative for warm-up requests), in ms, full precision like the
other times. It is appended **last** in the CSV, so column positions don't change. The value
already exists in memory; nothing new is measured. CHANGELOG: Added.

### 3.4 A failed report never fails the run

If the report can't be built or written (disk full, permissions, a bug), tokstress prints one
warning line and carries on. The exit code, `summary.json` and every other output are exactly
what they would have been without the report.

### 3.5 Self-contained and offline

One `.html` file. No CDN links, web fonts, external scripts, stylesheets, images or network
requests of any kind. It must work from a local disk, as an email attachment and from a file
share. Everything (data, styles, script, chart code) is inside the file.

### 3.6 Safe to open

The page shows text that came from the server or the user: model name, URL, error kinds,
finish reasons, `extra_body`, dataset paths. A malicious or broken server must not be able to
inject script into the report.
- Embed the data as JSON in `<script type="application/json" id="tokstress-data">`, with `<`,
  `>`, `&`, U+2028 and U+2029 escaped (`<` etc.), so no `</script>` can end the block.
- The page script reads it with `JSON.parse` and writes text only with `textContent` or by
  creating elements: never `innerHTML`, `document.write` or `eval` with data.
- A restrictive Content-Security-Policy `<meta>` tag (e.g. `default-src 'none'`, inline scripts
  and styles allowed via hashes or `'unsafe-inline'`, `img-src data:`). The design states the
  exact policy.
- The API key never appears in the report (it is never in `RunConfig` files today; keep it so).

### 3.7 Bounded size and time

- Size does not grow with the number of requests beyond a cap: timelines are aggregated into
  time buckets, histograms are pre-binned, and individual records are not embedded.
  - Target: under **1.5 MB** for a 1-hour run at 1,000 req/s; under **300 KB** for a typical
    1-minute run.
  - At most ~1,000 time buckets per timeline: longer runs use coarser buckets (1 s, 2 s, 5 s,
    10 s, …), and the page says which bucket size it uses.
- Generation time: under **2 s** for 1 million records on the development Mac (measure and
  report it). Memory: proportional to the number of buckets and bins, not a second copy of all
  records.

### 3.8 Deterministic

The same input gives byte-identical HTML, except for one generation timestamp. This makes
golden-file tests possible.

### 3.9 Portable

Works in current Chrome, Firefox and Safari (desktop), readable on a phone (single column),
prints legibly (light colours, charts not cut across pages where avoidable), follows the
system's light or dark mode (`prefers-color-scheme`).

## 4. CLI and files

| What | Behaviour |
|---|---|
| Default | Written automatically at the end of every run that writes `summary.json` (i.e. when `--output-dir` is set, or wherever results are written today). The design states the exact rule. |
| `--no-html` | Don't write it. Also a config-file key (`no-html = true` or `html = false`: the design chooses, consistent with other boolean options). |
| Single run | `<output-dir>/report.html` |
| Sweep | `<output-dir>/report.html` (the sweep page) and `<output-dir>/step-NN-<level>/report.html` (each level, as for a single run). The sweep page links to each level's page with relative links. |
| `tokstress report <results-dir>` | New subcommand: (re)builds the report(s) from files already on disk (section 5). Prints the path written. Exit codes: 0 written, 1 could not read or write, 2 usage error. |
| stdout | One line at the end: `report: <path>` (or the warning from 3.4). |

## 5. `tokstress report <results-dir>`

Builds the same page from files, for old results (e.g. the Kaggle runs) and for tests.
- A single-run directory: reads `summary.json`, `raw.jsonl` and `config.toml`.
- A sweep directory (has `sweep.json`): builds every level's page and the sweep page.
- **Older results:** results without `t_ms` (before this feature) still get a report: every
  section that doesn't need timelines, and a short note in place of the timelines saying they
  need tokstress ≥ 0.5.0. Results without `raw.jsonl` get a summary-only page.
- The ITL histogram exists in memory at the end of a run but not in the files today. The design
  decides between (a) also writing its bins into `summary.json` (schema bump), or (b) showing
  ITL percentiles only when rebuilding from files. State the choice.
- Unknown or newer `schema_version`: a clear error, no partial page.

## 6. Page content (single run), in this order

1. **Header:** "tokstress report", server URL, model, backend, mode and load (concurrency or
   rate), duration and warm-up, tokstress version, platform, generation time, run seed.
2. **Verdict strip:** the same warnings and notes the stdout table prints (client saturated
   with its causes and remedies, timeouts excluded, aborted, 404 hint, tokens estimated), so
   nobody reads the charts without seeing them.
3. **Headline numbers** (stat tiles): successful req/s, output tok/s, TTFT p50 and p99, TPOT p50,
   goodput (or "no SLOs set"), error rate, cached prompt share (or "not reported").
4. **Over time** (one chart per measure, shared time axis, warm-up shaded or marked):
   - TTFT p50 and p99 per bucket (SLO as a reference line when set),
   - E2E p50 and p99 per bucket,
   - TPOT p50 per bucket,
   - throughput per bucket (successful req/s; output tok/s as a separate chart, not a second
     axis),
   - requests in flight (computed from start and end times),
   - errors per bucket by kind (stacked or one line per kind present).
   Bucketing rule: by the request's **scheduled time** (the latency a request arriving at time t
   experienced); throughput and errors by **completion** time. The design confirms this and the
   page states it in a caption.
5. **Distributions:** TTFT, TPOT and E2E histograms (log-spaced bins), ITL histogram (from the
   merged HdrHistogram), with p50/p90/p99 marked.
6. **Errors and outcomes:** counts by error kind (all kinds present) and by HTTP status;
   finish reasons; truncated and timed-out counts.
7. **Client health:** schedule delay (p50/p99), connection wait, prepare waits, with a one-line
   explanation of what each means and whether it passed.
8. **Settings:** the run's `config.toml` as text (escaped), with a copy button.
9. **Footer:** how to read the page (one short paragraph), link to the tokstress README.

Every chart has a title, units, a one-line caption, hover tooltips and a "show as table" toggle
with the same numbers.

## 7. Page content (sweep)

1. Header as above, plus: levels, knee basis (SLO or plateau), min goodput / plateau threshold.
2. Verdict: the sweep's conclusion text (knee, the range the limit lies in, or "no knee found",
   stop reason, client-saturation causes).
3. Per-level table: level, req/s, tok/s, TTFT p50/p99, TPOT p50, error rate, goodput, passed,
   client saturated, link to the level's report. The knee row highlighted.
4. Charts over the levels (x = level; log scale when levels double):
   - output tok/s per level (the plateau),
   - TTFT p50 and p99 per level, with the SLO as a reference line,
   - goodput per level, with `--sweep-min-goodput` as a reference line.
   The knee is marked on every chart.

## 8. Chart and design rules

- One y-axis per chart; never two measures with different units on one chart.
- Percentiles as separate, labelled lines (or a band between p50 and p99), never as one
  averaged line.
- Colour never carries meaning alone: legends or direct labels, and distinct line styles where
  lines can be confused. Colours must stay distinguishable with common colour-vision
  deficiencies and work in both light and dark mode.
- Text contrast at least 4.5:1. Real `<button>` elements for toggles.
- Units in every axis title and tooltip (ms, req/s, tok/s).
- Numbers formatted like the stdout table (same rounding), so the page and the terminal agree.
- No decorative effects (gradients, shadows, animations).

**Chart code:** either a small embedded charting library or a small hand-written SVG renderer.
If a library: permissive licence (MIT/BSD), vendored in the repo at a pinned version with its
licence file, under ~60 KB minified, embedded into the binary at build time from the vendored
copy (no download during the build). The design compares the two and picks one.

**Build:** the HTML template, styles, page script and chart code live as ordinary files in the
repo (e.g. `src/report/html/`), so they can be read, linted and diffed; CMake embeds them into
the binary at build time (a generated header). The binary size increase is reported.

## 9. Data embedded in the page

One JSON object with a `report_schema_version`, containing: run metadata, the summary numbers
the page shows, timeline buckets, histogram bins, error and status counts, client-health
numbers, the config text; for sweeps, the per-level rows and the knee. The design defines the
schema. The page must be able to show "no data" cleanly for any optional part (no SLOs, no
cache reporting, no errors, no `t_ms`, aborted runs).

## 10. Tests

- **Data model:** unit tests that build the embedded JSON from fixed records and compare it to a
  golden file (timeline buckets, in-flight counts, histogram bins, bucket-size selection for
  short and long runs, warm-up handling, aborted runs, runs with only errors).
- **Escaping (mutation-checked):** a model name, URL, error text and `extra_body` containing
  `</script><script>alert(1)</script>`, `"`, `'`, `&`, U+2028 and non-ASCII text; the HTML must
  contain no unescaped `</script` inside the data block, and the parsed data must round-trip to
  the original strings. Removing the escaping must make the test fail.
- **Size and time:** a synthetic 1-million-record run stays within 3.7's limits; report the
  measured time and size.
- **Failure isolation:** an unwritable output directory gives the warning, and the exit code and
  `summary.json` are unchanged.
- **`tokstress report`:** on a committed small fixture of current results, on a fixture without
  `t_ms` (older results), on a sweep directory, and on a directory with a newer
  `schema_version` (clear error).
- **Determinism:** two builds of the same input differ only in the generation timestamp.
- **No measurement change:** the existing suite passes unchanged; the overhead benchmark and the
  accuracy tests as in the 0.4.0 pre-release check.
- **In a browser (design decides how):** open a generated report in a headless browser in CI
  and fail on any console error or failed request; optionally store a screenshot as a CI
  artifact. If that needs a new CI dependency, the design says which and why.

## 11. Documentation

- README: a "HTML report" section with a screenshot, what each section shows, `--no-html` and
  `tokstress report`.
- `docs/design.md`: a new section with the design (section 12) and the decisions.
- CHANGELOG under [Unreleased] → Added: the report, the subcommand, the `t_ms` field.
- Diagrams: add the report step to `architecture.puml` and `classes.puml`.

## 12. Process

1. **Design first, no code.** Write the design into `docs/design.md` (new section) covering:
   where generation is called and how 3.1–3.4 are guaranteed; the embedded data schema;
   bucketing and histogram binning; the chart-code choice (library vs hand-written, with sizes);
   how the template is embedded at build time; the CSP; the `--no-html` / default rule; the ITL
   choice from section 5; how the browser test runs; and a list of **open decisions** for me.
   Update the diagrams. Then **stop and wait for approval.**
2. After approval, implement in reviewable steps, each leaving all tests, pre-commit and the
   pre-push checks green, and stop after each for me to review and commit:
   1. `t_ms` in the record field list (CSV + JSONL) with tests.
   2. The report data model (JSON) with golden tests; no HTML yet.
   3. The HTML template, page script and charts, the build-time embedding, escaping and CSP.
   4. Writing it at the end of a run and of a sweep; `--no-html`; failure isolation.
   5. `tokstress report <dir>`.
   6. The browser test in CI, README with a screenshot, CHANGELOG, diagrams.
3. **Never commit, tag, push or publish.** I review and commit each step myself.
4. If anything in this spec conflicts with the code or turns out to be a bad idea, say so with
   the reason and a proposal, and wait.

## 13. Acceptance criteria

- [ ] A run with `--output-dir` writes `report.html`; `--no-html` writes none.
- [ ] A sweep writes the sweep page and one page per level, linked both ways.
- [ ] `tokstress report <dir>` rebuilds them from files, including older results (without
      timelines) and summary-only directories.
- [ ] The page works offline, makes no network requests, and shows no console errors in Chrome,
      Firefox and Safari.
- [ ] The escaping test passes and fails when the escaping is removed.
- [ ] Size and generation time are within 3.7 for the 1-million-record test.
- [ ] A failed report write leaves the exit code and all other outputs unchanged.
- [ ] Same input gives the same HTML except for the generation timestamp.
- [ ] The full test suite passes unchanged; overhead and accuracy results match 0.4.0 within
      noise.
- [ ] `raw.jsonl` and `report.csv` gain `t_ms` (CSV: last column); nothing else in them changes.
- [ ] README, `docs/design.md`, diagrams and CHANGELOG updated.
