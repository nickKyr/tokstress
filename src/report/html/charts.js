/* tokstress report: a small SVG chart module shared by every chart on the page (docs/design.md
   10.7). Three kinds only: line, bar (stacked) and histogram, sharing one frame (axes with nice
   ticks, linear or log x), one tooltip and one "show as table". Text is only ever set with
   textContent; nothing is fetched. */
"use strict";

const TSCharts = (() => {
  const SVG = "http://www.w3.org/2000/svg";

  function svg(name, attrs, parent) {
    const node = document.createElementNS(SVG, name);
    for (const [key, value] of Object.entries(attrs || {})) {
      node.setAttribute(key, String(value));
    }
    if (parent) parent.appendChild(node);
    return node;
  }

  /** An HTML element with an optional class and text. */
  function html(tag, cls, text, parent) {
    const node = document.createElement(tag);
    if (cls) node.className = cls;
    if (text !== undefined && text !== null) node.textContent = String(text);
    if (parent) parent.appendChild(node);
    return node;
  }

  /** About `count` round values covering [lo, hi]: steps of 1, 2 or 5 times a power of 10. */
  function ticks(lo, hi, count) {
    const span = hi - lo;
    if (!(span > 0)) return [lo];
    const raw = span / Math.max(1, count);
    const power = Math.pow(10, Math.floor(Math.log10(raw)));
    const step = [1, 2, 5, 10].map((m) => m * power).find((s) => s >= raw) || 10 * power;
    const out = [];
    for (let v = Math.ceil(lo / step) * step; v <= hi + step * 1e-9; v += step) {
      out.push(Math.abs(v) < step * 1e-9 ? 0 : v);
    }
    return out;
  }

  /**
   * Ticks for a log axis: 1, 2, 5 times powers of 10, thinned to about `count`. A range of less than
   * a decade gets every integer multiple (1-9) too, and a very narrow one linear ticks, so that
   * there are always at least three.
   */
  function logTicks(lo, hi, count) {
    const multiples = (ms) => {
      const out = [];
      for (let e = Math.floor(Math.log10(lo)); e <= Math.ceil(Math.log10(hi)); e++) {
        for (const m of ms) {
          const v = m * Math.pow(10, e);
          if (v >= lo * 0.999 && v <= hi * 1.001) out.push(v);
        }
      }
      return out;
    };
    let out = multiples([1, 2, 5]);
    if (out.length < 3) out = multiples([1, 2, 3, 4, 5, 6, 7, 8, 9]);
    if (out.length < 3) return ticks(lo, hi, Math.min(count, 5)).filter((v) => v > 0);
    if (out.length <= count) return out;
    const decades = out.filter((v) => Math.abs(Math.log10(v) - Math.round(Math.log10(v))) < 1e-9);
    return decades.length >= 2 ? decades : out.filter((_, i) => i % Math.ceil(out.length / count) === 0);
  }

  function scale(d0, d1, r0, r1, log) {
    if (log) {
      const a = Math.log(d0);
      const k = (r1 - r0) / (Math.log(d1) - a || 1);
      return (v) => r0 + (Math.log(v) - a) * k;
    }
    const k = d1 === d0 ? 0 : (r1 - r0) / (d1 - d0);
    return (v) => r0 + (v - d0) * k;
  }

  /** Short tick labels: as few decimals as the values need. */
  function tickLabel(v, values) {
    if (values.length > 1 && values.every((t) => t > 0) && values[values.length - 1] / values[0] > 2.5) {
      return v >= 1 ? String(Number(v.toPrecision(3))) : String(Number(v.toPrecision(2)));
    }
    const step = values.length > 1 ? Math.abs(values[1] - values[0]) : 1;
    const decimals = step >= 1 ? 0 : Math.min(3, Math.ceil(-Math.log10(step) - 1e-9));
    return v.toFixed(decimals);
  }

  /**
   * The parts every chart has: title, legend, plot area, tooltip, caption and the table toggle.
   * `drawPlot(plot, tooltip)` draws the SVG and is called again on resize; `tableRows()` gives
   * [header, ...rows] for the table. With `spec.empty` set, the plot is a "no data" note.
   */
  function figure(parent, spec, drawPlot, tableRows) {
    const fig = html("figure", "chart", null, parent);
    html("h3", null, spec.title, fig);
    if (spec.empty) {
      html("p", "nodata", spec.empty, fig);
      if (spec.caption) html("figcaption", null, spec.caption, fig);
      return fig;
    }
    if (spec.legend && spec.legend.length > 0) {
      const legend = html("div", "legend", null, fig);
      for (const item of spec.legend) {
        const span = html("span", null, null, legend);
        const sample = svg("svg", { viewBox: "0 0 28 10", "aria-hidden": "true" }, span);
        if (item.bar) {
          svg("rect", { x: 6, y: 0, width: 16, height: 10, class: `bar b${item.cls}` }, sample);
        } else {
          svg("line", { x1: 0, y1: 5, x2: 28, y2: 5, class: `series s${item.cls} ${item.dash || ""}` }, sample);
        }
        span.appendChild(document.createTextNode(item.name));
      }
    }
    const plot = html("div", "plot", null, fig);
    const tooltip = html("div", "tooltip", null, plot);
    tooltip.hidden = true;
    if (spec.caption) html("figcaption", null, spec.caption, fig);

    const controls = html("div", null, null, fig);
    const toggle = html("button", null, "Show as table", controls);
    toggle.type = "button";
    toggle.setAttribute("aria-expanded", "false");
    let table = null;
    toggle.addEventListener("click", () => {
      if (!table) table = buildTable(fig, tableRows());
      const show = table.hidden;
      table.hidden = !show;
      toggle.textContent = show ? "Hide table" : "Show as table";
      toggle.setAttribute("aria-expanded", String(show));
    });

    const draw = () => {
      const old = plot.querySelector("svg");
      if (old) old.remove();
      drawPlot(plot, tooltip);
    };
    draw();
    let pending = 0;
    window.addEventListener("resize", () => {
      clearTimeout(pending);
      pending = setTimeout(draw, 150);
    });
    return fig;
  }

  function buildTable(fig, rows) {
    const wrap = html("div", "table-wrap", null, fig);
    wrap.hidden = true;
    const table = html("table", null, null, wrap);
    const head = html("tr", null, null, html("thead", null, null, table));
    rows[0].forEach((h) => html("th", null, h, head));
    const body = html("tbody", null, null, table);
    rows.slice(1).forEach((r) => {
      const row = html("tr", null, null, body);
      r.forEach((cell) => html("td", null, cell, row));
    });
    return wrap;
  }

  /**
   * The SVG with its axes. `f.x` = { lo, hi, log, title }, `f.y` = { hi, title }, bands, refLines,
   * markers as in lineChart. Returns the scales and the frame, for the chart to draw into.
   */
  function frame(plot, f) {
    const width = Math.max(300, Math.round(plot.clientWidth || 800));
    const height = f.height || (width < 520 ? 220 : 300);
    const m = { left: 58, right: 16, top: 14, bottom: 40 };
    const x = scale(f.x.lo, f.x.hi, m.left, width - m.right, f.x.log);
    const y = scale(0, f.y.hi, height - m.bottom, m.top, false);
    const root = svg("svg", { viewBox: `0 0 ${width} ${height}`, width, height, role: "img", "aria-label": f.title });
    plot.insertBefore(root, plot.firstChild);

    for (const band of f.bands || []) {
      const from = Math.max(band.from, f.x.lo);
      const to = Math.min(band.to, f.x.hi);
      if (!(to > from)) continue;
      const g = svg("g", { class: "band" }, root);
      svg("rect", { x: x(from), y: m.top, width: x(to) - x(from), height: height - m.top - m.bottom }, g);
      // Inside the band, from its left edge; at the right edge of the plot, from its right.
      const room = width - m.right - x(from) > 60;
      const label = svg("text", { x: room ? x(from) + 4 : x(to) - 4, y: m.top + 12, "text-anchor": room ? "start" : "end" }, g);
      label.textContent = band.label;
    }

    const yTicks = ticks(0, f.y.hi, 5);
    const grid = svg("g", { class: "grid" }, root);
    const axis = svg("g", { class: "axis" }, root);
    for (const v of yTicks) {
      svg("line", { x1: m.left, x2: width - m.right, y1: y(v), y2: y(v) }, grid);
      const t = svg("text", { x: m.left - 6, y: y(v) + 4, "text-anchor": "end" }, axis);
      t.textContent = tickLabel(v, yTicks);
    }
    const xTicks = f.x.values || (f.x.log ? logTicks(f.x.lo, f.x.hi, Math.max(3, Math.floor(width / 70)))
      : ticks(f.x.lo, f.x.hi, Math.max(3, Math.floor(width / 90))));
    svg("line", { x1: m.left, x2: width - m.right, y1: height - m.bottom, y2: height - m.bottom }, axis);
    for (const v of xTicks) {
      svg("line", { x1: x(v), x2: x(v), y1: height - m.bottom, y2: height - m.bottom + 4 }, axis);
      const t = svg("text", { x: x(v), y: height - m.bottom + 16, "text-anchor": "middle" }, axis);
      t.textContent = f.x.tickFormat ? f.x.tickFormat(v) : tickLabel(v, xTicks);
    }
    const xTitle = svg("text", { x: (m.left + width - m.right) / 2, y: height - 4, "text-anchor": "middle" }, axis);
    xTitle.textContent = f.x.title;
    const yTitle = svg("text", { x: -(m.top + height - m.bottom) / 2, y: 14, transform: "rotate(-90)", "text-anchor": "middle" }, axis);
    yTitle.textContent = f.y.title;

    for (const ref of f.refLines || []) {
      const g = svg("g", { class: "refline" }, root);
      svg("line", { x1: m.left, x2: width - m.right, y1: y(ref.y), y2: y(ref.y) }, g);
      const t = svg("text", { x: width - m.right - 4, y: y(ref.y) - 4, "text-anchor": "end" }, g);
      t.textContent = ref.label;
    }
    for (const mark of f.markers || []) {
      if (mark.x < f.x.lo || mark.x > f.x.hi) continue;
      const g = svg("g", { class: `refline ${mark.cls || ""}` }, root);
      svg("line", { x1: x(mark.x), x2: x(mark.x), y1: m.top + (mark.row || 0) * 13, y2: height - m.bottom }, g);
      const right = x(mark.x) > (m.left + width - m.right) / 2;
      const t = svg("text", {
        x: x(mark.x) + (right ? -4 : 4), y: m.top + 10 + (mark.row || 0) * 13, "text-anchor": right ? "end" : "start",
      }, g);
      t.textContent = mark.label;
    }
    return { root, x, y, m, width, height };
  }

  /** A tooltip and guide line driven by the pointer over the plot area. `at(px)` -> { x, lines }. */
  function hover(fr, tooltip, at) {
    const { root, m, width, height } = fr;
    const guide = svg("line", { class: "guide", y1: m.top, y2: height - m.bottom, visibility: "hidden" }, root);
    const overlay = svg("rect", {
      x: m.left, y: m.top, width: width - m.left - m.right, height: height - m.top - m.bottom, fill: "transparent",
    }, root);
    const show = (event) => {
      const box = root.getBoundingClientRect();
      const px = ((event.clientX - box.left) / box.width) * width;
      const hit = at(px);
      if (!hit) return;
      guide.setAttribute("x1", hit.x);
      guide.setAttribute("x2", hit.x);
      guide.setAttribute("visibility", "visible");
      tooltip.replaceChildren();
      hit.lines.forEach((line, i) => html("div", i === 0 ? "t" : null, line, tooltip));
      tooltip.hidden = false;
      const left = (hit.x / width) * box.width;
      const flip = left > box.width * 0.6;
      tooltip.style.left = flip ? "" : `${left + 12}px`;
      tooltip.style.right = flip ? `${box.width - left + 12}px` : "";
      tooltip.style.top = "8px";
    };
    overlay.addEventListener("pointermove", show);
    overlay.addEventListener("pointerdown", show);
    overlay.addEventListener("pointerleave", () => {
      tooltip.hidden = true;
      guide.setAttribute("visibility", "hidden");
    });
  }

  function maxOf(arrays, extra) {
    let hi = 0;
    arrays.forEach((a) => a.forEach((v) => { if (v !== null && v > hi) hi = v; }));
    (extra || []).forEach((v) => { if (v > hi) hi = v; });
    return hi > 0 ? hi * 1.08 : 1;
  }

  const hasValues = (series) => series.some((s) => s.values.some((v) => v !== null));

  /**
   * A line chart, over time buckets or over points.
   *   spec.x: buckets { start: [...], step, title, format } or points { points: [...], log, title, format }
   *   spec.series: [{ name, values (null = gap), cls: 0-4, dash: "" | "dash" | "dot" }]
   *   spec.bands, spec.refLines: [{ y, label }], spec.markers: [{ x, label }]
   *   spec.highlight: { index, label }: a marked point (the knee), on every series
   *   spec.unit, spec.yTitle, spec.format(v) (tooltip), spec.formatNumber(v) (table),
   *   series[k].gap(i): why a point is missing; spec.missing(series): why whole series are left
   *   out; spec.zeroIsEmpty: all zeros means no data
   */
  function lineChart(parent, spec) {
    // A series with no point at all is left out, legend included; `spec.missing(series)` says why,
    // after the caption.
    const shown = spec.series.filter((s) => s.values.some((v) => v !== null));
    const missing = spec.series.filter((s) => !shown.includes(s));
    if (shown.length > 0 && missing.length > 0 && spec.missing) {
      spec.caption = `${spec.caption} ${spec.missing(missing)}`;
    }
    if (shown.length > 0) spec.series = shown;
    const buckets = !spec.x.points;
    const xs = buckets ? spec.x.start : spec.x.points;
    const n = xs.length;
    // `zeroIsEmpty`: a series of zeros only (no successful request) says so instead of a flat line.
    const nothing = !hasValues(spec.series) ||
      (spec.zeroIsEmpty && spec.series.every((s) => s.values.every((v) => v === null || v === 0)));
    if (!spec.empty && (n === 0 || nothing)) spec.empty = spec.emptyText || "No data for this chart.";
    const at = (i) => (buckets ? xs[i] + spec.x.step / 2 : xs[i]);
    const label = (i) => (buckets ? `${spec.x.format(xs[i])} to ${spec.x.format(xs[i] + spec.x.step)}` : spec.x.format(xs[i]));
    spec.legend = spec.series.map((s) => ({ name: s.name, cls: s.cls, dash: s.dash }));
    return figure(parent, spec, (plot, tooltip) => {
      const lo = buckets ? xs[0] : (spec.x.log ? xs[0] / 1.15 : xs[0] - (xs[n - 1] - xs[0]) * 0.04 || xs[0] - 1);
      const hi = buckets ? xs[n - 1] + spec.x.step : (spec.x.log ? xs[n - 1] * 1.15 : xs[n - 1] + (xs[n - 1] - xs[0]) * 0.04 || xs[0] + 1);
      const fr = frame(plot, {
        title: spec.title, x: { lo, hi, log: spec.x.log, title: spec.x.title, values: buckets ? null : xs, tickFormat: buckets ? null : spec.x.tickFormat },
        y: { hi: maxOf(spec.series.map((s) => s.values), (spec.refLines || []).map((r) => r.y)), title: spec.yTitle },
        bands: spec.bands, refLines: spec.refLines, markers: spec.markers,
      });
      const { root, x, y } = fr;
      spec.series.forEach((s) => {
        let d = "";
        s.values.forEach((v, i) => {
          if (v === null) return;
          const joined = i > 0 && s.values[i - 1] !== null;
          d += `${joined ? "L" : "M"}${x(at(i)).toFixed(1)},${y(v).toFixed(1)}`;
          // A point with no neighbour gets a dot, or it would not show; points charts get dots always.
          const alone = !joined && (i + 1 >= n || s.values[i + 1] === null);
          if (alone || !buckets) svg("circle", { cx: x(at(i)), cy: y(v), r: buckets ? 2.5 : 3, class: `point p${s.cls}` }, root);
        });
        if (d) svg("path", { d, class: `series s${s.cls} ${s.dash || ""}` }, root);
      });
      if (spec.highlight) {
        const i = spec.highlight.index;
        spec.series.forEach((s) => {
          if (s.values[i] !== null) svg("circle", { cx: x(at(i)), cy: y(s.values[i]), r: 6, class: "knee" }, root);
        });
        // At the top: at the bottom it would collide with points near zero.
        const t = svg("text", { x: x(at(i)), y: fr.m.top + 10, "text-anchor": "middle", class: "knee-label" }, root);
        t.textContent = spec.highlight.label;
      }
      hover(fr, tooltip, (px) => {
        let best = 0;
        for (let i = 1; i < n; i++) if (Math.abs(x(at(i)) - px) < Math.abs(x(at(best)) - px)) best = i;
        const lines = [label(best)];
        spec.series.forEach((s) => {
          const v = s.values[best];
          lines.push(`${s.name}: ${v === null ? (s.gap ? s.gap(best) : "no data") : spec.format(v)}`);
        });
        if (spec.highlight && spec.highlight.index === best) lines.push(spec.highlight.label);
        return { x: x(at(best)), lines };
      });
    }, () => [
      [spec.x.title, ...spec.series.map((s) => `${s.name} (${spec.unit})`)],
      ...xs.map((_, i) => [label(i), ...spec.series.map((s) => (s.values[i] === null ? "" : spec.formatNumber(s.values[i])))]),
    ]);
  }

  /**
   * Stacked bars over time buckets: spec.x as for lineChart buckets; spec.series: [{ name, values, cls }]
   * stacked in order; spec.unit, spec.yTitle, spec.format(v).
   */
  function barChart(parent, spec) {
    const xs = spec.x.start;
    const n = xs.length;
    if (!spec.empty && (n === 0 || !spec.series.some((s) => s.values.some((v) => v > 0)))) spec.empty = spec.emptyText || "No data for this chart.";
    const totals = xs.map((_, i) => spec.series.reduce((sum, s) => sum + (s.values[i] || 0), 0));
    const label = (i) => `${spec.x.format(xs[i])} to ${spec.x.format(xs[i] + spec.x.step)}`;
    spec.legend = spec.series.map((s) => ({ name: s.name, cls: s.cls, bar: true }));
    return figure(parent, spec, (plot, tooltip) => {
      const fr = frame(plot, {
        title: spec.title, x: { lo: xs[0], hi: xs[n - 1] + spec.x.step, title: spec.x.title },
        y: { hi: maxOf([totals]), title: spec.yTitle }, bands: spec.bands, markers: spec.markers,
      });
      const { root, x, y } = fr;
      const w = Math.max(1, x(xs[0] + spec.x.step) - x(xs[0]) - (n > 60 ? 0 : 1));
      xs.forEach((start, i) => {
        let base = 0;
        spec.series.forEach((s) => {
          const v = s.values[i] || 0;
          if (v <= 0) return;
          svg("rect", { x: x(start), y: y(base + v), width: w, height: y(base) - y(base + v), class: `bar b${s.cls}` }, root);
          base += v;
        });
      });
      hover(fr, tooltip, (px) => {
        const i = Math.min(n - 1, Math.max(0, Math.floor((px - x(xs[0])) / (x(xs[0] + spec.x.step) - x(xs[0])))));
        const lines = [label(i)];
        spec.series.forEach((s) => { if (s.values[i] > 0) lines.push(`${s.name}: ${spec.format(s.values[i])}`); });
        if (lines.length === 1) lines.push("none");
        return { x: x(xs[i] + spec.x.step / 2), lines };
      });
    }, () => [
      [spec.x.title, ...spec.series.map((s) => `${s.name} (${spec.unit})`)],
      ...xs.map((_, i) => [label(i), ...spec.series.map((s) => String(s.values[i] || 0))]),
    ]);
  }

  /**
   * A histogram of log-spaced bins on a log x axis: spec.bins [[lo, hi, count], ...];
   * spec.marks: [{ value, label }] drawn as vertical lines (p50, p90, p99); spec.unit, spec.xTitle,
   * spec.format(v).
   */
  function histogram(parent, spec) {
    const bins = spec.bins || [];
    if (!spec.empty && !bins.some((b) => b[2] > 0)) spec.empty = spec.emptyText || "No data for this chart.";
    const total = bins.reduce((sum, b) => sum + b[2], 0);
    const range = (b) => `${spec.format(b[0])} to ${spec.format(b[1])}`;
    // The marks are named in the legend, in the line style drawn: labels on the plot would collide
    // when p90 and p99 are close.
    spec.legend = (spec.marks || []).map((mk, i) => ({ name: mk.label, cls: "m", dash: ["", "dot", "dash"][i] }));
    return figure(parent, spec, (plot, tooltip) => {
      const lo = bins[0][0];
      const hi = bins[bins.length - 1][1];
      const marks = (spec.marks || []).filter((mk) => mk.value !== null && mk.value > 0);
      const fr = frame(plot, {
        title: spec.title, height: 240,
        x: { lo: Math.min(lo, ...marks.map((mk) => mk.value)), hi: Math.max(hi, ...marks.map((mk) => mk.value * 1.02)), log: true, title: spec.xTitle },
        y: { hi: maxOf([bins.map((b) => b[2])]), title: spec.countName || "values" },
        markers: marks.map((mk, i) => ({ x: mk.value, label: "", cls: `mark${(spec.marks || []).indexOf(mk)}` })),
      });
      const { root, x, y } = fr;
      bins.forEach((b) => {
        if (b[2] <= 0) return;
        svg("rect", { x: x(b[0]), y: y(b[2]), width: Math.max(1, x(b[1]) - x(b[0]) - 0.5), height: y(0) - y(b[2]), class: "bar b0" }, root);
      });
      hover(fr, tooltip, (px) => {
        const b = bins.find((bin) => px >= x(bin[0]) && px < x(bin[1]));
        if (!b) return null;
        const share = total > 0 ? ` (${(100 * b[2] / total).toFixed(1)}%)` : "";
        const lines = [range(b), `${b[2]} ${spec.countName || "values"}${share}`];
        marks.forEach((mk) => { if (mk.value >= b[0] && mk.value < b[1]) lines.push(mk.label); });
        return { x: x(Math.sqrt(b[0] * b[1])), lines };
      });
    }, () => [
      [`${spec.xTitle}`, spec.countName || "values"],
      ...bins.map((b) => [range(b), String(b[2])]),
    ]);
  }

  return { lineChart, barChart, histogram, html };
})();
