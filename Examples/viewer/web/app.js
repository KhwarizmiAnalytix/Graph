const state = {
  live: true,
  graphs: [],
  trace: null,
  selected: null,
  playing: false,
  playTimer: 0,
  replayUs: 0,
};

const els = {
  graphSelect: document.getElementById("graph-select"),
  threads: document.getElementById("threads"),
  slowMs: document.getElementById("slow-ms"),
  fail: document.getElementById("fail"),
  evaluate: document.getElementById("evaluate"),
  traceFile: document.getElementById("trace-file"),
  canvas: document.getElementById("canvas"),
  summary: document.getElementById("graph-summary"),
  nodeEmpty: document.getElementById("node-empty"),
  nodeDetails: document.getElementById("node-details"),
  inputs: document.getElementById("inputs"),
  play: document.getElementById("play"),
  scrub: document.getElementById("scrub"),
  clock: document.getElementById("clock"),
  runStatus: document.getElementById("run-status"),
};

async function api(command) {
  const response = await fetch("/api/command", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(command),
  });
  const payload = await response.json();
  if (!payload.ok) {
    throw new Error(payload.error || "viewer command failed");
  }
  return payload;
}

function nodeById(id) {
  return state.trace.graph.nodes.find((node) => node.id === id);
}

function sessionNode(id) {
  return state.trace.session.nodes.find((node) => node.id === id);
}

function events() {
  return (state.trace.run && state.trace.run.events) || [];
}

function durationUs() {
  const list = events();
  return list.length ? list[list.length - 1].t_us : 0;
}

function nodeStateAt(id, timeUs) {
  const node = nodeById(id);
  const nodeEvents = events().filter((event) => event.node === id);
  const relevant = nodeEvents.filter((event) => event.t_us <= timeUs);
  if (relevant.length) {
    const last = relevant[relevant.length - 1].state;
    return last === "started" ? "running" : last;
  }
  if (!events().length) {
    if (sessionNode(id).has_value) {
      return node.kind === "input" ? "input" : "cached";
    }
    return node.kind === "input" ? "input" : "idle";
  }
  if (!nodeEvents.length) {
    return node.kind === "input" ? "input" : sessionNode(id).has_value ? "cached" : "idle";
  }
  const depsReady = node.dependencies.every((dep) => {
    const depState = nodeStateAt(dep, timeUs);
    return depState === "succeeded" || depState === "cached" || depState === "input";
  });
  return depsReady ? "ready" : "idle";
}

function layout(trace) {
  const depth = new Map();
  for (const id of trace.graph.topological_order) {
    const node = nodeById(id);
    const parent = node.dependencies.map((dep) => depth.get(dep) || 0);
    depth.set(id, parent.length ? Math.max(...parent) + 1 : 0);
  }
  const layers = [];
  for (const node of trace.graph.nodes) {
    const level = depth.get(node.id) || 0;
    if (!layers[level]) {
      layers[level] = [];
    }
    layers[level].push(node);
  }
  const width = Math.max(720, ...layers.map((layer) => layer.length * 160));
  const height = Math.max(420, layers.length * 120 + 40);
  const positions = new Map();
  layers.forEach((layer, level) => {
    layer.forEach((node, index) => {
      const x = ((index + 1) * width) / (layer.length + 1);
      const y = 50 + level * 120;
      positions.set(node.id, { x, y });
    });
  });
  return { width, height, positions };
}

