/* tokstress report: builds the page from the embedded data (docs/design.md 10.3). Numbers are
   rounded as in the terminal's summary table, so the page and the terminal agree. */
"use strict";

(() => {
  const { html, lineChart, barChart, histogram } = TSCharts;
  const root = document.getElementById("report");

  const fixed = (v, digits) => (v === null || v === undefined ? null : Number(v).toFixed(digits));
  const ms = (v) => (v === null || v === undefined ? "n/a" : `${fixed(v, 2)} ms`);
  const seconds = (v) => `${Number(v.toFixed(3))} s`;
  const percent = (share, digits) => `${fixed(share * 100, digits)}%`;
  const count = (n) => Number(n).toLocaleString("en-US");
  /** A time for a log axis: 3 significant digits, ms or s. */
  const shortMs = (v) => (v >= 1000 ? `${Number((v / 1000).toPrecision(3))} s` : `${Number(v.toPrecision(3))} ms`);

  /** The report's time in the reader's time zone, with the zone named; the ISO text if unparsable. */
  function localTime(iso) {
    const date = new Date(iso);
    if (Number.isNaN(date.getTime())) return iso;
    return date.toLocaleString(undefined, {
      year: "numeric", month: "short", day: "numeric", hour: "2-digit", minute: "2-digit", second: "2-digit", timeZoneName: "short",
    });
  }

  function section(title, id) {
    const s = html("section", null, null, root);
    if (id) s.id = id;
    html("h2", null, title, s);
    return s;
  }

  /** A two-column table: [label, value] rows. */
  function keyValues(parent, rows, cls) {
    const table = html("table", `kv ${cls || ""}`, null, parent);
    const body = html("tbody", null, null, table);
    for (const [label, value] of rows) {
      const tr = html("tr", null, null, body);
      html("th", null, label, tr);
      html("td", null, value, tr);
    }
    return table;
  }

  // ------------------------------------------------------------------ header, verdict, tiles

  function loadText(run) {
    return run.mode === "closed_loop"
      ? `closed loop, concurrency ${run.concurrency}`
      : `${run.mode.replace("_", " ")}, ${run.rate_per_s} req/s`;
  }

  function header(data, extraRows) {
    const run = data.run;
    const head = html("header", null, null, root);
    html("h1", null, data.kind === "sweep" ? "tokstress sweep report" : "tokstress report", head);
    const rows = [
      ["Server", run.url],
      ["Model", run.model],
      ["Backend", run.backend],
      ...(data.kind === "sweep" ? [] : [["Load", loadText(run)]]),
      ...extraRows,
      ["Duration", run.warmup_s > 0
        ? `${seconds(run.duration_s)} after ${seconds(run.warmup_s)} of warm-up${data.kind === "sweep" ? ", per level" : ""}`
        : `${seconds(run.duration_s)}${data.kind === "sweep" ? " per level" : ""}`],
      ["Seed", run.seed === null ? "n/a" : `${run.seed}${run.seed_random ? " (random)" : ""}${data.kind === "sweep" ? ", plus the level's index for each level" : ""}`],
      ["Ran with", [run.tokstress_version ? `tokstress ${run.tokstress_version}` : "tokstress (version not recorded)",
        run.platform ? `on ${run.platform}` : null].filter(Boolean).join(" ")],
      ["Report", `${localTime(data.generated_at)} by ${data.generator}`],
    ];
    if (run.sweep_step) {
      rows.splice(3, 0, ["Sweep level", `${run.sweep_step.level} (step ${run.sweep_step.step})`]);
    }
    const dl = html("dl", "meta", null, head);
    for (const [label, value] of rows) {
      html("dt", null, label, dl);
      html("dd", null, value, dl);
    }
    if (run.sweep_step) {
      const back = html("p", null, null, head);
      const link = html("a", null, "Back to the sweep", back);
      link.href = run.sweep_step.sweep_page;
    }
    document.title = `${data.kind === "sweep" ? "tokstress sweep" : "tokstress report"}: ${run.model}`;
  }

  function verdict(items, emptyText) {
    const list = html("ul", "verdict", null, root);
    list.setAttribute("aria-label", "Warnings and notes");
    if (items.length === 0) {
      html("li", "note", emptyText, list);
      return;
    }
    for (const item of items) {
      const li = html("li", item.level, null, list);
      html("span", "level", item.level === "warning" ? "Warning" : "Note", li);
      li.appendChild(document.createTextNode(item.text));
    }
  }

  function tiles(data) {
    const h = data.headline;
    const box = html("div", "tiles", null, root);
    const tile = (label, value, unit, none) => {
      const t = html("div", "tile", null, box);
      html("div", "label", label, t);
      const v = html("div", null, null, t);
      if (value === null) {
        html("span", "none", none || "n/a", v);
      } else {
        html("span", "value", value, v);
        if (unit) html("span", "unit", unit, v);
      }
    };
    tile("Successful requests", fixed(h.successful_rps, 2), "req/s");
    tile("Output tokens", fixed(h.output_tps, 1), h.output_tps_estimated ? "tok/s (est.)" : "tok/s");
    tile("TTFT p50", fixed(h.ttft_p50_ms, 2), "ms", "no successful requests");
    tile("TTFT p99", fixed(h.ttft_p99_ms, 2), "ms", "no successful requests");
    tile("TPOT p50", fixed(h.tpot_p50_ms, 2), "ms", "no multi-token responses");
    tile("Goodput", h.goodput === null ? null : percent(h.goodput, 2), null, "no SLOs set");
    tile("Error rate", percent(h.error_rate, 2));
    tile("Cached prompt share", h.cached_prompt_share === null ? null : percent(h.cached_prompt_share, 1), null, "not reported by the server");
  }

  // ------------------------------------------------------------------ over time

  const NO_TIMELINE = {
    no_times: "Timelines need results from tokstress 0.5.0 or later (raw.jsonl with t_ms and end_ms).",
    no_records: "Timelines need raw.jsonl, which is not there.",
    no_requests: "No request was sent, so there is nothing to show over time.",
  };

  function overTime(data) {
    const s = section("Over time", "over-time");
    const t = data.timeline;
    if (!t.t_s) {
      html("p", "nodata", NO_TIMELINE[t.reason] || "No timeline.", s);
      return;
    }
    const step = t.bucket_s;
    const each = `each point is ${seconds(step)}`;
    const bands = [];
    if (t.start_s < t.warmup_end_s) bands.push({ from: t.start_s, to: t.warmup_end_s, label: "warm-up" });
    if (t.end_s > t.measure_end_s) bands.push({ from: t.measure_end_s, to: t.end_s, label: "drain" });
    const markers = t.abort_s === null ? [] : [{ x: t.abort_s, label: "aborted" }];
    const x = { start: t.t_s, step, title: "time since the measurement started (s)", format: seconds };
    const samples = t.latency_samples;
    const gap = (min) => (bucket) => (samples[bucket] === 0
      ? "no successful request scheduled here"
      : `no point: ${samples[bucket]} ${samples[bucket] === 1 ? "request" : "requests"}, fewer than ${min}`);
    const MIN = { p50: 1, p90: 10, p99: 100 };
    const percentile = (name, values, cls, dash) => ({ name, values, cls, dash, min: MIN[name], gap: gap(MIN[name]) });
    // p90 and p99 left out of a chart entirely: say why, so their absence is not a mystery.
    const missing = (series) => {
      const names = series.map((s) => s.name);
      const mins = series.map((s) => s.min);
      const and = (list) => (list.length > 1 ? `${list.slice(0, -1).join(", ")} and ${list[list.length - 1]}` : list[0]);
      return `${and(names)} ${names.length > 1 ? "are" : "is"} not shown: ${names.length > 1 ? "they need" : "it needs"} ` +
        `${and(mins.map(String))} requests in a point, and no point had that many.`;
    };
    const slo = data.run.slo;
    const percentileCaption = "Per point the values are approximate (within 1%); p90 needs 10 requests in a point and " +
      "p99 100, so gaps mean fewer. The numbers at the top are exact, over the whole measured run.";
    const latency = (title, key, sloMs, what) => lineChart(s, {
      title, yTitle: `${key.toUpperCase()} (ms)`, unit: "ms", x, bands, markers,
      series: [
        percentile("p50", t[`${key}_p50_ms`], 0, ""),
        percentile("p90", t[`${key}_p90_ms`], 1, "dot"),
        percentile("p99", t[`${key}_p99_ms`], 2, "dash"),
      ],
      missing,
      refLines: sloMs === null ? [] : [{ y: sloMs, label: `SLO ${fixed(sloMs, 0)} ms` }],
      format: ms, formatNumber: (v) => fixed(v, 2),
      emptyText: "No successful request, so no latencies.",
      caption: `By when each request was scheduled, ${each}: ${what} ${percentileCaption}`,
    });

    latency("Time to first token", "ttft", slo.ttft_ms, "what a request sent then waited for its first token.");
    latency("End-to-end latency", "e2e", slo.e2e_ms, "how long a request sent then took to complete.");
    lineChart(s, {
      title: "Time per output token", yTitle: "TPOT (ms)", unit: "ms", x, bands, markers,
      series: [{ name: "p50", values: t.tpot_p50_ms, cls: 0, dash: "", gap: () => "no successful request with two or more tokens scheduled here" }],
      refLines: slo.tpot_ms === null ? [] : [{ y: slo.tpot_ms, label: `SLO ${fixed(slo.tpot_ms, 0)} ms` }],
      format: ms, formatNumber: (v) => fixed(v, 2),
      emptyText: "No successful request with two or more tokens.",
      caption: `By when each request was scheduled, ${each}: how fast its tokens streamed once the first had come (p50, approximate within 1%).`,
    });
    lineChart(s, {
      title: "Successful requests per second", yTitle: "req/s", unit: "req/s", x, bands, markers,
      series: [{ name: "successful", values: t.successful_rps, cls: 3, dash: "" }], zeroIsEmpty: true,
      format: (v) => `${fixed(v, 2)} req/s`, formatNumber: (v) => fixed(v, 2),
      emptyText: "No request succeeded.",
      caption: `By when each request completed, ${each}: what came back during that time.`,
    });
    lineChart(s, {
      title: "Output tokens per second", yTitle: "tok/s", unit: "tok/s", x, bands, markers,
      series: [{ name: "output tokens", values: t.output_tps, cls: 4, dash: "" }], zeroIsEmpty: true,
      format: (v) => `${fixed(v, 1)} tok/s`, formatNumber: (v) => fixed(v, 1),
      emptyText: "No request succeeded.",
      caption: `Tokens of the successful requests that completed in each point, ${each}.`,
    });
    lineChart(s, {
      title: "Requests in flight", yTitle: "requests", unit: "requests", x, bands, markers,
      series: [{ name: "in flight", values: t.in_flight, cls: 0, dash: "" }],
      format: (v) => `${fixed(v, 2)} requests`, formatNumber: (v) => fixed(v, 2),
      emptyText: "No request was sent.",
      caption: `The mean number of requests sent and not yet complete, ${each}. Requests still running when the run ended count until its end.` +
        (data.run.mode === "closed_loop"
          ? ` In closed loop each finished request is replaced at once, so this stays at the concurrency (${data.run.concurrency}) until the drain; a dip below it means requests were not being sent, for example after failures.`
          : ""),
    });
    const kinds = Object.keys(t.errors);
    barChart(s, {
      title: "Errors", yTitle: "errors", unit: "errors", x, bands, markers,
      series: kinds.map((kind, i) => ({ name: kind, values: t.errors[kind], cls: i % 8 })),
      format: (v) => count(v),
      emptyText: "No request failed.",
      caption: `Failed requests by kind, by when they completed, ${each}. Warm-up requests are included.`,
    });
  }

  // ------------------------------------------------------------------ distributions

  function distributions(data) {
    const s = section("Distributions", "distributions");
    const intro = html("p", "muted", "Measured requests only, as the numbers at the top; log-spaced bins, so each bar " +
      "covers the same ratio of times. The lines mark the run's exact p50, p90 and p99.", s);
    intro.className = "muted intro";
    const d = data.distributions;
    const one = (title, key, what, countName) => {
      const dist = d[key];
      histogram(s, {
        title, xTitle: `${key.toUpperCase()} (ms, log scale)`, unit: "ms", bins: dist.bins, countName,
        marks: [
          { value: dist.p50_ms, label: `p50 ${ms(dist.p50_ms)}` },
          { value: dist.p90_ms, label: `p90 ${ms(dist.p90_ms)}` },
          { value: dist.p99_ms, label: `p99 ${ms(dist.p99_ms)}` },
        ],
        format: shortMs,
        empty: dist.bins === null
          ? (dist.count > 0 ? `Only the percentiles are known for these results: p50 ${ms(dist.p50_ms)}, p90 ${ms(dist.p90_ms)}, p99 ${ms(dist.p99_ms)}.`
            : "Needs raw.jsonl, which is not there.")
          : null,
        emptyText: "No successful request.",
        caption: `${what} ${count(dist.count)} ${countName}.`,
      });
    };
    one("Time to first token", "ttft", "TTFT of every measured successful request:", "requests");
    one("Time per output token", "tpot", "TPOT of every measured successful request with two or more tokens:", "requests");
    one("End-to-end latency", "e2e", "E2E of every measured successful request:", "requests");
    one("Inter-token latency", "itl", "Every gap between two tokens of a measured successful request:", "gaps");
  }

  // ------------------------------------------------------------------ outcomes, client health, settings

  function outcomes(data) {
    const s = section("Errors and outcomes", "outcomes");
    const o = data.outcomes;
    keyValues(s, [
      ["Measured requests", count(o.total)],
      ["Succeeded", count(o.succeeded)],
      ["Failed", count(o.total - o.succeeded - o.truncated)],
      ["Timed out (excluded from the latencies)", count(o.timed_out)],
      ["Truncated (still running at the end)", count(o.truncated)],
      ["Retried after a stale connection", count(o.retries)],
    ]);
    const kinds = Object.entries(o.errors_by_kind);
    html("h3", null, "Errors by kind", s);
    if (kinds.length === 0) {
      html("p", "nodata", "No request failed.", s);
    } else {
      keyValues(s, kinds.map(([kind, n]) => [kind, count(n)]));
    }
    const statuses = Object.entries(o.http_errors_by_status);
    if (statuses.length > 0) {
      html("h3", null, "HTTP errors by status", s);
      keyValues(s, statuses.map(([status, n]) => [status, count(n)]));
    }
    html("h3", null, "How successful requests ended", s);
    const f = o.finish_reasons;
    keyValues(s, [
      ["Hit the length limit (max_tokens)", count(f.length)],
      ["Stopped early (end of text or a stop sequence)", count(f.stop)],
      ["Another reason", count(f.other)],
      ["Unknown (no finish_reason or usage)", count(f.unknown)],
    ]);
  }

  const STATUS = { ok: "ok", note: "note", saturated: "client saturated" };

  function clientHealth(data) {
    const s = section("Client health", "client-health");
    html("p", "muted intro", "Whether tokstress itself kept up: if it did not, part of what the charts show is the client, not the server.", s);
    const c = data.client_health;
    const rows = [
      ["Schedule delay", c.schedule_delay.status, `p50 ${ms(c.schedule_delay.p50_ms)}, p99 ${ms(c.schedule_delay.p99_ms)}`,
        "How late requests were sent, after any wait for a connection. Above 1 ms (p50) the client is saturated."],
      ["Waiting for a connection", c.connection_wait.status,
        c.connection_wait.waits > 0 ? `${count(c.connection_wait.waits)} requests waited; p50 ${ms(c.connection_wait.p50_ms)}, p99 ${ms(c.connection_wait.p99_ms)}` : "no request waited",
        "Time queued for one of the --max-connections (p50 of that part: " + ms(c.connection_wait.pool_p50_ms) +
          "), plus the wait for a turn to connect. Included in TTFT and E2E."],
      ["Waiting for a turn to connect", c.connect_turn_wait.status,
        `p50 ${ms(c.connect_turn_wait.p50_ms)}, p99 ${ms(c.connect_turn_wait.p99_ms)}`,
        "The --connect-concurrency part of it. Above 1 ms (p50) the client is saturated."],
      ["Waiting for requests to be prepared", c.prepare_waits.status,
        c.prepare_waits.count > 0
          ? `${count(c.prepare_waits.count)} waits, ${ms(c.prepare_waits.total_ms)} in total, the longest ${ms(c.prepare_waits.longest_ms)}; the worst worker was blocked for ${percent(c.prepare_waits.worst_worker_blocked_share, 1)} of the run`
          : "no request had to wait",
        "A worker waiting for its next request delays all its streams. Above 1% of the run the client is saturated."],
    ];
    const table = html("table", "health", null, s);
    const head = html("tr", null, null, html("thead", null, null, table));
    ["", "Status", "Measured", "What it means"].forEach((h) => html("th", null, h, head));
    const body = html("tbody", null, null, table);
    for (const [name, status, value, meaning] of rows) {
      const tr = html("tr", null, null, body);
      html("th", null, name, tr);
      html("span", `status ${status}`, STATUS[status], html("td", null, null, tr));
      html("td", null, value, tr);
      html("td", "muted", meaning, tr);
    }
  }

  function settings(data) {
    const s = section("Settings", "settings");
    if (data.config_toml === null) {
      html("p", "nodata", "The run's config.toml is not there.", s);
      return;
    }
    html("p", "muted intro", `The ${data.kind === "sweep" ? "sweep's" : "run's"} config.toml: tokstress --config with it ` +
      `repeats the ${data.kind === "sweep" ? "sweep" : "run"}. The API key is never in it.`, s);
    const button = html("button", null, "Copy", s);
    button.type = "button";
    const details = html("details", "settings", null, s);
    html("summary", null, `Show the settings (${data.config_toml.split("\n").length} lines)`, details);
    const pre = html("pre", "config", data.config_toml, details);
    button.addEventListener("click", () => {
      const done = (text) => { button.textContent = text; setTimeout(() => { button.textContent = "Copy"; }, 2000); };
      const selectText = () => {
        const range = document.createRange();
        range.selectNodeContents(pre);
        const selection = window.getSelection();
        selection.removeAllRanges();
        selection.addRange(range);
        done("Selected: press Ctrl+C or Cmd+C");
      };
      if (navigator.clipboard && window.isSecureContext) {
        navigator.clipboard.writeText(data.config_toml).then(() => done("Copied"), selectText);
      } else {
        selectText();
      }
    });
  }

  function footer(data) {
    const f = html("footer", null, null, root);
    f.appendChild(document.createTextNode(data.kind === "sweep"
      ? "Each level is a complete run with its own report (linked in the table). A level passes on the criterion above; " +
        "the knee is the last level that passed, and the server's limit lies between it and the next. See the "
      : "Times are measured from when each request was scheduled, so client-side waiting is included. Warm-up requests " +
        "appear in the charts over time but not in the numbers at the top. See the "));
    const a = html("a", null, "tokstress README", f);
    a.href = data.kind === "sweep"
      ? "https://github.com/nickKyr/tokstress#sweep-mode-finding-the-knee"
      : "https://github.com/nickKyr/tokstress#how-to-read-the-metrics";
    f.appendChild(document.createTextNode("."));
  }

  // ------------------------------------------------------------------ sweep page

  function sweepPage(data) {
    const sw = data.sweep;
    const levelText = (v) => `${Number(v.toPrecision(6))}`;
    const criterion = sw.knee_basis === "slo" ? `goodput >= ${percent(sw.min_goodput, 0)} against the SLOs`
      : sw.knee_basis === "throughput" ? `output tok/s grows by >= ${percent(sw.plateau, 0)} per level (no SLOs set)`
        : "none: every level runs, there is no knee";
    header(data, [
      ["Levels", `${sw.level_name} ${sw.levels.map(levelText).join(", ")}`],
      ["Mode", data.run.mode.replace("_", " ")],
      ["Criterion", criterion],
    ]);
    const lines = sw.conclusion.map((text) => ({ level: sw.complete ? "note" : "warning", text }));
    verdict(lines, "No conclusion.");

    const s = section("Levels", "levels");
    if (!sw.complete) {
      html("p", "nodata", `This sweep is still running, or was interrupted: ${sw.steps.length} of ${sw.levels.length} levels ran. ` +
        "The knee is decided when it ends.", s);
    }
    if (sw.steps.length === 0) {
      html("p", "nodata", sw.complete ? "No level ran: the first one could not start (see the conclusion above)."
        : "No level has finished yet.", s);
      return;
    }
    const wrap = html("div", "table-wrap", null, s);
    const table = html("table", "levels", null, wrap);
    const head = html("tr", null, null, html("thead", null, null, table));
    [sw.level_name, "req/s", "tok/s", "TTFT p50", "TTFT p99", "TPOT p50", "errors", "goodput", "result", "report"]
      .forEach((h) => html("th", null, h, head));
    const body = html("tbody", null, null, table);
    sw.steps.forEach((step, i) => {
      const tr = html("tr", i === sw.knee ? "knee-row" : null, null, body);
      html("td", null, levelText(step.level), tr);
      html("td", null, fixed(step.successful_rps, 2), tr);
      html("td", null, fixed(step.output_tps, 1), tr);
      html("td", null, ms(step.ttft_p50_ms), tr);
      html("td", null, ms(step.ttft_p99_ms), tr);
      html("td", null, ms(step.tpot_p50_ms), tr);
      html("td", null, percent(step.error_rate, 1), tr);
      html("td", null, step.goodput === null ? "n/a" : percent(step.goodput, 1), tr);
      const marks = [step.verdict];
      if (i === sw.knee) marks.push("knee");
      if (i === sw.peak_throughput) marks.push("peak tok/s");
      html("td", "verdict-cell", marks.join(", "), tr);
      const link = html("a", null, "report", html("td", null, null, tr));
      link.href = step.page;
    });
    const notRun = sw.levels.slice(sw.steps.length);
    if (notRun.length > 0) {
      html("p", "muted", `Not run: ${notRun.map(levelText).join(", ")}.`, s);
    }

    const c = section("Over the levels", "over-levels");
    const xs = sw.steps.map((st) => st.level);
    const x = { points: xs, log: sw.log_x, title: `${sw.level_name}${sw.log_x ? " (log scale)" : ""}`, format: (v) => `${sw.level_name} ${levelText(v)}`, tickFormat: levelText };
    const highlight = sw.knee === null ? null : { index: sw.knee, label: "knee" };
    const noKnee = sw.knee === null ? " There is no knee to mark." : " The knee is ringed.";
    lineChart(c, {
      title: "Output tokens per second", yTitle: "tok/s", unit: "tok/s", x, highlight,
      series: [{ name: "output tok/s", values: sw.steps.map((st) => st.output_tps), cls: 4, dash: "" }],
      format: (v) => `${fixed(v, 1)} tok/s`, formatNumber: (v) => fixed(v, 1),
      caption: `Throughput at each level: where it stops growing, more load only adds queueing.${noKnee}`,
    });
    const slo = data.run.slo.ttft_ms;
    lineChart(c, {
      title: "Time to first token", yTitle: "TTFT (ms)", unit: "ms", x, highlight,
      series: [
        { name: "p50", values: sw.steps.map((st) => st.ttft_p50_ms), cls: 0, dash: "", gap: () => "no successful request" },
        { name: "p99", values: sw.steps.map((st) => st.ttft_p99_ms), cls: 2, dash: "dash", gap: () => "no successful request" },
      ],
      refLines: slo === null ? [] : [{ y: slo, label: `SLO ${fixed(slo, 0)} ms` }],
      format: ms, formatNumber: (v) => fixed(v, 2),
      caption: `TTFT p50 and p99 of each level's measured run.${noKnee}`,
    });
    lineChart(c, {
      title: "Goodput", yTitle: "goodput (%)", unit: "%", x, highlight,
      series: [{ name: "goodput", values: sw.steps.map((st) => (st.goodput === null ? null : st.goodput * 100)), cls: 3, dash: "" }],
      refLines: sw.min_goodput === null ? [] : [{ y: sw.min_goodput * 100, label: `min goodput ${percent(sw.min_goodput, 0)}` }],
      format: (v) => `${fixed(v, 1)}%`, formatNumber: (v) => fixed(v, 1),
      emptyText: "No SLOs set, so no goodput: the knee is judged by throughput.",
      caption: `The share of each level's requests that met every SLO.${noKnee}`,
    });
  }

  // ------------------------------------------------------------------ the page

  function runPage(data) {
    header(data, []);
    verdict(data.verdict, "No client or data-quality warnings.");
    tiles(data);
    overTime(data);
    distributions(data);
    outcomes(data);
    clientHealth(data);
    settings(data);
    footer(data);
  }

  try {
    const data = JSON.parse(document.getElementById("tokstress-data").textContent);
    root.replaceChildren();
    if (data.kind === "sweep") {
      sweepPage(data);
      settings(data);
      footer(data);
    } else {
      runPage(data);
    }
    document.body.dataset.rendered = "ok";
  } catch (error) {
    root.replaceChildren();
    html("p", "nodata", `This report could not be shown: ${error && error.message ? error.message : error}`, root);
    document.body.dataset.rendered = "error";
  }
})();
