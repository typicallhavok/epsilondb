// Theme toggle, install tabs, copy buttons and the benchmark charts.
(function () {
  "use strict";

  // ---------- theme ----------
  const root = document.documentElement;
  const themeButton = document.getElementById("theme");
  const darkQuery = window.matchMedia("(prefers-color-scheme: dark)");

  const currentTheme = () => root.getAttribute("data-theme") || (darkQuery.matches ? "dark" : "light");
  const labelTheme = () => {
    themeButton.textContent = currentTheme() === "dark" ? "Light theme" : "Dark theme";
  };
  themeButton.hidden = false;
  labelTheme();
  darkQuery.addEventListener("change", labelTheme);
  themeButton.addEventListener("click", () => {
    const next = currentTheme() === "dark" ? "light" : "dark";
    root.setAttribute("data-theme", next);
    try { localStorage.setItem("epsilondb-theme", next); } catch (e) { /* private mode */ }
    labelTheme();
  });

  // ---------- tabs ----------
  const tabs = Array.from(document.querySelectorAll('[role="tab"]'));
  const select = (tab) => {
    for (const other of tabs) {
      const chosen = other === tab;
      other.setAttribute("aria-selected", String(chosen));
      other.tabIndex = chosen ? 0 : -1;
      document.getElementById(other.getAttribute("aria-controls")).hidden = !chosen;
    }
  };
  tabs.forEach((tab, index) => {
    tab.addEventListener("click", () => select(tab));
    tab.addEventListener("keydown", (event) => {
      const moves = { ArrowRight: index + 1, ArrowLeft: index - 1, Home: 0, End: tabs.length - 1 };
      if (!(event.key in moves)) return;
      event.preventDefault();
      const next = tabs[(moves[event.key] + tabs.length) % tabs.length];
      select(next);
      next.focus();
    });
  });
  if (tabs.length) select(tabs[0]);

  // ---------- labels for the stacked table on narrow screens ----------
  const columns = Array.from(document.querySelectorAll(".tradeoffs thead th"), (th) => th.firstChild.textContent.trim());
  for (const row of document.querySelectorAll(".tradeoffs tbody tr")) {
    row.querySelectorAll("td").forEach((cell, index) => cell.setAttribute("data-label", columns[index]));
  }

  // ---------- copy ----------
  // The clipboard API is missing on some file:// and plain http pages.
  const copyText = async (text) => {
    if (navigator.clipboard && window.isSecureContext) return navigator.clipboard.writeText(text);
    const area = document.createElement("textarea");
    area.value = text;
    area.style.position = "fixed";
    area.style.opacity = "0";
    document.body.append(area);
    area.select();
    const done = document.execCommand("copy");
    area.remove();
    if (!done) throw new Error("copy failed");
  };
  for (const button of document.querySelectorAll(".copy")) {
    button.setAttribute("aria-live", "polite");
    button.addEventListener("click", async () => {
      const code = button.parentElement.querySelector("code");
      try {
        await copyText(code.textContent);
        button.textContent = "Copied";
      } catch (e) {
        window.getSelection().selectAllChildren(code);
        button.textContent = "Selected";
      }
      setTimeout(() => { button.textContent = "Copy"; }, 1600);
    });
  }

  // ---------- benchmarks ----------
  const METRICS = [
    { id: "writesPerSec", label: "Writes per second", unit: "/s", better: "higher" },
    { id: "readsPerSec", label: "Reads per second", unit: "/s", better: "higher" },
    { id: "rangeScansPerSec", label: "Range scans per second", unit: "/s", better: "higher" },
    { id: "writeAmp", label: "Write amplification", unit: "×", better: "lower" },
    { id: "spaceAmp", label: "Space amplification", unit: "×", better: "lower" },
  ];
  const SVG = "http://www.w3.org/2000/svg";

  const element = (tag, attributes, text) => {
    const node = document.createElement(tag);
    for (const [name, value] of Object.entries(attributes || {})) node.setAttribute(name, value);
    if (text !== undefined) node.textContent = text;
    return node;
  };
  const shape = (tag, attributes, text) => {
    const node = document.createElementNS(SVG, tag);
    for (const [name, value] of Object.entries(attributes || {})) node.setAttribute(name, value);
    if (text !== undefined) node.textContent = text;
    return node;
  };

  const isNumber = (value) => typeof value === "number" && Number.isFinite(value) && value >= 0;

  const format = (value, metric) => {
    if (!isNumber(value)) return "not measured";
    if (metric.unit === "×") return value.toFixed(value < 10 ? 2 : 1) + "×";
    const short = value >= 1000
      ? new Intl.NumberFormat("en-US", { notation: "compact", maximumSignificantDigits: 3 }).format(value)
      : new Intl.NumberFormat("en-US", { maximumSignificantDigits: 3 }).format(value);
    if (metric.unit === "/s") return short + "/s";
    return metric.unit ? short + " " + metric.unit : short;
  };

  const bytesLabel = (bytes) => (bytes >= 1024 && bytes % 1024 === 0 ? bytes / 1024 + " KiB" : bytes + " B");

  const valueOf = (run, engine, metric) => {
    const result = run.results && run.results[engine.id];
    return result && isNumber(result[metric.id]) ? result[metric.id] : null;
  };

  let tooltip = null;
  const hideTooltip = () => { if (tooltip) { tooltip.remove(); tooltip = null; } };
  const showTooltip = (lines, x, y) => {
    hideTooltip();
    tooltip = element("div", { class: "tooltip", "aria-hidden": "true" });
    for (const line of lines) tooltip.append(element("div", {}, line));
    document.body.append(tooltip);
    const box = tooltip.getBoundingClientRect();
    tooltip.style.left = Math.max(4, Math.min(x + 12, window.innerWidth - box.width - 4)) + "px";
    tooltip.style.top = Math.max(4, y - box.height - 10) + "px";
  };
  window.addEventListener("scroll", hideTooltip, { passive: true });

  // One horizontal bar chart: a row per engine, in the order the data lists them.
  const drawChart = (holder, run, engines, metric) => {
    const width = Math.max(240, Math.floor(holder.clientWidth));
    const nameWidth = 88;
    const valueWidth = 90;
    const rowHeight = 30;
    const barHeight = 16;
    const plot = width - nameWidth - valueWidth;
    const height = engines.length * rowHeight;
    const largest = Math.max(0, ...engines.map((engine) => valueOf(run, engine, metric) || 0));

    const svg = shape("svg", {
      viewBox: `0 0 ${width} ${height}`, width, height,
      role: "list", "aria-label": `${metric.label}, ${metric.better} is better`,
    });

    engines.forEach((engine, index) => {
      const value = valueOf(run, engine, metric);
      const mine = engine.id === "epsilondb";
      const top = index * rowHeight;
      const middle = top + rowHeight / 2;
      const spoken = `${engine.name}: ${format(value, metric)}`;
      const row = shape("g", { class: "row", tabindex: "0", role: "listitem", "aria-label": spoken });

      row.append(shape("rect", { class: "hit", x: 0, y: top + 1, width, height: rowHeight - 2, rx: 3 }));
      row.append(shape("text", { x: 4, y: middle + 4, class: mine ? "mine-name" : "" }, engine.name));

      let end = nameWidth;
      if (value !== null) {
        const length = largest > 0 && value > 0 ? Math.max(2, (value / largest) * plot) : 0;
        const radius = Math.min(4, length);
        const y = middle - barHeight / 2;
        // Square at the baseline, rounded at the data end.
        row.append(shape("path", {
          class: mine ? "bar mine" : "bar",
          d: `M${nameWidth} ${y}h${length - radius}a${radius} ${radius} 0 0 1 ${radius} ${radius}` +
             `v${barHeight - 2 * radius}a${radius} ${radius} 0 0 1 ${-radius} ${radius}h${-(length - radius)}z`,
        }));
        end = nameWidth + length;
      }
      row.append(shape("text", { x: end + 6, y: middle + 4, class: value === null ? "missing" : "value" }, format(value, metric)));

      const lines = [spoken, engine.version ? "version " + engine.version : null].filter(Boolean);
      row.addEventListener("pointermove", (event) => showTooltip(lines, event.clientX, event.clientY));
      row.addEventListener("pointerleave", hideTooltip);
      row.addEventListener("focus", () => {
        const box = row.getBoundingClientRect();
        showTooltip(lines, box.left + nameWidth, box.top);
      });
      row.addEventListener("blur", hideTooltip);
      svg.append(row);
    });

    svg.append(shape("line", { class: "axis", x1: nameWidth, x2: nameWidth, y1: 0, y2: height }));
    holder.replaceChildren(svg);
  };

  // Every number as text, for all value sizes at once.
  const buildTables = (engines, runs, metrics) => {
    const details = element("details", { class: "data-table" });
    details.append(element("summary", {}, "View all results as tables"));
    const scroller = element("div", { class: "table-scroll", tabindex: "0" });
    for (const run of runs) {
      const table = element("table");
      table.append(element("caption", {}, bytesLabel(run.valueBytes) + " values"));
      const head = table.createTHead().insertRow();
      head.append(element("th", { scope: "col" }, "Engine"));
      for (const metric of metrics) head.append(element("th", { scope: "col" }, metric.label));
      const body = table.createTBody();
      for (const engine of engines) {
        const row = body.insertRow();
        const name = engine.version ? `${engine.name} ${engine.version}` : engine.name;
        row.append(element("th", { scope: "row" }, name));
        for (const metric of metrics) row.insertCell().textContent = format(valueOf(run, engine, metric), metric);
      }
      scroller.append(table);
    }
    details.append(scroller);
    return details;
  };

  const renderSection = (container, data, meta) => {
    const engines = (data && data.engines) || [];
    const metrics = (data && data.metrics) || METRICS;
    const runs = ((data && data.runs) || [])
      .filter((run) => isNumber(run.valueBytes))
      .filter((run) => engines.some((engine) => metrics.some((metric) => valueOf(run, engine, metric) !== null)))
      .sort((a, b) => a.valueBytes - b.valueBytes);
    if (!runs.length) return; // the "not loaded" note in the page stays

    container.querySelector(".empty").remove();
    const name = container.dataset.section;

    const filter = element("fieldset", { class: "filter" });
    filter.append(element("legend", {}, "Value size"));
    const conditions = element("p", { class: "conditions" });
    const charts = element("div", { class: "charts" });
    let chosen = runs[0];
    let holders = [];

    const redraw = () => {
      hideTooltip();
      for (const [holder, metric] of holders) drawChart(holder, chosen, engines, metric);
    };

    const show = (run) => {
      chosen = run;
      conditions.textContent = [
        isNumber(run.records) ? run.records.toLocaleString("en-US") + " records" : null,
        isNumber(run.keyBytes) ? bytesLabel(run.keyBytes) + " keys" : null,
        bytesLabel(run.valueBytes) + " values",
        run.note || null,
      ].filter(Boolean).join(" · ");

      charts.replaceChildren();
      holders = [];
      for (const metric of metrics) {
        const measured = engines
          .map((engine) => ({ engine, value: valueOf(run, engine, metric) }))
          .filter((entry) => entry.value !== null);
        if (!measured.length) continue;

        const pick = metric.better === "lower" ? Math.min : Math.max;
        const best = pick(...measured.map((entry) => entry.value));
        const winners = measured.filter((entry) => entry.value === best).map((entry) => entry.engine.name);

        const figure = element("figure", { class: "chart" });
        figure.append(element("h4", {}, metric.label));
        const summary = measured.length > 1 ? ` · best: ${winners.join(", ")}` : "";
        figure.append(element("p", { class: "direction" }, `${metric.better} is better${summary}`));
        const holder = element("div");
        figure.append(holder);
        charts.append(figure);
        holders.push([holder, metric]);
      }
      redraw();
    };

    runs.forEach((run, index) => {
      const label = element("label");
      const input = element("input", { type: "radio", name: "size-" + name });
      input.checked = index === 0;
      input.addEventListener("change", () => show(run));
      label.append(input, element("span", {}, bytesLabel(run.valueBytes)));
      filter.append(label);
    });

    const method = element("div", { class: "method" });
    if (data.method) method.append(element("p", {}, "Method: " + data.method));
    const origin = [
      meta.machine ? "Machine: " + meta.machine : null,
      meta.date ? "Measured " + meta.date : null,
      meta.commit ? "commit " + meta.commit : null,
    ].filter(Boolean).join(" · ");
    if (origin) method.append(element("p", {}, origin));
    method.append(element("p", {}, "Write amplification: bytes written to disk per byte of keys and values. Space amplification: size on disk per byte of live keys and values."));

    container.append(filter, conditions, charts, method, buildTables(engines, runs, metrics));
    show(chosen);

    let drawnWidth = charts.clientWidth;
    new ResizeObserver(() => {
      if (charts.clientWidth === drawnWidth) return;
      drawnWidth = charts.clientWidth;
      redraw();
    }).observe(charts);
  };

  const bench = window.EPSILON_BENCH;
  if (bench) {
    for (const container of document.querySelectorAll(".bench")) {
      try {
        renderSection(container, bench[container.dataset.section], bench.meta || {});
      } catch (error) {
        console.error("Could not draw " + container.id, error);
      }
    }
  }
})();