function renderGraph() {
  const trace = state.trace;
  const svg = els.canvas;
  svg.replaceChildren();
  if (!trace) {
    return;
  }
  const { width, height, positions } = layout(trace);
  svg.setAttribute("viewBox", `0 0 ${width} ${height}`);

  const timeUs = state.replayUs;
  for (const node of trace.graph.nodes) {
    for (const dep of node.dependencies) {
      const from = positions.get(dep);
      const to = positions.get(node.id);
      const path = document.createElementNS("http://www.w3.org/2000/svg", "path");
      const mid = (from.y + to.y) / 2;
      path.setAttribute("d", `M ${from.x} ${from.y + 22} C ${from.x} ${mid}, ${to.x} ${mid}, ${to.x} ${to.y - 22}`);
      const destState = nodeStateAt(node.id, timeUs);
      path.setAttribute(
        "class",
        destState === "running" || destState === "ready" ? "edge active" : "edge",
      );
      svg.appendChild(path);
    }
  }

  for (const node of trace.graph.nodes) {
    const pos = positions.get(node.id);
    const group = document.createElementNS("http://www.w3.org/2000/svg", "g");
    const visual = nodeStateAt(node.id, timeUs);
    group.setAttribute("class", `node ${visual}${state.selected === node.id ? " selected" : ""}`);
    group.setAttribute("transform", `translate(${pos.x - 58}, ${pos.y - 22})`);
    const rect = document.createElementNS("http://www.w3.org/2000/svg", "rect");
    rect.setAttribute("width", "116");
    rect.setAttribute("height", "44");
    rect.setAttribute("rx", "10");
    rect.setAttribute("fill", colorFor(visual, node.kind));
    rect.setAttribute("stroke", "#d5e2ee");
    const label = document.createElementNS("http://www.w3.org/2000/svg", "text");
    label.setAttribute("x", "58");
    label.setAttribute("y", "20");
    label.setAttribute("text-anchor", "middle");
    label.textContent = node.name;
    const sub = document.createElementNS("http://www.w3.org/2000/svg", "text");
    sub.setAttribute("x", "58");
    sub.setAttribute("y", "35");
    sub.setAttribute("text-anchor", "middle");
    sub.textContent = `#${node.id} · p${node.priority}`;
    group.append(rect, label, sub);
    group.addEventListener("click", () => {
      state.selected = node.id;
      render();
    });
    svg.appendChild(group);
  }
}

function colorFor(visual, kind) {
  if (visual === "input" || (visual === "cached" && kind === "input")) {
    return "#4f8fb8";
  }
  return {
    idle: "#5c6b7a",
    cached: "#6d86a3",
    ready: "#c9a227",
    running: "#e0a100",
    succeeded: "#2f9e6b",
    failed: "#c44536",
    skipped: "#9a7b4f",
    cancelled: "#9a7b4f",
  }[visual] || "#5c6b7a";
}

function factList(target, rows) {
  target.replaceChildren();
  for (const [label, value] of rows) {
    const dt = document.createElement("dt");
    const dd = document.createElement("dd");
    dt.textContent = label;
    dd.textContent = value;
    target.append(dt, dd);
  }
}

function renderSummary() {
  const graph = state.trace.graph;
  const run = state.trace.run || {};
  factList(els.summary, [
    ["Nodes", String(graph.node_count)],
    ["Edges", String(graph.edge_count)],
    ["Inputs", graph.inputs.join(", ") || "none"],
    ["Sinks", graph.sinks.join(", ") || "none"],
    ["Longest path", String(graph.longest_path)],
    ["Order", graph.topological_order.join(" → ")],
    ["Last status", run.status || "idle"],
    ["Message", run.message || "—"],
  ]);
}

function lastEvent(id, wanted) {
  const list = events().filter((event) => event.node === id && (!wanted || event.state === wanted));
  return list.length ? list[list.length - 1] : null;
}

function renderNode() {
  if (state.selected == null) {
    els.nodeEmpty.classList.remove("hidden");
    els.nodeDetails.classList.add("hidden");
    return;
  }
  const node = nodeById(state.selected);
  const session = sessionNode(node.id);
  const start = lastEvent(node.id, "started");
  const end = events()
    .filter((event) => event.node === node.id && event.state !== "started")
    .pop();
  const duration =
    start && end ? `${((end.t_us - start.t_us) / 1000).toFixed(2)} ms` : "—";
  els.nodeEmpty.classList.add("hidden");
  els.nodeDetails.classList.remove("hidden");
  factList(els.nodeDetails, [
    ["Id", String(node.id)],
    ["Name", node.name],
    ["Kind", node.kind],
    ["Priority", String(node.priority)],
    ["In-degree", String(node.dependencies.length)],
    ["Depends on", node.dependencies.map((id) => nodeById(id).name).join(", ") || "none"],
    ["Successors", node.successors.map((id) => nodeById(id).name).join(", ") || "none"],
    ["Value", session.has_value ? session.value || "present" : "none"],
    ["Replay state", nodeStateAt(node.id, state.replayUs)],
    ["Started", start ? `${(start.t_us / 1000).toFixed(2)} ms` : "—"],
    ["Finished", end ? `${end.state} at ${(end.t_us / 1000).toFixed(2)} ms` : "—"],
    ["Duration", duration],
    ["Error", (end && end.message) || "—"],
  ]);
}

