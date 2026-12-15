// Pods: give Gemma a task and a container to do it in.
//
// Each task gets its own rootless podman container with a workspace directory
// mounted at /work. The model never runs anything on the host: it asks for
// tools (run a command, read or write a file), this app carries each request
// out inside the task's container with `podman exec`, and sends back the result.
// The container has no network unless the task is started with it allowed.
Rocket.load("services.js");

const IMAGE = Rocket.system.env("ROCKET_TASK_IMAGE") || "docker.io/library/python:3.13-slim";
const WORK_ROOT = HOME + "/Rocket/tasks";
const MAX_STEPS = 24;
const OUTPUT_LIMIT = 6000;

const goal = observable("");
const allowNetwork = observable(false);
const log = observable([]);          // [{ kind: "note" | "model" | "command" | "output" | "file" | "error" | "done", text }]
const phase = observable("idle");    // idle | preparing | working | finished | failed | stopped
const modelStatus = observable("checking");
let task = null;                     // { id, container, dir, messages, steps, request }

function checkModel() {
  LLM.health().then(function (s) {
    modelStatus.value = s;
    setTimeout(checkModel, s === "ready" ? 15000 : 2500);
  });
}
checkModel();

const TOOLS = [
  {
    type: "function",
    function: {
      name: "run",
      description: "Run a shell command in the task container. The working directory is /work. Returns the exit code and combined output. Commands are stopped after 120 seconds.",
      parameters: { type: "object", properties: { command: { type: "string", description: "A POSIX sh command line" } }, required: ["command"] },
    },
  },
  {
    type: "function",
    function: {
      name: "write_file",
      description: "Create or replace a file. Relative paths are inside /work.",
      parameters: { type: "object", properties: { path: { type: "string" }, content: { type: "string" } }, required: ["path", "content"] },
    },
  },
  {
    type: "function",
    function: {
      name: "read_file",
      description: "Read a text file. Relative paths are inside /work.",
      parameters: { type: "object", properties: { path: { type: "string" } }, required: ["path"] },
    },
  },
  {
    type: "function",
    function: {
      name: "finish",
      description: "Call this when the task is complete, with a short summary of what was done and where the results are.",
      parameters: { type: "object", properties: { summary: { type: "string" } }, required: ["summary"] },
    },
  },
];

function systemPrompt(network) {
  return "You are a software agent working inside a Linux container. Your working directory is /work, " +
    "which is the user's workspace for this task; put everything you create there. " +
    "Use the tools to act: run commands, write files, read files. Work in small steps and check your work by running it. " +
    (network ? "The container has network access. " : "The container has NO network access: do not try to download or install packages; use what is already installed (python3, sh, coreutils). ") +
    "When the task is done, call finish with a summary. Do not ask the user questions; make reasonable choices.";
}

function add(kind, text) {
  log.update(function (l) { l.push({ kind: kind, text: text }); });
}

function clip(text) {
  if (text.length <= OUTPUT_LIMIT) return text;
  return text.slice(0, OUTPUT_LIMIT / 2) + "\n... (" + (text.length - OUTPUT_LIMIT) + " characters left out) ...\n" + text.slice(-OUTPUT_LIMIT / 2);
}

function fail(message) {
  add("error", message);
  phase.value = "failed";
}

// ----- starting a task -----