function renderInputs() {
  els.inputs.replaceChildren();
  if (!state.live) {
    els.inputs.textContent = "Loaded traces are read-only.";
    return;
  }
  const inputs = state.trace.graph.nodes.filter((node) => node.kind === "input");
  if (!inputs.length) {
    els.inputs.textContent = "This graph has no session inputs.";
    return;
  }
  for (const node of inputs) {
    const row = document.createElement("label");
    const session = sessionNode(node.id);
    row.textContent = node.name;
    const input = document.createElement("input");
    input.type = "number";
    input.step = "any";
    input.value = session.value || "";
    input.addEventListener("change", async () => {
      const payload = await api({
        cmd: "set_input",
        id: node.id,
        value: Number(input.value),
      });
      applyTrace(payload.trace);
    });
    row.appendChild(input);
    els.inputs.appendChild(row);
  }
}

function renderTimeline() {
  const total = durationUs();
  els.scrub.max = String(total);
  els.scrub.value = String(state.replayUs);
  els.clock.textContent = `${(state.replayUs / 1000).toFixed(2)} ms`;
  const run = state.trace.run || {};
  els.runStatus.textContent = run.status
    ? `Run ${run.run_id || "—"} · ${run.status}`
    : "No run yet";
  els.play.textContent = state.playing ? "Pause" : "Play";
}

function render() {
  if (!state.trace) {
    return;
  }
  renderGraph();
  renderSummary();
  renderNode();
  renderInputs();
  renderTimeline();
}

function applyTrace(trace) {
  state.trace = trace;
  state.replayUs = durationUs();
  if (state.selected != null && !nodeById(state.selected)) {
    state.selected = null;
  }
  render();
}

function stopPlayback() {
  state.playing = false;
  if (state.playTimer) {
    cancelAnimationFrame(state.playTimer);
    state.playTimer = 0;
  }
}

function play() {
  if (!events().length) {
    return;
  }
  if (state.playing) {
    stopPlayback();
    renderTimeline();
    return;
  }
  state.playing = true;
  if (state.replayUs >= durationUs()) {
    state.replayUs = 0;
  }
  let last = performance.now();
  const tick = (now) => {
    if (!state.playing) {
      return;
    }
    state.replayUs = Math.min(durationUs(), state.replayUs + (now - last) * 1000);
    last = now;
    render();
    if (state.replayUs >= durationUs()) {
      stopPlayback();
      renderTimeline();
      return;
    }
    state.playTimer = requestAnimationFrame(tick);
  };
  state.playTimer = requestAnimationFrame(tick);
}

async function loadGraph() {
  const payload = await api({
    cmd: "load",
    graph: els.graphSelect.value,
    threads: Number(els.threads.value),
    slow_ms: Number(els.slowMs.value),
    fail: els.fail.checked,
  });
  applyTrace(payload.trace);
}

async function evaluate() {
  stopPlayback();
  els.evaluate.disabled = true;
  try {
    const payload = await api({
      cmd: "evaluate",
      threads: Number(els.threads.value),
      slow_ms: Number(els.slowMs.value),
      fail: els.fail.checked,
    });
    applyTrace(payload.trace);
    state.replayUs = 0;
    play();
  } finally {
    els.evaluate.disabled = false;
  }
}

async function boot() {
  try {
    const hello = await fetch("/api/hello").then((response) => response.json());
    if (hello.trace) {
      state.live = false;
      els.evaluate.disabled = true;
      els.graphSelect.disabled = true;
      applyTrace(hello.trace);
      return;
    }
    state.graphs = hello.graphs || [];
    for (const graph of state.graphs) {
      const option = document.createElement("option");
      option.value = graph.id;
      option.textContent = graph.title;
      els.graphSelect.appendChild(option);
    }
    await loadGraph();
  } catch (error) {
    els.runStatus.textContent = error.message;
  }
}

els.graphSelect.addEventListener("change", () => loadGraph().catch(showError));
els.evaluate.addEventListener("click", () => evaluate().catch(showError));
els.play.addEventListener("click", play);
els.scrub.addEventListener("input", () => {
  stopPlayback();
  state.replayUs = Number(els.scrub.value);
  render();
});
els.traceFile.addEventListener("change", async () => {
  const file = els.traceFile.files[0];
  if (!file) {
    return;
  }
  const trace = JSON.parse(await file.text());
  state.live = false;
  applyTrace(trace);
});

function showError(error) {
  els.runStatus.textContent = error.message;
}

function watchServer() {
  const source = new EventSource("/api/watch");
  source.addEventListener("error", () => {
    if (source.readyState === EventSource.CLOSED) {
      els.runStatus.textContent = "Viewer server stopped";
    }
  });
}

watchServer();
boot();