function startTask() {
  const text = goal.value.trim();
  if (!text || phase.value === "preparing" || phase.value === "working") return;
  if (modelStatus.value !== "ready") { add("error", "The model is not running. Start it with: rocket-llm start"); return; }

  const id = Date.now().toString(36);
  const network = allowNetwork.value;
  task = { id: id, container: "rocket-task-" + id, dir: WORK_ROOT + "/" + id, steps: 0, request: null, messages: [] };
  log.value = [];
  phase.value = "preparing";
  Rocket.fs.mkdir(task.dir);
  add("note", "Workspace: " + task.dir);

  const mine = task;
  Podman.imageExists(IMAGE).then(function (have) {
    if (have) return { code: 0 };
    add("note", "Fetching the container image " + IMAGE);
    return run(["podman", "pull", "-q", IMAGE]);
  }).then(function (r) {
    if (task !== mine) return null;
    if (r.code !== 0) { fail("Could not fetch the image: " + (r.err || "").trim()); return null; }
    // With the network allowed the container gets podman's default rootless
    // network; otherwise it has no interface but loopback
    return run([
      "podman", "run", "-d", "--name", mine.container,
      "--label", "rocket.task=" + mine.id,
    ].concat(network ? [] : ["--network", "none"]).concat([
      "--cap-drop", "ALL", "--security-opt", "no-new-privileges",
      "--memory", "2g", "--pids-limit", "512",
      "--stop-signal", "KILL",   // the idle "sleep" is PID 1 and ignores SIGTERM
      "--userns", "keep-id",
      "-v", mine.dir + ":/work:Z", "-w", "/work",
      IMAGE, "sleep", "infinity",
    ]));
  }).then(function (r) {
    if (!r || task !== mine) return;
    if (r.code !== 0) { fail("Could not start the container: " + (r.err || "").trim()); return; }
    add("note", "Container " + mine.container + " started, network " + (network ? "allowed" : "off"));
    mine.messages = [
      { role: "system", content: systemPrompt(network) },
      { role: "user", content: text },
    ];
    phase.value = "working";
    step(mine);
  });
}

// ----- the agent loop -----

function step(t) {
  if (task !== t || phase.value !== "working") return;
  if (t.steps >= MAX_STEPS) { fail("Stopped after " + MAX_STEPS + " steps without finishing."); return; }
  t.steps++;
  let shown = false;
  t.request = LLM.chat({
    messages: t.messages,
    tools: TOOLS,
    temperature: 0.2,
    onDelta: function (piece, all) {
      // The reply text streams into one log entry
      log.update(function (l) {
        if (!shown) { l.push({ kind: "model", text: all }); shown = true; }
        else l[l.length - 1].text = all;
      });
    },
    onError: function (err) { if (task === t) fail("Model error: " + err); },
    onDone: function (reply) {
      if (task !== t || phase.value !== "working") return;
      t.request = null;
      const calls = reply.toolCalls;
      const message = { role: "assistant", content: reply.content || "" };
      if (calls.length) {
        message.tool_calls = calls.map(function (c) {
          return { id: c.id, type: "function", function: { name: c.name, arguments: c.arguments } };
        });
      }
      t.messages.push(message);
      if (!calls.length) {
        // No tool call: the model considers itself done (or is stuck); either way the turn is over
        add("done", "Gemma stopped without calling finish.");
        phase.value = "finished";
        return;
      }
      runCalls(t, calls, 0);
    },
  });
}

function runCalls(t, calls, i) {
  if (task !== t || phase.value !== "working") return;
  if (i >= calls.length) { step(t); return; }
  const call = calls[i];
  let args;
  try { args = JSON.parse(call.arguments || "{}"); } catch (e) { args = null; }

  function reply(content) {
    t.messages.push({ role: "tool", tool_call_id: call.id, content: content });
    runCalls(t, calls, i + 1);
  }

  if (!args) { reply("error: the arguments were not valid JSON"); return; }

  if (call.name === "finish") {
    add("done", args.summary || "Done.");
    phase.value = "finished";
    return;
  }
  if (call.name === "run") {
    const command = String(args.command || "");
    add("command", command);
    Podman.exec(t.container, ["timeout", "120", "sh", "-c", command + " 2>&1"]).then(function (r) {
      const out = clip((r.out + r.err).replace(/\s+$/, ""));
      add("output", (out || "(no output)") + (r.code !== 0 ? "\n[exit " + r.code + "]" : ""));
      reply("exit code " + r.code + "\n" + out);
    });
    return;
  }
  if (call.name === "write_file") {
    const path = String(args.path || "");
    const content = String(args.content === undefined ? "" : args.content);
    add("file", "write " + path + "  (" + content.length + " characters)");
    Podman.exec(t.container, ["sh", "-c", 'mkdir -p "$(dirname "$1")" && cat > "$1"', "sh", path], { stdin: content }).then(function (r) {
      if (r.code !== 0) add("output", (r.err || "write failed").trim());
      reply(r.code === 0 ? "wrote " + path : "error: " + r.err.trim());
    });
    return;
  }
  if (call.name === "read_file") {
    const path = String(args.path || "");
    add("file", "read " + path);
    Podman.exec(t.container, ["cat", path]).then(function (r) {
      reply(r.code === 0 ? clip(r.out) : "error: " + r.err.trim());
    });
    return;
  }
  reply("error: there is no tool called " + call.name);
}

function stopTask() {
  if (!task) return;
  if (task.request) task.request.cancel();
  task.request = null;
  if (phase.value === "working" || phase.value === "preparing") { add("note", "Stopped."); phase.value = "stopped"; }
}

// Remove the container; the workspace stays
function discardContainer() {
  if (!task) return;
  const t = task;
  stopTask();
  Podman.remove(t.container).then(function () { add("note", "Container removed. The files are still in " + t.dir); });
}

// ----- UI -----

// Looked up at build time, not load time, so the log follows a theme change
function kindStyle(kind) {
  return {
    note: { color: Theme.secondary, mono: false, label: null },
    model: { color: Theme.text, mono: false, label: null },
    command: { color: Theme.accent, mono: true, label: "$" },
    output: { color: Theme.secondary, mono: true, label: null },
    file: { color: Theme.warn, mono: true, label: null },
    error: { color: Theme.bad, mono: false, label: null },
    done: { color: Theme.good, mono: false, label: null },
  }[kind];
}

function entry(e) {
  const s = kindStyle(e.kind);
  const text = new Text((s.label ? s.label + " " : "") + e.text, { wrap: true, color: s.color, mono: s.mono, size: s.mono ? 13 : TypeScale.body });
  if (e.kind === "command" || e.kind === "output" || e.kind === "file") {
    return new Box(text, { padding: [6, 10], radius: 6, background: Theme.surface, stretch: true });
  }
  if (e.kind === "done") {
    return new Box(text, { padding: [8, 12], radius: 8, background: mixColor(Theme.good, Theme.background, 0.85), stretch: true });
  }
  return text;
}

function buildUI() {
  const active = phase.value === "preparing" || phase.value === "working";
  const phaseText = {
    idle: "Describe a task. Gemma works on it inside a fresh container.",
    preparing: "Preparing the container",
    working: "Working, step " + (task ? task.steps : 0),
    finished: "Finished",
    failed: "Failed",
    stopped: "Stopped",
  }[phase.value];
  const phaseColor = phase.value === "finished" ? Theme.good : phase.value === "failed" ? Theme.bad : active ? Theme.warn : Theme.secondary;

  return new VStack([
    new HStack([
      new TextField(goal, { placeholder: "What should be built or done?", autofocus: true, onSubmit: startTask }).flex(),
      active
        ? new Button("Stop", stopTask, { color: Theme.bad })
        : new Button("Start", startTask, { style: "filled", disabled: !goal.value.trim() || modelStatus.value !== "ready" }),
    ], { spacing: 8 }),
    new HStack([
      new Toggle(allowNetwork),
      new Text("Allow network in the container", { color: Theme.secondary, size: TypeScale.footnote }),
      new Spacer(),
      new Text(modelStatus.value === "ready" ? "Gemma ready" : "Gemma " + modelStatus.value, { size: TypeScale.footnote, color: modelStatus.value === "ready" ? Theme.good : Theme.warn }),
    ], { spacing: 8 }),
    new Divider(),
    log.value.length
      ? new ScrollView(log.value.map(entry), { spacing: 8, padding: [0, 12, 0, 0], stateId: "log", stickToBottom: true })
      : new Box(new Text("The steps Gemma takes will appear here: what it says, each command it runs, and the output.", { color: Theme.dim, wrap: true, align: "center" }), { align: "center", flex: true, padding: 40 }),
    new Divider(),
    new HStack([
      new Text(phaseText, { size: TypeScale.footnote, color: phaseColor }),
      new Spacer(),
      task && !active ? new Button("Remove container", discardContainer, { style: "plain", size: TypeScale.footnote, padY: 3 }) : null,
    ], { spacing: 8 }),
  ], { padding: 14, spacing: 10, align: "stretch" });
}

new UIApp(buildUI, { window: { title: "Pods", appId: "rocket.pods", width: 860, height: 680 } });
